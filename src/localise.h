#pragma once

#include "llvm/ADT/ArrayRef.h"

#include <string>

namespace ghul_llvm {

// Makes every symbol the ELF object at `path` defines local to it, but for
// those named in `keep`, and rewrites the object in place. Fails where the
// object leaves one of the runtime's or the program's own names undefined.
//
// Reports any failure on standard error and returns false.
bool localise_symbols(const std::string &path, llvm::ArrayRef<std::string> keep);

} // namespace ghul_llvm
