//===- VersionScriptMatcher.h -----------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// What a version script says about a symbol name, independent of the ELF
// symbol table. SymbolTable::scanVersionScript uses the wildcard half; the CBC
// link, which works on IR names before there is any ELF symbol, uses the whole
// matcher, so both give the same answer (agents/36 D1).
//
//===----------------------------------------------------------------------===//

#ifndef LLD_ELF_VERSION_SCRIPT_MATCHER_H
#define LLD_ELF_VERSION_SCRIPT_MATCHER_H

#include "Config.h"
#include "lld/Common/Strings.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include <cstdint>
#include <string>

namespace lld::elf {
struct Ctx;

struct WildcardPattern {
  SingleStringMatcher matcher;
  bool isExternCpp;
  uint16_t versionId;
  WildcardPattern(const SymbolVersion &ver, uint16_t versionId)
      : matcher(ver.name), isExternCpp(ver.isExternCpp), versionId(versionId) {}
};

// The name as `extern "C++"` patterns see it: demangled, keeping a @version.
std::string demangleForVersion(llvm::StringRef name);

// The wildcard patterns of the script in precedence order: the last definition
// first, `*` patterns after all others (GNU ld semantics). Warns about `*`
// used for both scopes or for several versions.
llvm::SmallVector<WildcardPattern, 0>
buildVersionWildcards(Ctx &ctx, llvm::ArrayRef<VersionDefinition> defs);

// First pattern of \p pats that matches \p name, or null.
const WildcardPattern *findFirstMatch(llvm::ArrayRef<WildcardPattern> pats,
                                      llvm::StringRef name);

// The text of a version script that makes a linker see the same node structure as \p defs (the parsed user script),
// with \p extraGlobals exported in addition. Empty when \p defs holds no pattern. Used to hand the script to the
// deferred native link of a CBC product (agents/36 D1 step 4).
std::string emitVersionScript(llvm::ArrayRef<VersionDefinition> defs,
                              llvm::ArrayRef<llvm::StringRef> extraGlobals);

class VersionScriptMatcher {
public:
  VersionScriptMatcher(Ctx &ctx, llvm::ArrayRef<VersionDefinition> defs);

  // The version id lld gives a defined symbol of this name: VER_NDX_LOCAL,
  // VER_NDX_GLOBAL (nothing matches) or the id of a named version. An exact
  // pattern wins over any wildcard.
  uint16_t classify(llvm::StringRef name) const;

private:
  llvm::StringMap<uint16_t> exact;    // plain names
  llvm::StringMap<uint16_t> exactCpp; // demangled names (extern "C++")
  llvm::SmallVector<WildcardPattern, 0> wildcards;
};

} // namespace lld::elf

#endif
