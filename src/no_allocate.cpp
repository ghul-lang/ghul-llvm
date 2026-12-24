#include "no_allocate.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"

#include <string>
#include <vector>

using namespace llvm;

namespace ghul_llvm {
namespace {

// On a function that must not allocate or throw.
constexpr const char *NO_ALLOCATE = "ghul-no-allocate";

// On a function that throws because a check failed. The value says what
// failed.
constexpr const char *CHECK_FAILED = "ghul-check-failed";

// libghul's function for a failed test for null.
constexpr const char *THROW_NULL_REFERENCE = "$ghul_throw_null_reference";
constexpr const char *NULL_REFERENCE = "Null reference.";

// `(what failed)`, which doesn't return.
constexpr const char *STOP = "$ghul_stop";

// `(what failed)`, called where a check has failed and code that can allocate
// follows, to make what is thrown. It stops the program in marked code, and
// is removed everywhere else.
constexpr const char *CHECK_FAILING = "$ghul_check_failing";

// Where the code goes, so that libghul can tell by its address that a fault
// is in it. A name that is a C identifier has the linker bound the section.
constexpr const char *SECTION = "ghul_no_allocate";

bool is_failed_check(const Function &function) {
    return function.hasFnAttribute(CHECK_FAILED) || function.getName() == THROW_NULL_REFERENCE;
}

// Functions outside the module that neither allocate nor throw.
bool is_allowed(const Function &function) {
    static const StringSet<> names = {"mmap", "munmap", "madvise", "mprotect", "write", "_exit", "abort", "getenv", "strtol", "memcpy", "memmove",
                                      "memset", "memcmp", "$libghul_out_of_memory", "$ghul_foreign_call_begin", "$ghul_foreign_call_end",
                                      "$ghul_root_table", "__errno_location", "$ghul_root_count", "$ghul_root_frame", "$ghul_stack_low",
                                      "$libghul_stack_high", "$ghul_thread_cells", "$libghul_heap_lock", "$libghul_heap_unlock",
                                      "$libghul_threads_begin", "$libghul_threads_stop", "$libghul_threads_resume", "$libghul_threads_next",
                                      "$libghul_threads_current", "$libghul_threads_unmap", STOP};

    return names.contains(function.getName()) || function.hasFnAttribute(NO_ALLOCATE);
}

const CallBase *as_call(const Instruction &instruction) {
    auto *call = dyn_cast<CallBase>(&instruction);
    return !call || isa<IntrinsicInst>(call) || call->isInlineAsm() ? nullptr : call;
}

class NoAllocate {
public:
    NoAllocate(Module &module) : module(module) {}

    bool run(DenseSet<const Function *> &functions) {
        if (!find()) {
            return false;
        }

        separate();

        for (auto &[original, function] : reached) {
            function->setSection(SECTION);
            redirect(*function);
            functions.insert(function);
        }

        remove_unused();
        remove_markers();
        return true;
    }

private:
    Module &module;

    // Each function that marked code runs, and the one that is to run in
    // its place: itself if it is marked, or a copy.
    MapVector<Function *, Function *> reached;

    // The function each was first found to be called from.
    DenseMap<const Function *, const Function *> caller;

    // The constant for each kind of failure.
    StringMap<Constant *> texts;

    // Reports `problem` at `call`, with the calls that led to it from a
    // marked function.
    bool fail(const Function *function, const CallBase &call, const Twine &problem) {
        std::string path;

        for (const Function *at = function; const Function *from = caller.lookup(at); at = from) {
            path = (Twine(" calls ") + at->getName() + ", which" + path).str();
            function = from;
        }

        errs() << "ghul-llvm: ";

        if (const DebugLoc &location = call.getDebugLoc()) {
            errs() << location->getFilename() << ":" << location.getLine() << ": ";
        }

        errs() << function->getName() << " must not allocate, but" << path << " " << problem << "\n";
        return false;
    }

    bool find() {
        SmallVector<Function *, 32> pending;

        for (Function &function : module) {
            if (!function.isDeclaration() && function.hasFnAttribute(NO_ALLOCATE)) {
                reached[&function] = &function;
                pending.push_back(&function);
            }
        }

        bool ok = true;

        while (!pending.empty()) {
            Function *function = pending.pop_back_val();

            for (const CallBase *call : calls_of(*function)) {
                Function *callee = call->getCalledFunction();

                if (!callee) {
                    ok = fail(function, *call, "makes a call through a pointer");
                } else if (is_failed_check(*callee) || callee->getName() == CHECK_FAILING) {
                    if (is_caught(*call)) {
                        ok = fail(function, *call, "has a check inside a try, and stops the program if the check fails");
                    }
                } else if (callee->getName() == "$ghul_throw") {
                    ok = fail(function, *call, "throws an exception");
                } else if (callee->isDeclaration()) {
                    if (!is_allowed(*callee)) {
                        ok = fail(function, *call, "calls " + callee->getName());
                    }
                } else if (!reached.contains(callee)) {
                    reached[callee] = nullptr;
                    caller[callee] = function;
                    pending.push_back(callee);
                }
            }
        }

        return ok;
    }

    // The calls `function` can make in marked code: not the ones that follow
    // a failed check.
    std::vector<const CallBase *> calls_of(const Function &function) {
        std::vector<const CallBase *> calls;
        SmallVector<const BasicBlock *, 32> pending = {&function.getEntryBlock()};
        SmallPtrSet<const BasicBlock *, 32> seen = {&function.getEntryBlock()};

        while (!pending.empty()) {
            const BasicBlock *block = pending.pop_back_val();
            bool stopped = false;

            for (const Instruction &instruction : *block) {
                if (const CallBase *call = as_call(instruction)) {
                    calls.push_back(call);

                    if (const Function *callee = call->getCalledFunction(); callee && callee->getName() == CHECK_FAILING) {
                        stopped = true;
                        break;
                    }
                }
            }

            if (!stopped) {
                for (const BasicBlock *next : successors(block)) {
                    if (seen.insert(next).second) {
                        pending.push_back(next);
                    }
                }
            }
        }

        return calls;
    }

    // Whether the function catches what is thrown for the failed check
    // `call` reports. Every call in a try is an invoke, and only an invoke
    // leads from a failed check to anything but the end of the function.
    bool is_caught(const CallBase &call) {
        SmallVector<const BasicBlock *, 8> pending = {call.getParent()};
        SmallPtrSet<const BasicBlock *, 8> seen = {call.getParent()};

        while (!pending.empty()) {
            const BasicBlock *block = pending.pop_back_val();

            if (isa<InvokeInst>(block->getTerminator())) {
                return true;
            }

            for (const BasicBlock *next : successors(block)) {
                if (seen.insert(next).second) {
                    pending.push_back(next);
                }
            }
        }

        return false;
    }

    void separate() {
        for (auto &[original, function] : reached) {
            if (function) {
                continue;
            }

            ValueToValueMapTy values;
            function = CloneFunction(original, values);
            function->setLinkage(GlobalValue::InternalLinkage);
            function->setVisibility(GlobalValue::DefaultVisibility);
            function->setDSOLocal(true);
            function->setComdat(nullptr);
        }
    }

    void redirect(Function &function) {
        SmallVector<CallBase *, 32> calls;

        for (Instruction &instruction : instructions(function)) {
            if (as_call(instruction)) {
                calls.push_back(cast<CallBase>(&instruction));
            }
        }

        bool stops = false;

        for (CallBase *call : calls) {
            Function *callee = call->getCalledFunction();

            if (!callee) {
                continue;
            }

            if (is_failed_check(*callee)) {
                stops |= stop(call, text_of(*callee));
            } else if (callee->getName() == CHECK_FAILING) {
                stops |= stop(call, call->getArgOperand(0));
            } else if (auto at = reached.find(callee); at != reached.end()) {
                call->setCalledFunction(at->second);
            }
        }

        if (stops) {
            removeUnreachableBlocks(function);
        }
    }

    // Puts a call that stops the program in place of `call`. Nothing after it
    // runs.
    bool stop(CallBase *call, Value *what) {
        IRBuilder<> builder(call);

        FunctionCallee target = module.getOrInsertFunction(STOP, FunctionType::get(builder.getVoidTy(), {builder.getPtrTy()}, false));

        CallInst *stopping = builder.CreateCall(target, {what});
        stopping->setDoesNotReturn();
        stopping->setDoesNotThrow();

        // Its address is what says which check it was.
        stopping->addFnAttr(Attribute::NoMerge);

        // Not removed, since a call later in the block can be in the list
        // redirect is working through; the blocks go once it is done.
        BasicBlock *block = call->getParent();
        block->splitBasicBlock(call);
        block->getTerminator()->eraseFromParent();
        new UnreachableInst(module.getContext(), block);
        return true;
    }

    Constant *text_of(const Function &callee) {
        StringRef what = callee.hasFnAttribute(CHECK_FAILED) ? callee.getFnAttribute(CHECK_FAILED).getValueAsString() : NULL_REFERENCE;
        Constant *&text = texts[what];

        if (!text) {
            Constant *bytes = ConstantDataArray::getString(module.getContext(), what);
            auto *global = new GlobalVariable(module, bytes->getType(), true, GlobalValue::PrivateLinkage, bytes, "$ghul_check");
            global->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
            text = global;
        }

        return text;
    }

    void remove_markers() {
        if (Function *marker = module.getFunction(CHECK_FAILING)) {
            for (User *user : make_early_inc_range(marker->users())) {
                if (auto *call = dyn_cast<CallInst>(user)) {
                    call->eraseFromParent();
                }
            }
        }
    }

    void remove_unused() {
        for (bool removed = true; removed;) {
            removed = false;

            for (auto &[original, function] : reached) {
                if (original && original != function && original->hasLocalLinkage() && original->use_empty()) {
                    original->eraseFromParent();
                    original = nullptr;
                    removed = true;
                }
            }
        }
    }
};

} // namespace

void keep_no_allocate(Module &module) {
    SmallVector<Function *, 32> pending;
    DenseSet<const Function *> reached;

    if (Function *marker = module.getFunction(CHECK_FAILING)) {
        // Kept, but in the way of nothing: what it does can't be seen by the
        // code around it.
        marker->setDoesNotThrow();
        marker->addFnAttr(Attribute::WillReturn);
        marker->addFnAttr(Attribute::Cold);
        marker->setMemoryEffects(MemoryEffects::inaccessibleMemOnly());
    }

    for (Function &function : module) {
        if (function.hasFnAttribute(NO_ALLOCATE) && !function.isDeclaration()) {
            // Inlined into an unmarked caller, it would lose the mark.
            function.removeFnAttr(Attribute::AlwaysInline);
            function.addFnAttr(Attribute::NoInline);
            reached.insert(&function);
            pending.push_back(&function);
        }
    }

    while (!pending.empty()) {
        for (Instruction &instruction : instructions(*pending.pop_back_val())) {
            if (!as_call(instruction)) {
                continue;
            }

            auto *call = cast<CallBase>(&instruction);
            Function *callee = call->getCalledFunction();

            if (!callee) {
                continue;
            }

            if (is_failed_check(*callee) || callee->getName() == CHECK_FAILING) {
                // Two checks that share a call would share a location.
                call->addFnAttr(Attribute::NoMerge);
            } else if (!callee->isDeclaration() && reached.insert(callee).second) {
                pending.push_back(callee);
            }
        }
    }
}

bool stop_at_failed_checks(Module &module, DenseSet<const Function *> &functions) {
    return NoAllocate(module).run(functions);
}

} // namespace ghul_llvm
