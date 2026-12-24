#pragma once

#include "llvm/ADT/DenseSet.h"
#include "llvm/IR/Module.h"

namespace ghul_llvm {

// Called before the module is optimised: keeps the functions marked
// `ghul-no-allocate`, and the checks in what they call, in a form
// stop_at_failed_checks can still recognise once it has been.
void keep_no_allocate(llvm::Module &module);

// Makes sure that no function marked `ghul-no-allocate` can allocate or throw,
// in an optimised module. A failed check there stops the program. What such a
// function calls behaves the same when it is called from there, and as before
// when it is called from anywhere else.
//
// Adds every function that runs in this way to `functions`. Reports each call
// that could allocate, and returns false if there is one.
bool stop_at_failed_checks(llvm::Module &module, llvm::DenseSet<const llvm::Function *> &functions);

} // namespace ghul_llvm
