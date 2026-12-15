//===- CBCModeList.cpp - CBC function mode list ---------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/CBCModeList.h"
#include "llvm/Support/VirtualFileSystem.h"

using namespace llvm;

std::unique_ptr<CBCModeList>
CBCModeList::create(const std::vector<std::string> &Paths, vfs::FileSystem &FS,
                    std::string &Error) {
  auto L = std::make_unique<CBCModeList>();
  L->SCL = SpecialCaseList::create(Paths, FS, Error);
  if (!L->SCL)
    return nullptr;
  L->Paths = Paths;
  return L;
}

CBCModeList::Match CBCModeList::query(StringRef SourceFile, StringRef MainFile,
                                      StringRef IRName,
                                      StringRef DemangledName) const {
  struct Ident {
    StringRef Prefix, Name;
  } Idents[] = {{"src", SourceFile},
                {"mainfile", MainFile},
                {"fun", IRName},
                {"name", DemangledName}};
  struct Sec {
    StringRef Name;
    Mode M;
  } Secs[] = {{"native", Mode::Native},
              {"native-hint", Mode::NativeHint},
              {"bytecode", Mode::Bytecode},
              {"auto", Mode::Auto}};
  Match Best;
  std::pair<unsigned, unsigned> BestPos = SpecialCaseList::NotFound;
  for (const Sec &S : Secs)
    for (const Ident &I : Idents) {
      if (I.Name.empty())
        continue;
      std::pair<unsigned, unsigned> P =
          SCL->inSectionBlame(S.Name, I.Prefix, I.Name);
      if (P == SpecialCaseList::NotFound)
        continue;
      if (Best.M == Mode::None || P > BestPos) {
        BestPos = P;
        Best.M = S.M;
        Best.FileIdx = P.first;
        Best.Line = P.second;
      }
    }
  return Best;
}

std::string CBCModeList::describe(const Match &M) const {
  if (M.M == Mode::None)
    return "";
  // SpecialCaseList numbers the files from 0, in command-line order.
  StringRef File = M.FileIdx < Paths.size() ? StringRef(Paths[M.FileIdx])
                                            : StringRef("<mode list>");
  return (File + ":" + Twine(M.Line)).str();
}

const char *CBCModeList::modeName(Mode M) {
  switch (M) {
  case Mode::Native:
    return "native";
  case Mode::Bytecode:
    return "bytecode";
  case Mode::Auto:
    return "auto";
  case Mode::NativeHint:
    return "native-hint";
  case Mode::None:
    return "none";
  }
  return "none";
}
