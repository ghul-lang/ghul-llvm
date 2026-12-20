#pragma once

#include "options.h"

#include "llvm/ADT/SmallVector.h"

#include <string>
#include <vector>

namespace ghul_llvm {

// Reads, verifies and optimises the input IR, then produces what the options
// ask for: written to the output file for IR, bitcode, assembly or an object,
// or returned in `object` when something is to be linked from it. For a whole
// object, `exports` is set to the names that are to be seen outside it.
//
// Reports any failure on standard error and returns false.
bool compile(const Options &options, llvm::SmallVectorImpl<char> &object, std::vector<std::string> &exports);

} // namespace ghul_llvm
