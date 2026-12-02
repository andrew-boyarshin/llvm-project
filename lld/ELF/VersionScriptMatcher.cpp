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
#include "llvm/Support/raw_ostream.h"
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

// One section of a node ("global:" or "local:"): the patterns in their original order; consecutive `extern "C++"`
// patterns share a block. Exact names are quoted; a wildcard of an `extern "C++"` block stays unquoted (a quoted one
// would be taken literally there).
static void emitPatterns(raw_ostream &OS, ArrayRef<SymbolVersion> pats) {
  bool inCpp = false;
  auto close = [&] {
    if (inCpp)
      OS << "    };\n";
    inCpp = false;
  };
  for (const SymbolVersion &sv : pats) {
    if (sv.isExternCpp != inCpp) {
      close();
      if (sv.isExternCpp) {
        OS << "    extern \"C++\" {\n";
        inCpp = true;
      }
    }
    OS << "    ";
    if (sv.isExternCpp && sv.hasWildcard)
      OS << sv.name;
    else
      OS << '"' << sv.name << '"';
    OS << ";\n";
  }
  close();
}

std::string emitVersionScript(ArrayRef<VersionDefinition> defs,
                              ArrayRef<StringRef> extraGlobals) {
  bool any = false;
  for (const VersionDefinition &d : defs)
    any |= !d.nonLocalPatterns.empty() || !d.localPatterns.empty();
  if (!any)
    return {};
  std::string text;
  raw_string_ostream OS(text);
  auto extras = [&] {
    for (StringRef g : extraGlobals)
      OS << "    \"" << g << "\";\n";
  };
  if (defs.size() <= 2) {
    // Anonymous node: defs[VER_NDX_GLOBAL] holds its global patterns, defs[VER_NDX_LOCAL] its local ones.
    OS << "{\n  global:\n";
    extras();
    emitPatterns(OS, defs[VER_NDX_GLOBAL].nonLocalPatterns);
    OS << "  local:\n";
    emitPatterns(OS, defs[VER_NDX_LOCAL].localPatterns);
    OS << "};\n";
  } else {
    bool first = true;
    for (size_t i = 2; i != defs.size(); ++i) {
      const VersionDefinition &d = defs[i];
      OS << d.name << " {\n  global:\n";
      if (first)
        extras();
      first = false;
      emitPatterns(OS, d.nonLocalPatterns);
      OS << "  local:\n";
      emitPatterns(OS, d.localPatterns);
      OS << "};\n";
    }
  }
  return text;
}

} // namespace lld::elf
