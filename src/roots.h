#pragma once

#include "llvm/ADT/DenseSet.h"
#include "llvm/IR/Module.h"

namespace ghul_llvm {

// Prepares an optimised module for the collector written in ghūl. One that
// calls `$ghul_stack_low` scans the stack. Any other finds the references a
// function holds from a list of frames the function keeps:
// each function that holds one across a call that can collect records it in a
// frame of its own. Also defines the functions through which the collector
// reads the list and the globals that can hold a reference. The functions in
// `no_allocate`, the collector's own among them, keep no frame.
//
// Reports what is wrong and returns false where the module cannot be
// collected safely.
bool add_roots(llvm::Module &module, const llvm::DenseSet<const llvm::Function *> &no_allocate, bool verbose);

// Called before the module is optimised: keeps the functions marked
// `ghul-collects`, which add_roots looks for, from being inlined.
bool keep_collector_calls(llvm::Module &module);

} // namespace ghul_llvm
