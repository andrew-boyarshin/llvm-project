//===- CBCLink.h ------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Shared CBC emit pipeline. Called by ELF ld.lld --cbc (and later Mach-O).
// Does not include lld/ELF headers. Archive extraction uses the cbc-ld
// 64-round loop, not ELF lazy BitcodeFile symbols.
//
//===----------------------------------------------------------------------===//

#ifndef LLD_CBC_CBCLINK_H
#define LLD_CBC_CBCLINK_H

#include <functional>
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/TargetParser/Triple.h"
#include <string>

namespace lld {
namespace cbc {

/// A host ELF object or archive on the link line (agents/30). Kept in command
/// line order and forwarded to the deferred native link.
struct CBCNativeInput {
  enum Kind { Object, Archive, WholeArchive } kind = Object;
  std::string path;
  llvm::MemoryBufferRef mb;
};

struct CBCLinkRequest {
  // crt first (via ELF addFile), then positional / --whole-archive bitcode.
  llvm::ArrayRef<llvm::MemoryBufferRef> wholeModules;
  // Bitcode .a paths for the 64-round lazy extraction loop.
  llvm::ArrayRef<llvm::StringRef> lazyArchives;
  // Opaque dlopen tokens (SONAMEs, then unresolved -l stems).
  llvm::ArrayRef<llvm::StringRef> aotDeps;
  /// For every entry of aotDeps the path of the shared library it came from, or empty (an unresolved -l stem). The
  /// deferred link names the file, not the soname: a library's soname need not be the name of its file (agents/24 §5.5.1).
  llvm::ArrayRef<llvm::StringRef> aotDepPaths;
  llvm::StringRef outputPath;
  llvm::ArrayRef<CBCNativeInput> nativeInputs;
  /// --cbc-mode-list files (agents/31 §2.3).
  llvm::ArrayRef<llvm::StringRef> modeLists;
  /// --version-script: true when the script makes the symbol local (what lld's version-script matching says for
  /// that name). Empty when there is no script. Such a definition with default visibility becomes hidden, so the
  /// wrap neither exports it nor lets a system library bind to it.
  std::function<bool(llvm::StringRef)> isLocalByVersionScript;
  /// The version script for the deferred native link (agents/24 §6 step 4): the user's script as the linker
  /// understood it, plus the symbols the wrap itself must export. Empty when there is no script.
  std::string deferredVersionScript;
  /// Linker options forwarded to the deferred native link, as tokens in the order given (agents/24 §5.3).
  llvm::ArrayRef<std::string> deferredArgs;
  /// --cbc-print-deferred-link.
  bool printDeferredLink = false;
  /// --exclude-libs (agents/24 §5.5.2): the names of the archives whose definitions must not be exported ("ALL" for all),
  /// and for every entry of wholeModules the archive it came from (empty if none).
  llvm::ArrayRef<llvm::StringRef> excludeLibs;
  llvm::ArrayRef<llvm::StringRef> wholeModuleArchives;
  /// --dynamic-list / --export-dynamic-symbol(-list): true for the names they list. Such a definition is a GC root.
  std::function<bool(llvm::StringRef)> isDynamicListed;
  /// --wrap=<sym> (agents/24 §5.6): references to an undefined `sym` go to `__wrap_sym`, to `__real_sym` go to `sym`.
  llvm::ArrayRef<llvm::StringRef> wrapNames;
  /// --defsym=<sym>=<expr>: refused if it names a CBC definition.
  llvm::ArrayRef<llvm::StringRef> defsyms;
  /// --no-undefined / -z defs (agents/24 §5.5.7): when set, every symbol CBC code uses and nothing defines must be known to
  /// the host libraries or the shared libraries of the link; the others are errors (warnings if undefinedIsWarning).
  std::function<bool(llvm::StringRef)> isKnownExternal;
  bool undefinedIsWarning = false;
  /// -Bsymbolic*: a CBC definition is always bound symbolically; a listed one cannot be interposed (warning).
  bool bsymbolic = false;
  /// The product is a shared object (`-soname`, `--export-dynamic` have different meanings).
  bool exportDynamic = false;
  /// --gc-sections (agents/24 §7): remove the definitions that no root reaches. \p gcRoots are the `-u` symbols.
  bool gcSections = false;
  llvm::ArrayRef<llvm::StringRef> gcRoots;
  /// --print-gc-sections=<file>: write the names of the removed definitions there.
  llvm::StringRef printGcSections;
  bool printPartition = false;
  /// --cbc-short-names (agents/03): local methods are named by short tokens in the image.
  bool shortNames = false;
  /// --cbc-internalize (default): a hidden definition that nothing outside the whole-program optimization names gets
  /// internal linkage, as in a LTO link (agents/39). Never internalized: `-u` and --dynamic-list names, the names that
  /// native inputs reference or define (also under --wrap), llvm.used members and aliasees, `main`, `__cbc*`, native-mode
  /// functions, and \p internalizePreserve (the entry, --init and --fini symbols).
  bool internalize = true;
  llvm::ArrayRef<llvm::StringRef> internalizePreserve;
  /// --icf=all|safe (agents/24 level 1): identical code objects of the image are stored once.
  bool icf = false;
  /// -z force-bti: the product is BTI-guarded whatever its inputs say, so the trampolines keep `bti c`.
  bool forceBti = false;
  /// --cbc-save-native: prefix for <prefix>.ll / <prefix>.o of the native part (debugging).
  llvm::StringRef saveNative;
  bool warnNativeHot = true;
  bool nativeRemarks = false;
  /// Host compiler-rt builtins for natively compiled code (optional).
  llvm::StringRef hostBuiltins;
  /// --cbc-fallback=error: unsupported constructs are errors, nothing falls
  /// back to native code.
  bool fallbackError = false;
  /// Clone internal callees of native functions into the native part.
  bool nativeCloneInternal = true;
  // From the first bitcode module; do not hardcode a CBC arch triple.
  llvm::Triple triple;
  // Always true for clang/lld products: set module flag cbc-wrap and emit
  // __cbc_lib_start shapes. Standalone .cbc emit is removed.
  bool wrap = true;
};

/// One CBC method that gets a host N2C stub (not every method in the image).
/// Candidates: `__cbc_lib_start`, default-visibility externals, address-taken.
/// Index 0 is always `__cbc_lib_start` when wrap is set.
struct CBCExport {
  std::string name;
  /// What the image holds as the method's name (agents/03): the engine hashes this; `name` is the ELF stub symbol.
  std::string imageName;
  uint32_t offset = 0; // pool Offset<MethodDefinition>
  bool defaultVis = false;
  bool addressTaken = false;
};

/// What the image consists of (CBCImageMap), for `-Map`.
struct CBCMapInfo {
  std::vector<std::pair<std::string, uint32_t>> methods; // name, code bytes
  /// Parallel to methods with --cbc-short-names: the token of a method, empty for a kept name.
  std::vector<std::string> imageNames;
  /// --icf: methods whose code object was shared with an identical one, and the bytes that saved.
  uint32_t foldedMethods = 0;
  uint64_t foldedBytes = 0;
  uint64_t fileBytes = 0;
  uint64_t dataImageBytes = 0;
  uint32_t natives = 0;
};

struct CBCLinkResult {
  llvm::SmallVector<char, 0> bytes;
  llvm::Triple triple;
  llvm::SmallVector<std::string, 0> aotDeps;
  llvm::SmallVector<std::string, 0> aotDepPaths;
  /// N2C stub candidates only; index 0 == __cbc_lib_start.
  llvm::SmallVector<CBCExport, 0> exports;
  CBCMapInfo map;
  bool hasMain = false;
  bool wrap = false;
  /// An extracted native input has no BTI marking (see analyzeNativeInputs).
  bool unmarkedBTI = false;
  /// The trampolines must start with `bti c` (agents/25 T1): the product may be BTI-guarded. False when an input
  /// lacks BTI and -z force-bti is not given: the link then does not mark the product, and 8-byte stubs suffice.
  bool stubsNeedBti = true;
  /// Ordered argv items (paths, --whole-archive/--no-whole-archive) for the
  /// deferred native link.
  llvm::SmallVector<std::string, 0> nativeForward;
  /// Native symbols of the product's native inputs that CBC code references; the link marks them for the native
  /// table (agents/30). Internal: the wrap uses `natives`.
  llvm::SmallVector<std::string, 0> nativeSymbols;
  /// Version script text for the deferred native link (request.deferredVersionScript); the wrap writes it to a
  /// temporary file.
  std::string versionScript;
  /// Linker options for the deferred link (request.deferredArgs) and its debugging switches.
  llvm::SmallVector<std::string, 0> deferredArgs;
  /// `-u` symbols for the deferred link: the ones no CBC code defines (those are roots of the image, not of the native part).
  llvm::SmallVector<std::string, 0> forwardUndefined;
  bool printDeferredLink = false;
  bool exportDynamic = false;
  /// The product's native symbol table (agents/30): the symbols the image reaches with `ld.native #i`, in index
  /// order (sorted by name). The wrap emits `__cbc_natives` with exactly these, in this order.
  llvm::SmallVector<std::string, 0> natives;
  /// Temporary host objects generated by the link (the native part of the
  /// module, agents/31); removed after the deferred link.
  llvm::SmallVector<std::string, 0> generatedObjects;
  std::string hostBuiltins;
};

/// IR-link, O2, policy checks, CBC codegen into memory.
bool linkToMemory(const CBCLinkRequest &request, CBCLinkResult &out);

/// Build host wrap module (blob + N2C stubs + .init_array ctor), codegen,
/// deferred native -shared link. \p hostSearchPaths are -L dirs from the CBC
/// link.
bool emitSharedWrap(llvm::StringRef outputPath, const CBCLinkResult &result,
                    llvm::ArrayRef<llvm::StringRef> hostSearchPaths = {},
                    bool embed = true);

/// Build host wrap module without .init_array (main calls __cbc_embed_load),
/// codegen, deferred host-clang PIE link with -lcbc-main.
bool emitExecutableWrap(llvm::StringRef outputPath,
                        const CBCLinkResult &result,
                        llvm::ArrayRef<llvm::StringRef> hostSearchPaths = {});

} // namespace cbc
} // namespace lld

#endif
