//===- CBCModeResolver.cpp - CBC mode of a function -----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/AST/CBCModeResolver.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Basic/SourceManager.h"

using namespace clang;

CBCModeResolver::Result CBCModeResolver::resolve(const FunctionDecl *FD,
                                                 llvm::StringRef IRName,
                                                 bool AssumeDefinition) {
  using Mode = llvm::CBCModeList::Mode;
  Result R;
  const FunctionDecl *Def = nullptr;
  bool HasBody = FD->hasBody(Def);
  if (!HasBody && AssumeDefinition) {
    HasBody = true;
    Def = FD;
  }
  if (const auto *A = FD->getMostRecentDecl()->getAttr<CBCModeAttr>()) {
    R.Mode = A->getMode() == CBCModeAttr::Native     ? Mode::Native
             : A->getMode() == CBCModeAttr::Bytecode ? Mode::Bytecode
                                                     : Mode::Auto;
    R.Origin = "attribute";
  }
  const LangOptions &LO = Ctx.getLangOpts();
  if (HasBody && !LO.CBCModeListFiles.empty()) {
    if (!Loaded) {
      Loaded = true;
      List = llvm::CBCModeList::create(
          LO.CBCModeListFiles,
          Ctx.getSourceManager().getFileManager().getVirtualFileSystem(),
          LoadError);
    }
    if (List) {
      const SourceManager &SM = Ctx.getSourceManager();
      SourceLocation Loc = SM.getFileLoc(Def->getLocation());
      llvm::StringRef Src = SM.getFilename(Loc);
      llvm::StringRef Main;
      if (OptionalFileEntryRef E = SM.getFileEntryRefForID(SM.getMainFileID()))
        Main = E->getName();
      llvm::CBCModeList::Match Hit =
          List->query(Src, Main, IRName, FD->getQualifiedNameAsString());
      if (Hit.M != Mode::None) {
        if (R.Mode != Mode::None && R.Mode != Hit.M)
          R.Origin = "mode list " + List->describe(Hit) +
                     " (overrides the attribute)";
        else
          R.Origin = "mode list " + List->describe(Hit);
        R.Mode = Hit.M;
      }
    }
  }
  if (R.Mode == Mode::None && HasBody) {
    llvm::StringRef D = LO.CBCDefaultMode;
    if (D == "native")
      R.Mode = Mode::Native;
    else if (D == "bytecode")
      R.Mode = Mode::Bytecode;
    if (R.Mode != Mode::None)
      R.Origin = "-fcbc-default-mode";
  }
  R.Def = Def;
  return R;
}
