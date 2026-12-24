#include "roots.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"

using namespace llvm;

namespace ghul_llvm {
namespace {

// What the collector calls to find the roots, defined here.
constexpr const char *ROOT_TABLE = "$ghul_root_table";
constexpr const char *ROOT_COUNT = "$ghul_root_count";
constexpr const char *ROOT_FRAME = "$ghul_root_frame";

// What a collector that scans the stack calls instead of ROOT_FRAME, to find
// the lowest address it has to read.
constexpr const char *STACK_LOW = "$ghul_stack_low";

// The calling thread's own memory of the collector's, and the thread-local
// variable of libghul's that has it.
constexpr const char *THREAD_CELLS = "$ghul_thread_cells";
constexpr const char *THREAD_CELLS_VARIABLE = "$libghul_thread_cells";

// The collector's one call back into the program: `(finalizer, object)`.
constexpr const char *RUN_FINALIZER = "$ghul_run_finalizer";

// The newest frame: { the one before it, how many words follow, the words }.
constexpr const char *FRAME_TOP = "$ghul_root_frame_top";
constexpr uint64_t FRAME_HEADER = 16;

// On the function that collects.
constexpr const char *COLLECTS = "ghul-collects";

// On a global whose type, as the program gave it, has no reference in it.
constexpr const char *NO_REFERENCES = "ghul-no-references";

bool fail(const Twine &message) {
    errs() << "ghul-llvm: " << message << "\n";
    return false;
}

bool holds_pointer(Type *type) {
    if (type->isPointerTy()) {
        return true;
    }

    for (Type *part : type->subtypes()) {
        if (holds_pointer(part)) {
            return true;
        }
    }

    return false;
}

// Functions outside the module that neither collect nor call back into it.
// Everything else outside the module is taken to do both.
bool is_leaf(const Function &function) {
    static const StringSet<> names = {
        "$ghul_caught",         "$ghul_identity_hash",  "$ghul_host_write",     "$ghul_host_flush",
        "$ghul_host_thread_id", "$ghul_host_monotonic_milliseconds", "$ghul_host_wall_clock_milliseconds",
        "$ghul_host_random_u32", "memcmp",  "memcpy", "memmove", "memset", "strlen", "malloc", "calloc", "realloc", "free",
        "__errno_location", "$ghul_stop"};

    return names.contains(function.getName()) || function.getName().starts_with("$ghul_host_math_") ||
           function.doesNotAccessMemory();
}

class Roots {
public:
    Roots(Module &module, const DenseSet<const Function *> &no_allocate) : module(module), no_allocate(no_allocate), layout(module.getDataLayout()), context(module.getContext()) {}

    bool run(bool verbose) {
        if (const Function *low = module.getFunction(STACK_LOW); low && low->isDeclaration() && !low->use_empty()) {
            return scan_stack(verbose);
        }

        find_collecting();

        top = new GlobalVariable(module, pointer_type(), false, GlobalValue::InternalLinkage,
                                 ConstantPointerNull::get(pointer_type()), FRAME_TOP);

        if (!add_accessors()) {
            return false;
        }

        bool good = true;

        for (Function &function : module) {
            if (!function.isDeclaration() && !no_allocate.contains(&function)) {
                good &= add_to(function);
            }
        }

        if (!good) {
            return false;
        }

        if (verbose) {
            errs() << "roots: " << frames << " frames, " << recorded << " values, " << integers << " of them integers, "
                   << bases << " bases added, " << tables << " globals\n";
        }

        return true;
    }

private:
    // The collector reads the stack itself, so no function records anything.
    // One that asks for the lowest address first puts every register a call
    // preserves in its own frame, which is above that address.
    bool scan_stack(bool verbose) {
        SmallSetVector<Function *, 4> scanning;

        for (const User *user : module.getFunction(STACK_LOW)->users()) {
            if (auto *call = dyn_cast<CallBase>(user)) {
                scanning.insert(const_cast<Function *>(call->getFunction()));
            }
        }

        if (!add_accessors()) {
            return false;
        }

        for (Function *function : scanning) {
            IRBuilder<> builder(&*function->getEntryBlock().getFirstInsertionPt());
            builder.CreateCall(Intrinsic::getOrInsertDeclaration(&module, Intrinsic::eh_unwind_init));

            // A tail call would give up the frame before the scan.
            for (Instruction &instruction : instructions(*function)) {
                if (auto *call = dyn_cast<CallInst>(&instruction); call && !isa<IntrinsicInst>(call)) {
                    if (call->isMustTailCall()) {
                        return fail(function->getName() + " scans the stack, and makes a call that must reuse its stack");
                    }

                    call->setTailCallKind(CallInst::TCK_NoTail);
                }
            }
        }

        if (verbose) {
            errs() << "roots: the stack is scanned, " << tables << " globals\n";
        }

        return true;
    }

    Module &module;

    // Nothing they call can collect, and the collector's own functions run
    // while the frames describe the program.
    const DenseSet<const Function *> &no_allocate;

    const DataLayout &layout;
    LLVMContext &context;

    GlobalVariable *top = nullptr;
    DenseSet<const Function *> collecting;

    unsigned frames = 0, recorded = 0, integers = 0, bases = 0, tables = 0;

    using Values = SmallSetVector<Value *, 16>;
    using Live = DenseSet<Value *>;

    PointerType *pointer_type() { return PointerType::get(context, 0); }
    IntegerType *word_type() { return Type::getInt64Ty(context); }

    // --- Where a collection can happen -------------------------------------

    bool can_collect(const CallBase &call) const {
        if (isa<IntrinsicInst>(call) || call.isInlineAsm()) {
            return false;
        }

        const Function *callee = call.getCalledFunction();
        return !callee || collecting.contains(callee);
    }

    void find_collecting() {
        DenseMap<const Function *, SmallVector<const Function *, 4>> callers;
        SmallVector<const Function *, 64> pending;

        auto add = [&](const Function *function) {
            if (collecting.insert(function).second) {
                pending.push_back(function);
            }
        };

        for (const Function &function : module) {
            if (function.hasFnAttribute(COLLECTS)) {
                add(&function);
            }

            if (function.isDeclaration()) {
                if (!function.isIntrinsic() && !is_leaf(function)) {
                    add(&function);
                }

                continue;
            }

            for (const Instruction &instruction : instructions(function)) {
                auto *call = dyn_cast<CallBase>(&instruction);

                if (!call || isa<IntrinsicInst>(call) || call->isInlineAsm()) {
                    continue;
                }

                if (const Function *callee = call->getCalledFunction()) {
                    callers[callee].push_back(&function);
                } else {
                    add(&function);
                }
            }
        }

        while (!pending.empty()) {
            for (const Function *caller : callers.lookup(pending.pop_back_val())) {
                add(caller);
            }
        }
    }

    // --- What the collector reads -------------------------------------------

    bool add_accessors() {
        StructType *row = StructType::get(context, {pointer_type(), word_type()});
        SmallVector<Constant *, 64> rows;

        for (GlobalVariable &global : module.globals()) {
            if (global.isDeclaration() || global.isConstant() || &global == top || global.getName().starts_with("llvm.") ||
                global.hasAttribute(NO_REFERENCES)) {
                continue;
            }

            if (global.isThreadLocal()) {
                return fail("the global " + global.getName() + " can hold a reference for each thread, which the collector written in ghūl does not support");
            }

            uint64_t words = divideCeil(layout.getTypeStoreSize(global.getValueType()).getFixedValue(), 8);
            rows.push_back(ConstantStruct::get(row, {&global, ConstantInt::get(word_type(), words)}));
        }

        tables = rows.size();

        ArrayType *type = ArrayType::get(row, rows.size());
        auto *table = new GlobalVariable(module, type, true, GlobalValue::InternalLinkage, ConstantArray::get(type, rows), "$ghul_root_globals");

        auto define = [&](const char *name, auto answer) {
            Function *function = module.getFunction(name);

            if (!function || !function->isDeclaration()) {
                return;
            }

            IRBuilder<> builder(BasicBlock::Create(context, "entry", function));
            Value *value = answer(builder);

            builder.CreateRet(function->getReturnType()->isPointerTy() || !value->getType()->isPointerTy()
                                  ? value : builder.CreatePtrToInt(value, function->getReturnType()));
        };

        if (Function *run = module.getFunction(RUN_FINALIZER); run && run->isDeclaration()) {
            IRBuilder<> builder(BasicBlock::Create(context, "entry", run));
            Value *finalizer = run->getArg(0), *object = run->getArg(1);

            if (!finalizer->getType()->isPointerTy()) {
                finalizer = builder.CreateIntToPtr(finalizer, pointer_type());
            }

            if (!object->getType()->isPointerTy()) {
                object = builder.CreateIntToPtr(object, pointer_type());
            }

            builder.CreateCall(FunctionType::get(builder.getVoidTy(), {pointer_type()}, false), finalizer, {object});
            builder.CreateRetVoid();
        }

        define(ROOT_TABLE, [&](IRBuilder<> &) -> Value * { return table; });
        define(ROOT_COUNT, [&](IRBuilder<> &) -> Value * { return ConstantInt::get(word_type(), rows.size()); });

        // Never inlined, so that its own frame is below its caller's.
        if (Function *low = module.getFunction(STACK_LOW); low && low->isDeclaration()) {
            low->addFnAttr(Attribute::NoInline);
            define(STACK_LOW, [&](IRBuilder<> &builder) -> Value * {
                return builder.CreateIntrinsic(Intrinsic::frameaddress, {pointer_type()}, {builder.getInt32(0)});
            });
        }

        if (top) define(ROOT_FRAME, [&](IRBuilder<> &builder) -> Value * { return builder.CreateLoad(pointer_type(), top); });

        return true;
    }

    // --- The values a function has to record --------------------------------

    // The value `value` is an address within, following address arithmetic
    // back as far as a phi or a select.
    static Value *strip(Value *value) {
        for (;;) {
            if (auto *offset = dyn_cast<GEPOperator>(value); offset && !offset->getType()->isVectorTy()) {
                value = offset->getPointerOperand();
            } else if (auto *freeze = dyn_cast<FreezeInst>(value)) {
                value = freeze->getOperand(0);
            } else if (auto *intrinsic = dyn_cast<IntrinsicInst>(value);
                       intrinsic && (intrinsic->getIntrinsicID() == Intrinsic::launder_invariant_group ||
                                     intrinsic->getIntrinsicID() == Intrinsic::strip_invariant_group ||
                                     intrinsic->getIntrinsicID() == Intrinsic::ptrmask)) {
                value = intrinsic->getArgOperand(0);
            } else {
                return value;
            }
        }
    }

    // The base of each phi and select that joins addresses within objects.
    // Such an address can be past the end of its object, where nothing says
    // which object it belongs to, so the object is carried beside it.
    DenseMap<Value *, Value *> joined;

    static SmallVector<Value *, 4> joins(Value *value) {
        if (auto *phi = dyn_cast<PHINode>(value)) {
            return SmallVector<Value *, 4>(phi->incoming_values());
        }

        if (auto *select = dyn_cast<SelectInst>(value)) {
            return {select->getTrueValue(), select->getFalseValue()};
        }

        return {};
    }

    void add_bases(Function &function) {
        joined.clear();

        SmallVector<Instruction *, 16> candidates;

        for (Instruction &instruction : instructions(function)) {
            if (instruction.getType()->isPointerTy() && (isa<PHINode>(instruction) || isa<SelectInst>(instruction))) {
                candidates.push_back(&instruction);
            }
        }

        SmallSetVector<Instruction *, 16> derived;

        for (bool again = true; again;) {
            again = false;

            for (Instruction *candidate : candidates) {
                if (derived.contains(candidate)) {
                    continue;
                }

                for (Value *from : joins(candidate)) {
                    Value *base = strip(from);

                    if (base != from || (isa<Instruction>(base) && derived.contains(cast<Instruction>(base)))) {
                        again |= derived.insert(candidate);
                        break;
                    }
                }
            }
        }

        for (Instruction *join : derived) {
            IRBuilder<> builder(join);

            if (auto *phi = dyn_cast<PHINode>(join)) {
                joined[join] = builder.CreatePHI(pointer_type(), phi->getNumIncomingValues(), "base");
            } else {
                auto *select = cast<SelectInst>(join);
                Value *none = PoisonValue::get(pointer_type());
                // Inserted rather than built, so that it is not folded.
                joined[join] = SelectInst::Create(select->getCondition(), none, none, "base", join->getIterator());
            }

            ++bases;
        }

        for (Instruction *join : derived) {
            if (auto *phi = dyn_cast<PHINode>(join)) {
                auto *base = cast<PHINode>(joined[join]);

                for (unsigned i = 0; i < phi->getNumIncomingValues(); ++i) {
                    base->addIncoming(base_of(phi->getIncomingValue(i)), phi->getIncomingBlock(i));
                }
            } else {
                auto *select = cast<SelectInst>(join);
                auto *base = cast<SelectInst>(joined[join]);

                base->setTrueValue(base_of(select->getTrueValue()));
                base->setFalseValue(base_of(select->getFalseValue()));
            }
        }
    }

    Value *base_of(Value *value) const {
        if (!value->getType()->isPointerTy()) {
            return value;
        }

        Value *base = strip(value);
        auto found = joined.find(base);

        return found == joined.end() ? base : found->second;
    }

    // Integers that can be a reference, or part of one, on its way to memory
    // or back to a pointer, each with the values that have to be recorded
    // for it to be usable. The optimiser copies a struct through integers,
    // and a program can compute an address as one. An integer that is
    // computed keeps what it was computed from, since it may no longer point
    // into the object itself.
    DenseMap<Value *, SmallVector<Value *, 2>> carriers;

    // Whether a value of this type is wide enough to be a whole reference.
    bool can_carry(Type *type) const {
        if (type->isAggregateType()) {
            return any_of(type->subtypes(), [&](Type *part) { return can_carry(part); }) ||
                   (type->isArrayTy() && can_carry(type->getArrayElementType()));
        }

        return type->isIntOrIntVectorTy() && layout.getTypeSizeInBits(type).getFixedValue() >= 64;
    }

    static bool is_integer(const Value *value) {
        Type *type = value->getType();
        return type->isIntOrIntVectorTy() || type->isAggregateType();
    }

    // Whether `user` computes its result from its operands and nothing else.
    static bool computes(const Value *value) {
        if (isa<BinaryOperator>(value) || isa<TruncInst>(value) || isa<ZExtInst>(value) || isa<SExtInst>(value) ||
            isa<BitCastInst>(value) || isa<FreezeInst>(value) || isa<PtrToIntInst>(value) || isa<PtrToAddrInst>(value) ||
            isa<InsertElementInst>(value) || isa<ExtractElementInst>(value) || isa<ShuffleVectorInst>(value) ||
            isa<InsertValueInst>(value) || isa<ExtractValueInst>(value)) {
            return true;
        }

        auto *intrinsic = dyn_cast<IntrinsicInst>(value);
        return intrinsic && !intrinsic->getType()->isVoidTy() && intrinsic->doesNotAccessMemory();
    }

    // Whether `user` passes `value` on without computing with it.
    static bool moves(const User *user) {
        if (isa<PHINode>(user) || isa<SelectInst>(user) || isa<FreezeInst>(user) || isa<InsertElementInst>(user) ||
            isa<ExtractElementInst>(user) || isa<ShuffleVectorInst>(user) || isa<InsertValueInst>(user) || isa<ExtractValueInst>(user) ||
            isa<TruncInst>(user) || isa<ZExtInst>(user) || isa<BitCastInst>(user)) {
            return true;
        }

        // Part of a wider integer, or parts put together.
        auto *binary = dyn_cast<BinaryOperator>(user);
        return binary && (binary->getOpcode() == Instruction::LShr || binary->getOpcode() == Instruction::Shl ||
                          binary->getOpcode() == Instruction::Or);
    }

    // Whether `value` is the upper half of an address, read or received as an
    // integer too narrow to be a reference.
    //
    // What this does not find is a reference copied from one place in memory
    // to another as two halves, both of them held across a collection: they
    // cannot be told from two small integers. The optimiser is not known to
    // copy an aligned word that way.
    bool is_high_part(Value *value) const {
        auto *shift = dyn_cast<BinaryOperator>(value);

        if (!shift || shift->getOpcode() != Instruction::Shl) {
            return false;
        }

        auto *amount = dyn_cast<ConstantInt>(shift->getOperand(1));
        auto *wide = dyn_cast<ZExtInst>(shift->getOperand(0));

        return amount && amount->getValue().uge(32) && wide && !can_carry(wide->getOperand(0)->getType()) &&
               (isa<LoadInst>(wide->getOperand(0)) || isa<CallBase>(wide->getOperand(0)) || isa<Argument>(wide->getOperand(0)));
    }

    // Returns false if part of a reference is chosen between, and so held
    // where nothing recorded shows which object it is part of.
    bool find_carriers(Function &function) {
        carriers.clear();

        DenseSet<Value *> from, addresses, reach;
        SmallVector<Value *, 32> pending;

        auto start = [&](DenseSet<Value *> &found, Value *value) {
            if (is_integer(value) && found.insert(value).second) {
                pending.push_back(value);
            }
        };

        for (Argument &argument : function.args()) {
            if (can_carry(argument.getType())) {
                start(from, &argument);
            }
        }

        for (Instruction &instruction : instructions(function)) {
            if (isa<PtrToIntInst>(instruction) || isa<PtrToAddrInst>(instruction) ||
                ((isa<LoadInst>(instruction) || isa<CallBase>(instruction)) && can_carry(instruction.getType()))) {
                start(from, &instruction);
            }
        }

        while (!pending.empty()) {
            for (User *user : pending.pop_back_val()->users()) {
                if (moves(user)) {
                    start(from, user);
                }
            }
        }

        for (Instruction &instruction : instructions(function)) {
            if (isa<PtrToIntInst>(instruction) || isa<PtrToAddrInst>(instruction)) {
                start(addresses, &instruction);
            }
        }

        while (!pending.empty()) {
            for (User *user : pending.pop_back_val()->users()) {
                if (computes(user) || isa<PHINode>(user) || isa<SelectInst>(user)) {
                    start(addresses, user);
                }
            }
        }

        // Back from where one is used: through moves alone from memory, and
        // through any computation from a pointer.
        for (Instruction &instruction : instructions(function)) {
            Value *stored = nullptr;

            if (auto *store = dyn_cast<StoreInst>(&instruction)) {
                stored = store->getValueOperand();
            } else if (isa<ReturnInst>(instruction) && instruction.getNumOperands() == 1) {
                stored = instruction.getOperand(0);
            }

            if (stored && from.contains(stored)) {
                start(reach, stored);
            }
        }

        while (!pending.empty()) {
            if (auto *user = dyn_cast<Instruction>(pending.pop_back_val()); user && moves(user)) {
                for (Value *operand : user->operands()) {
                    if (from.contains(operand)) {
                        start(reach, operand);
                    }
                }
            }
        }

        for (Instruction &instruction : instructions(function)) {
            if (isa<IntToPtrInst>(instruction)) {
                start(reach, instruction.getOperand(0));
            }
        }

        while (!pending.empty()) {
            Value *value = pending.pop_back_val();

            if (computes(value) || isa<PHINode>(value) || isa<SelectInst>(value)) {
                for (Value *operand : cast<Instruction>(value)->operands()) {
                    if (!isa<Constant>(operand)) {
                        start(reach, operand);
                    }
                }
            }
        }

        for (Value *value : reach) {
            if (is_high_part(value)) {
                return fail(function.getName() + " puts a reference together from parts, which the collector written in ghūl cannot follow");
            }

            SmallPtrSet<Value *, 8> seen{value};
            SmallVector<Value *, 2> &sources = carriers[value];
            SmallVector<Value *, 8> parts{value};
            bool joins_parts = false, chosen_part = false;

            while (!parts.empty()) {
                Value *part = parts.pop_back_val();

                if (auto *binary = dyn_cast<BinaryOperator>(part);
                    binary && binary->getOpcode() == Instruction::Or && !isa<Constant>(binary->getOperand(1))) {
                    joins_parts = true;
                }

                if (part->getType()->isPtrOrPtrVectorTy()) {
                    sources.push_back(part);
                } else if (computes(part)) {
                    for (Value *operand : cast<Instruction>(part)->operands()) {
                        if (!isa<Constant>(operand) && (is_integer(operand) || operand->getType()->isPtrOrPtrVectorTy()) &&
                            seen.insert(operand).second) {
                            parts.push_back(operand);
                        }
                    }
                } else if (can_carry(part->getType())) {
                    sources.push_back(part);
                } else if (addresses.contains(part) && !part->getType()->isIntegerTy(1)) {
                    chosen_part = true;
                }
            }

            // On its own such a part is a number: what a union holds, read as
            // an integer whichever variant it is.
            if (joins_parts && chosen_part && can_carry(value->getType())) {
                return fail(function.getName() + " chooses between parts of references, which the collector written in ghūl cannot follow");
            }
        }

        return true;
    }

    // Adds what has to be recorded for `value` to be usable.
    void use(Value *value, Live &live) const {
        if (auto found = carriers.find(value); found != carriers.end()) {
            for (Value *source : found->second) {
                record(source, live);
            }
        } else if (holds_pointer(value->getType())) {
            record(value, live);
        }
    }

    void record(Value *value, Live &live) const {
        Value *base = base_of(value);

        if (!isa<Instruction>(base) && !isa<Argument>(base)) {
            return;
        }

        if (isa<AllocaInst>(base)) {
            return;
        }

        if (auto *intrinsic = dyn_cast<IntrinsicInst>(base); intrinsic && intrinsic->getIntrinsicID() == Intrinsic::threadlocal_address) {
            return;
        }

        live.insert(base);

        // A pointer made from an integer may not point into the object.
        if (auto *made = dyn_cast<IntToPtrInst>(base)) {
            if (auto found = carriers.find(made->getOperand(0)); found != carriers.end()) {
                for (Value *source : found->second) {
                    if (!live.contains(base_of(source))) {
                        record(source, live);
                    }
                }
            }
        }
    }

    void step(Instruction &instruction, Live &live) const {
        live.erase(&instruction);

        if (isa<PHINode>(instruction)) {
            return;
        }

        for (Value *operand : instruction.operands()) {
            use(operand, live);
        }
    }

    void leaving(BasicBlock &block, const DenseMap<BasicBlock *, Live> &entering, Live &live) const {
        for (BasicBlock *next : successors(&block)) {
            if (auto found = entering.find(next); found != entering.end()) {
                live.insert(found->second.begin(), found->second.end());
            }

            for (PHINode &phi : next->phis()) {
                live.erase(&phi);
            }
        }

        for (BasicBlock *next : successors(&block)) {
            for (PHINode &phi : next->phis()) {
                use(phi.getIncomingValueForBlock(&block), live);
            }
        }
    }

    // Every value held across a call that can collect.
    Values held_across_calls(Function &function) {
        DenseMap<BasicBlock *, Live> entering;

        for (bool again = true; again;) {
            again = false;

            for (BasicBlock &block : reverse(function)) {
                Live live;
                leaving(block, entering, live);

                for (Instruction &instruction : reverse(block)) {
                    step(instruction, live);
                }

                Live &known = entering[&block];

                if (live.size() != known.size()) {
                    known = std::move(live);
                    again = true;
                }
            }
        }

        DenseSet<Value *> found;

        for (BasicBlock &block : function) {
            Live live;
            leaving(block, entering, live);

            for (Instruction &instruction : reverse(block)) {
                if (auto *call = dyn_cast<CallBase>(&instruction); call && can_collect(*call)) {
                    Live across = live;
                    across.erase(call);

                    // A function in the module keeps what it is given for as
                    // long as it needs it. One outside it keeps nothing, and
                    // may call back into the module.
                    if (const Function *callee = call->getCalledFunction(); callee && callee->isDeclaration()) {
                        for (Value *argument : call->args()) {
                            use(argument, across);
                        }
                    }

                    found.insert(across.begin(), across.end());
                }

                step(instruction, live);
            }
        }

        // In the order of the function, so the output is the same each time.
        Values values;

        for (Argument &argument : function.args()) {
            if (found.contains(&argument)) {
                values.insert(&argument);
            }
        }

        for (Instruction &instruction : instructions(function)) {
            if (found.contains(&instruction)) {
                values.insert(&instruction);
            }
        }

        return values;
    }

    // Whether a reference can be written to `alloca`, whatever its type says.
    bool can_hold_reference(AllocaInst &alloca) const {
        if (holds_pointer(alloca.getAllocatedType())) {
            return true;
        }

        SmallVector<Value *, 8> pending{&alloca};
        DenseSet<Value *> seen{&alloca};

        while (!pending.empty()) {
            Value *address = pending.pop_back_val();

            for (User *user : address->users()) {
                if (auto *load = dyn_cast<LoadInst>(user)) {
                    if (holds_pointer(load->getType())) {
                        return true;
                    }
                } else if (auto *store = dyn_cast<StoreInst>(user)) {
                    Value *value = store->getValueOperand();

                    if (value == address || holds_pointer(value->getType()) || carriers.contains(value)) {
                        return true;
                    }
                } else if (isa<MemTransferInst>(user)) {
                    return true;
                } else if (isa<GEPOperator>(user) || isa<PHINode>(user) || isa<SelectInst>(user) || isa<FreezeInst>(user)) {
                    if (seen.insert(user).second) {
                        pending.push_back(user);
                    }
                } else if (auto *call = dyn_cast<CallBase>(user); call && !isa<IntrinsicInst>(call)) {
                    // Only a buffer of characters or numbers is given to a leaf.
                    if (can_collect(*call)) {
                        return true;
                    }
                }
            }
        }

        return false;
    }

    // --- Recording them -------------------------------------------------------

    // Where a value can first be stored after it is defined.
    static Instruction *after(Value *value, Instruction *begin) {
        if (isa<Argument>(value)) {
            return begin;
        }

        if (auto *invoke = dyn_cast<InvokeInst>(value)) {
            BasicBlock *normal = invoke->getNormalDest();

            if (!normal->getSinglePredecessor()) {
                normal = SplitEdge(invoke->getParent(), normal);
            }

            return &*normal->getFirstInsertionPt();
        }

        auto *instruction = cast<Instruction>(value);

        return isa<PHINode>(value) ? &*instruction->getParent()->getFirstInsertionPt() : instruction->getNextNode();
    }

    bool add_to(Function &function) {
        SmallVector<LandingPadInst *, 8> pads;
        bool collects = false;

        for (Instruction &instruction : instructions(function)) {
            if (auto *pad = dyn_cast<LandingPadInst>(&instruction)) {
                pads.push_back(pad);
            } else if (auto *call = dyn_cast<CallBase>(&instruction)) {
                collects |= can_collect(*call);
            }
        }

        if (!collects) {
            return true;
        }

        add_bases(function);
        if (!find_carriers(function)) {
            return false;
        }

        Values values = held_across_calls(function);
        SmallVector<AllocaInst *, 8> locals;

        for (Instruction &instruction : instructions(function)) {
            if (auto *alloca = dyn_cast<AllocaInst>(&instruction); alloca && can_hold_reference(*alloca)) {
                if (!alloca->isStaticAlloca()) {
                    return fail(function.getName() + " holds references in a block of the stack whose size is not fixed");
                }

                locals.push_back(alloca);
            }
        }

        if (values.empty() && locals.empty()) {
            // An exception caught here came past frames that are gone.
            if (!pads.empty()) {
                IRBuilder<> builder(&*function.getEntryBlock().getFirstNonPHIOrDbgOrAlloca());
                Value *previous = builder.CreateLoad(pointer_type(), top);

                for (LandingPadInst *pad : pads) {
                    IRBuilder<>(pad->getNextNode()).CreateStore(previous, top);
                }
            }

            return true;
        }

        ++frames;

        // What the optimiser worked out before the function wrote to a frame.
        function.removeFnAttr(Attribute::Memory);
        recorded += values.size();

        // Each value's place in the frame, in bytes from its start.
        uint64_t size = FRAME_HEADER;
        Align alignment(16);
        MapVector<Value *, uint64_t> places;

        auto place = [&](Value *value, Type *type, uint64_t count, Align wanted) {
            alignment = std::max(alignment, wanted);
            size = alignTo(size, wanted);
            places[value] = size;
            size = alignTo(size + layout.getTypeAllocSize(type).getFixedValue() * count, 8);
        };

        for (Value *value : values) {
            integers += !holds_pointer(value->getType());
            place(value, value->getType(), 1, std::max(Align(8), layout.getABITypeAlign(value->getType())));
        }

        for (AllocaInst *local : locals) {
            place(local, local->getAllocatedType(), cast<ConstantInt>(local->getArraySize())->getZExtValue(), std::max(Align(8), local->getAlign()));
        }

        Type *byte = Type::getInt8Ty(context);
        IRBuilder<> builder(&*function.getEntryBlock().begin());

        AllocaInst *frame = builder.CreateAlloca(ArrayType::get(byte, size), nullptr, "roots");
        frame->setAlignment(alignment);

        // After the other allocas, so they stay the static ones.
        Instruction *begin = &*function.getEntryBlock().getFirstNonPHIOrDbgOrAlloca();
        DenseMap<AllocaInst *, Value *> moved;

        builder.SetInsertPoint(begin);
        builder.CreateMemSet(builder.CreateConstGEP1_64(byte, frame, FRAME_HEADER), builder.getInt8(0), size - FRAME_HEADER, Align(8));

        Value *previous = builder.CreateLoad(pointer_type(), top);

        builder.CreateStore(previous, frame);
        builder.CreateStore(builder.getInt64((size - FRAME_HEADER) / 8), builder.CreateConstGEP1_64(byte, frame, 8));
        builder.CreateStore(frame, top);

        for (Value *value : values) {
            IRBuilder<> store(after(value, begin));
            store.CreateAlignedStore(value, store.CreateConstGEP1_64(byte, frame, places[value]), Align(8));
        }

        for (AllocaInst *local : locals) {
            SmallVector<Instruction *, 4> lifetimes;

            for (User *user : local->users()) {
                if (auto *intrinsic = dyn_cast<IntrinsicInst>(user); intrinsic && intrinsic->isLifetimeStartOrEnd()) {
                    lifetimes.push_back(intrinsic);
                }
            }

            for (Instruction *lifetime : lifetimes) {
                lifetime->eraseFromParent();
            }

            IRBuilder<> at(frame->getNextNode());
            local->replaceAllUsesWith(at.CreateConstGEP1_64(byte, frame, places[local]));
            local->eraseFromParent();
        }

        for (Instruction &instruction : instructions(function)) {
            if (auto *call = dyn_cast<CallInst>(&instruction)) {
                if (call->isMustTailCall()) {
                    return fail(function.getName() + " holds references across a call that must reuse its stack");
                }

                call->setTailCallKind(CallInst::TCK_None);
            } else if (isa<ReturnInst>(instruction) || isa<ResumeInst>(instruction)) {
                IRBuilder<>(&instruction).CreateStore(previous, top);
            }
        }

        for (LandingPadInst *pad : pads) {
            IRBuilder<>(pad->getNextNode()).CreateStore(frame, top);
        }

        return true;
    }
};

} // namespace

bool keep_collector_calls(Module &module) {
    // Asked before optimisation, which can turn an object that only one
    // global ever holds into a global of bytes, and a struct into words.
    for (GlobalVariable &global : module.globals()) {
        if (!holds_pointer(global.getValueType())) {
            global.addAttribute(NO_REFERENCES);
        }
    }

    bool found = false;

    for (Function &function : module) {
        if (function.hasFnAttribute(COLLECTS)) {
            function.removeFnAttr(Attribute::AlwaysInline);
            function.addFnAttr(Attribute::NoInline);
            found = true;
        }
    }

    // Before optimisation, so that it is inlined into the allocator.
    if (Function *cells = module.getFunction(THREAD_CELLS); cells && cells->isDeclaration()) {
        LLVMContext &context = module.getContext();
        Type *word = Type::getInt64Ty(context);
        auto *variable = new GlobalVariable(module, word, false, GlobalValue::ExternalLinkage, nullptr, THREAD_CELLS_VARIABLE,
                                            nullptr, GlobalValue::LocalExecTLSModel);

        IRBuilder<> builder(BasicBlock::Create(context, "entry", cells));
        builder.CreateRet(builder.CreateLoad(word, builder.CreateThreadLocalAddress(variable)));
        cells->setLinkage(GlobalValue::InternalLinkage);
        cells->addFnAttr(Attribute::AlwaysInline);
    }

    return found || fail("the module has no collector: --collector=ghul needs a function marked ghul-collects");
}

bool add_roots(Module &module, const DenseSet<const Function *> &no_allocate, bool verbose) {
    return Roots(module, no_allocate).run(verbose);
}

} // namespace ghul_llvm
