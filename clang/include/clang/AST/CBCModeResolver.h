//===- CBCModeResolver.h - CBC mode of a function ---------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Decides whether a function is native, bytecode or auto under -fcbc
// (agents/31 §2.2): mode list > [[clang::cbc]] attribute > -fcbc-default-mode.
// Shared by CodeGen (the "cbc-mode" IR attribute) and Sema (warnings are not
// issued in native functions).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_AST_CBCMODERESOLVER_H
#define LLVM_CLANG_AST_CBCMODERESOLVER_H

#include "llvm/Support/CBCModeList.h"
#include <memory>
#include <string>

namespace clang {
class ASTContext;
class FunctionDecl;

class CBCModeResolver {
public:
  struct Result {
    llvm::CBCModeList::Mode Mode = llvm::CBCModeList::Mode::None;
    /// "attribute", "mode list file:line [(overrides the attribute)]" or
    /// "-fcbc-default-mode".
    std::string Origin;
    /// The definition the list was matched against (null without a body).
    const FunctionDecl *Def = nullptr;
  };

  explicit CBCModeResolver(ASTContext &Ctx) : Ctx(Ctx) {}

  /// \p IRName is the mangled name (the `fun:` identity). \p AssumeDefinition
  /// treats \p FD as the definition even if its body is not attached yet (Sema
  /// asks while the body is being parsed).
  Result resolve(const FunctionDecl *FD, llvm::StringRef IRName,
                 bool AssumeDefinition = false);

  /// Non-empty when a mode list could not be read (reported once by CodeGen).
  const std::string &loadError() const { return LoadError; }

private:
  ASTContext &Ctx;
  std::unique_ptr<llvm::CBCModeList> List;
  bool Loaded = false;
  std::string LoadError;
};

} // namespace clang

#endif
