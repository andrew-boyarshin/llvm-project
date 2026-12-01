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
  llvm::StringRef outputPath;
  llvm::ArrayRef<CBCNativeInput> nativeInputs;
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
  uint32_t offset = 0; // pool Offset<MethodDefinition>
  bool defaultVis = false;
  bool addressTaken = false;
};

struct CBCLinkResult {
  llvm::SmallVector<char, 0> bytes;
  llvm::Triple triple;
  llvm::SmallVector<std::string, 0> aotDeps;
  /// N2C stub candidates only; index 0 == __cbc_lib_start.
  llvm::SmallVector<CBCExport, 0> exports;
  bool hasMain = false;
  bool wrap = false;
  /// Ordered argv items (paths, --whole-archive/--no-whole-archive) for the
  /// deferred native link.
  llvm::SmallVector<std::string, 0> nativeForward;
  /// Native symbols CBC code references by name (forced into the final link
  /// with -u and exported from the DSO).
  llvm::SmallVector<std::string, 0> nativeSymbols;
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
