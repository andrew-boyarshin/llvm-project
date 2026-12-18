//===- CBCModeList.h - CBC function mode list -------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A mode list (agents/31 §2.3) assigns the CBC mode of functions from outside
// the source: sections [native], [native-hint], [bytecode], [auto]; entries use the prefixes
// src:, mainfile:, fun: (IR name) and name: (demangled name). Shared by clang
// (-fcbc-mode-list=) and lld (--cbc-mode-list=). Later entries win.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_SUPPORT_CBCMODELIST_H
#define LLVM_SUPPORT_CBCMODELIST_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/SpecialCaseList.h"
#include <memory>
#include <string>
#include <vector>

namespace llvm {
namespace vfs {
class FileSystem;
}

class CBCModeList {
public:
  /// NativeHint: the link makes the function native when it can and leaves it
  /// bytecode, without an error, when it cannot (exception handling, a
  /// signature that cannot cross the boundary, ...). The compiler ignores it.
  enum class Mode { None, Bytecode, Native, Auto, NativeHint };

  struct Match {
    Mode M = Mode::None;
    /// Index into paths() (0-based) and 1-based line of the winning entry.
    unsigned FileIdx = 0;
    unsigned Line = 0;
  };

  /// Returns null and sets \p Error when a file cannot be read or parsed.
  LLVM_ABI static std::unique_ptr<CBCModeList>
  create(const std::vector<std::string> &Paths, vfs::FileSystem &FS,
         std::string &Error);

  /// Query with every identity a function has; empty strings are skipped.
  LLVM_ABI Match query(StringRef SourceFile, StringRef MainFile,
                       StringRef IRName, StringRef DemangledName) const;

  const std::vector<std::string> &paths() const { return Paths; }

  /// "path:line" of a match, for diagnostics.
  LLVM_ABI std::string describe(const Match &M) const;

  LLVM_ABI static const char *modeName(Mode M);

private:
  std::unique_ptr<SpecialCaseList> SCL;
  std::vector<std::string> Paths;
};

} // namespace llvm

#endif
