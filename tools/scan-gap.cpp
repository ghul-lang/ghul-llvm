// Counts the places in a module where a conservative scan of the stack could
// miss an object: a pointer that loop strength reduction made is held across a
// call, might be outside its object, and nothing else held there is an address
// inside that object.
//
//   scan-gap <module.ll> [list]
//
// The module is LLVM IR as it is after the loop-reduce pass. With a second
// argument it also prints each place.

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cstdint>
#include <map>

using namespace llvm;

namespace {

// Where a value can point: the value it was computed from, the lowest constant
// offset from it, and whether some offset isn't a constant.
struct Place {
    const Value *root;
    int64_t low;
    bool varies;
    bool mixed;

    bool inside() const { return low >= 0 && !varies; }
};

using Live = SmallPtrSet<const Value *, 32>;

const DataLayout *layout;
DenseMap<const Value *, Place> places;
SmallPtrSet<const Value *, 16> visiting;

Place place(const Value *value) {
    auto found = places.find(value);

    if (found != places.end()) {
        return found->second;
    }

    if (!visiting.insert(value).second) {
        return {nullptr, 0, false, false};
    }

    Place result{value, 0, false, false};

    if (auto *gep = dyn_cast<GEPOperator>(value)) {
        result = place(gep->getPointerOperand());

        if (result.root) {
            APInt offset(64, 0);

            if (gep->accumulateConstantOffset(*layout, offset)) {
                result.low += offset.getSExtValue();
            } else if (gep->isInBounds()) {
                // The front end's own indexing, which stays inside the object.
                result.low = 0;
            } else {
                result.varies = true;
            }
        }
    } else if (auto *phi = dyn_cast<PHINode>(value)) {
        bool first = true;

        for (const Value *incoming : phi->incoming_values()) {
            Place one = place(incoming);

            if (!one.root) {
                continue;
            }

            if (first) {
                result = one;
                first = false;
            } else if (one.root != result.root) {
                result = {value, std::min<int64_t>(0, std::min(one.low, result.low)),
                          one.varies || result.varies, true};
            } else {
                result.low = std::min(result.low, one.low);
                result.varies |= one.varies;
            }
        }
    } else if (isa<PtrToIntInst>(value) || isa<IntToPtrInst>(value)) {
        result = place(cast<CastInst>(value)->getOperand(0));
    }

    visiting.erase(value);

    if (result.root) {
        places[value] = result;
    }

    return result;
}

bool reduced(const Value *value) {
    StringRef name = value->getName();

    return name.starts_with("lsr.iv") || name.starts_with("scevgep") || name.starts_with("uglygep");
}

bool tracked(const Value *value) {
    return (isa<Instruction>(value) || isa<Argument>(value)) &&
           (value->getType()->isPointerTy() || value->getType()->isIntegerTy(64));
}

bool in_heap(const Place &where) {
    return where.root && where.root->getType()->isPointerTy() && !isa<AllocaInst>(where.root) &&
           !isa<GlobalValue>(where.root);
}

// Whether something else live is an address inside the same object.
bool held(const Live &live, const Value *value, const Place &where) {
    for (const Value *other : live) {
        if (other == value) {
            continue;
        }

        Place at = place(other);

        if (at.root == where.root && at.inside()) {
            return true;
        }
    }

    return false;
}

}

int main(int argc, char **argv) {
    if (argc < 2) {
        errs() << "usage: scan-gap <module.ll> [list]\n";
        return 2;
    }

    LLVMContext context;
    SMDiagnostic error;
    auto module = parseIRFile(argv[1], error, context);

    if (!module) {
        error.print("scan-gap", errs());
        return 2;
    }

    bool list = argc > 2;
    layout = &module->getDataLayout();

    uint64_t functions = 0, with_reduced = 0, across = 0, inside = 0, outside = 0, alone = 0;
    std::map<int64_t, int> before;
    int variable = 0;

    for (Function &function : *module) {
        if (function.isDeclaration()) {
            continue;
        }

        ++functions;
        places.clear();
        visiting.clear();

        if (none_of(instructions(function), [](const Instruction &i) { return reduced(&i); })) {
            continue;
        }

        ++with_reduced;

        DenseMap<const BasicBlock *, Live> in, out;
        bool changed = true;

        while (changed) {
            changed = false;

            for (BasicBlock &block : reverse(function)) {
                Live &leaving = out[&block];
                size_t in_before = in[&block].size(), out_before = leaving.size();

                for (BasicBlock *next : successors(&block)) {
                    for (const Value *value : in[next]) {
                        if (!(isa<PHINode>(value) && cast<PHINode>(value)->getParent() == next)) {
                            leaving.insert(value);
                        }
                    }

                    for (PHINode &phi : next->phis()) {
                        const Value *value = phi.getIncomingValueForBlock(&block);

                        if (tracked(value)) {
                            leaving.insert(value);
                        }
                    }
                }

                Live live(leaving.begin(), leaving.end());

                for (Instruction &i : reverse(block)) {
                    live.erase(&i);

                    if (isa<PHINode>(i)) {
                        continue;
                    }

                    for (const Value *value : i.operands()) {
                        if (tracked(value)) {
                            live.insert(value);
                        }
                    }
                }

                in[&block].insert(live.begin(), live.end());

                if (in[&block].size() != in_before || leaving.size() != out_before) {
                    changed = true;
                }
            }
        }

        SmallPtrSet<const Value *, 8> counted;

        for (BasicBlock &block : function) {
            Live live(out[&block].begin(), out[&block].end());

            for (Instruction &i : reverse(block)) {
                live.erase(&i);

                auto *call = dyn_cast<CallBase>(&i);

                if (call && !isa<IntrinsicInst>(call) && !call->isInlineAsm()) {
                    for (const Value *value : live) {
                        if (!value->getType()->isPointerTy() || !reduced(value)) {
                            continue;
                        }

                        Place where = place(value);

                        if (!in_heap(where) || !counted.insert(value).second) {
                            continue;
                        }

                        ++across;

                        if (where.inside()) {
                            ++inside;
                            continue;
                        }

                        ++outside;

                        if (held(live, value, where)) {
                            continue;
                        }

                        ++alone;

                        if (where.low < 0) {
                            ++before[where.low];
                        } else {
                            ++variable;
                        }

                        if (list) {
                            outs() << function.getName() << ": " << (where.low < 0 ? "before the object" : "at a variable offset")
                                   << "\n   " << *value << "\n    from" << *where.root << "\n    across" << i << "\n";
                        }
                    }
                }

                if (isa<PHINode>(i)) {
                    continue;
                }

                for (const Value *value : i.operands()) {
                    if (tracked(value)) {
                        live.insert(value);
                    }
                }
            }
        }
    }

    outs() << functions << " functions, " << with_reduced << " with a reduced loop\n"
           << across << " reduced addresses held across a call\n"
           << inside << " of them inside the object\n"
           << outside << " possibly outside it\n"
           << alone << " of those the only address of the object held there\n";

    for (auto &[distance, count] : before) {
        outs() << "  " << count << " start " << -distance << " bytes before the object\n";
    }

    if (variable) {
        outs() << "  " << variable << " are at a variable offset\n";
    }

    return 0;
}
