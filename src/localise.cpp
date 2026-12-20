#include "localise.h"

#include "llvm/ObjCopy/ConfigManager.h"
#include "llvm/ObjCopy/ObjCopy.h"
#include "llvm/Object/Binary.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

namespace ghul_llvm {

namespace {

bool fail(const llvm::Twine &message) {
    llvm::errs() << "ghul-llvm: " << message << "\n";
    return false;
}

} // namespace

bool localise_symbols(const std::string &path, llvm::ArrayRef<std::string> keep) {
    // Read whole rather than mapped, since the file is written over.
    auto contents = llvm::MemoryBuffer::getFile(path, false, false, /*IsVolatile=*/true);

    if (!contents) {
        return fail("cannot read " + path + ": " + contents.getError().message());
    }

    auto binary = llvm::object::createBinary((*contents)->getMemBufferRef());

    if (!binary) {
        return fail("cannot read " + path + ": " + llvm::toString(binary.takeError()));
    }

    // A name with a `$` in it is the runtime's or the program's for the other
    // to define, so nothing the object is linked with will.
    bool complete = true;

    for (const auto &symbol : llvm::cast<llvm::object::ObjectFile>(**binary).symbols()) {
        auto flags = symbol.getFlags();
        auto name = symbol.getName();

        if (!flags || !name) {
            return fail("cannot read the symbols of " + path);
        }

        if ((*flags & llvm::object::SymbolRef::SF_Undefined) && !(*flags & llvm::object::SymbolRef::SF_Weak) &&
            name->contains('$')) {
            complete = fail("undefined symbol: " + *name);
        }
    }

    if (!complete) {
        return false;
    }

    llvm::objcopy::ConfigManager config;

    config.Common.InputFilename = path;
    config.Common.OutputFilename = path;

    for (const auto &name : keep) {
        auto error = config.Common.SymbolsToKeepGlobal.addMatcher(llvm::objcopy::NameOrPattern::create(
            name, llvm::objcopy::MatchStyle::Literal, [](llvm::Error error) { return error; }));

        if (error) {
            return fail("cannot keep the symbol " + name + ": " + llvm::toString(std::move(error)));
        }
    }

    llvm::SmallVector<char, 0> rewritten;
    llvm::raw_svector_ostream stream(rewritten);

    if (auto error = llvm::objcopy::executeObjcopyOnBinary(config, **binary, stream)) {
        return fail("cannot rewrite " + path + ": " + llvm::toString(std::move(error)));
    }

    std::error_code error;
    llvm::raw_fd_ostream out(path, error, llvm::sys::fs::OF_None);

    if (error) {
        return fail("cannot write " + path + ": " + error.message());
    }

    out << llvm::StringRef(rewritten.data(), rewritten.size());
    out.close();

    if (out.has_error()) {
        return fail("cannot write " + path + ": " + out.error().message());
    }

    return true;
}

} // namespace ghul_llvm
