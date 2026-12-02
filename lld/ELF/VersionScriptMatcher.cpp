//===- VersionScriptMatcher.cpp -------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "VersionScriptMatcher.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/Demangle/Demangle.h"
#include <optional>

using namespace llvm;
using namespace llvm::ELF;

namespace lld::elf {

std::string demangleForVersion(StringRef name) {
  auto [base, ver] = name.split('@');
  std::string s = demangle(base);
  if (!ver.empty() && !ver.starts_with('@'))
    s += ("@" + ver).str();
  return s;
}

SmallVector<WildcardPattern, 0>
buildVersionWildcards(Ctx &ctx, ArrayRef<VersionDefinition> defs) {
  // Collect wildcards in precedence order, where "*" patterns have the lowest
  // precedence in GNU ld. Because the last match takes precedence over
  // previous matches, we iterate over the definitions in the reverse order.
  SmallVector<WildcardPattern, 0> pats, asterisks;
  bool globalAsteriskFound = false;
  bool localAsteriskFound = false;
  bool asteriskReported = false;
  for (const VersionDefinition &v : llvm::reverse(defs)) {
    for (bool isLocal : {false, true}) {
      uint16_t id = isLocal ? VER_NDX_LOCAL : v.id;
      for (const SymbolVersion &pat :
           isLocal ? v.localPatterns : v.nonLocalPatterns) {
        if (!pat.hasWildcard)
          continue;
        if (pat.name != "*") {
          pats.emplace_back(pat, id);
          continue;
        }
        if (!asteriskReported) {
          if ((isLocal && globalAsteriskFound) ||
              (!isLocal && localAsteriskFound)) {
            Warn(ctx)
                << "wildcard pattern '*' is used for both 'local' and 'global' "
                   "scopes in version script";
            asteriskReported = true;
          } else if (!isLocal && globalAsteriskFound) {
            Warn(ctx) << "wildcard pattern '*' is used for multiple version "
                         "definitions in version script";
            asteriskReported = true;
          } else {
            localAsteriskFound = isLocal;
            globalAsteriskFound = !isLocal;
          }
        }
        asterisks.emplace_back(pat, id);
      }
    }
  }
  pats.append(asterisks);
  return pats;
}

const WildcardPattern *findFirstMatch(ArrayRef<WildcardPattern> pats,
                                      StringRef name) {
  std::optional<std::string> demangled;
  for (const auto &pat : pats) {
    if (pat.isExternCpp && !demangled)
      demangled = demangleForVersion(name);
    if (pat.matcher.match(pat.isExternCpp ? StringRef(*demangled) : name))
      return &pat;
  }
  return nullptr;
}

VersionScriptMatcher::VersionScriptMatcher(Ctx &ctx,
                                           ArrayRef<VersionDefinition> defs)
    : wildcards(buildVersionWildcards(ctx, defs)) {
  // Exact patterns, in the order scanVersionScript assigns them: the first
  // assignment of a name stays.
  for (const VersionDefinition &v : defs) {
    for (const SymbolVersion &pat : v.nonLocalPatterns)
      if (!pat.hasWildcard)
        (pat.isExternCpp ? exactCpp : exact).try_emplace(pat.name, v.id);
    for (const SymbolVersion &pat : v.localPatterns)
      if (!pat.hasWildcard)
        (pat.isExternCpp ? exactCpp : exact).try_emplace(pat.name, VER_NDX_LOCAL);
  }
}

uint16_t VersionScriptMatcher::classify(StringRef name) const {
  auto it = exact.find(name);
  if (it != exact.end())
    return it->second;
  // Only demangle when an extern "C++" pattern can apply.
  if (!exactCpp.empty()) {
    auto ic = exactCpp.find(demangleForVersion(name));
    if (ic != exactCpp.end())
      return ic->second;
  }
  if (const WildcardPattern *p = findFirstMatch(wildcards, name))
    return p->versionId;
  return VER_NDX_GLOBAL;
}

} // namespace lld::elf
