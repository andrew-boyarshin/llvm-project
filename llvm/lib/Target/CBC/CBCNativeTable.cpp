//===- CBCNativeTable.cpp - the product's native symbol table --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// agents/34: the link marks every declaration that it resolved against a native part of the product with
// "cbc-native-slot". After the optimizer has decided which of them are still used, this pass numbers them (sorted by
// name, so the numbering depends only on the set of names) and records the list as !cbc.natives. A function or
// variable with "cbc-native-idx"="i" is reached with `ld.native #i` instead of by name.
//
//===----------------------------------------------------------------------===//

#include "CBC.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include <string>

using namespace llvm;

#define DEBUG_TYPE "cbc-native-table"
#define PASS_NAME "CBC native symbol table"

namespace {

class CBCNativeTableLegacy : public ModulePass {
public:
  static char ID;
  CBCNativeTableLegacy() : ModulePass(ID) {}
  bool runOnModule(Module &M) override;
};

} // namespace

char CBCNativeTableLegacy::ID = 0;
INITIALIZE_PASS(CBCNativeTableLegacy, DEBUG_TYPE, PASS_NAME, false, false)

bool CBCNativeTableLegacy::runOnModule(Module &M) {
  SmallVector<GlobalValue *, 16> Used;
  for (Function &F : M)
    if (F.isDeclaration() && F.hasFnAttribute("cbc-native-slot") &&
        !F.use_empty() && !F.getName().starts_with("llvm."))
      Used.push_back(&F);
  for (GlobalVariable &GV : M.globals())
    if (GV.isDeclaration() && GV.hasAttribute("cbc-native-slot") &&
        !GV.use_empty() && !GV.getName().starts_with("llvm."))
      Used.push_back(&GV);
  if (Used.empty())
    return false;

  llvm::sort(Used, [](const GlobalValue *A, const GlobalValue *B) {
    return A->getName() < B->getName();
  });
  LLVMContext &Ctx = M.getContext();
  NamedMDNode *MD = M.getOrInsertNamedMetadata("cbc.natives");
  for (unsigned I = 0, E = Used.size(); I != E; ++I) {
    GlobalValue *GV = Used[I];
    std::string Idx = std::to_string(I);
    if (auto *F = dyn_cast<Function>(GV))
      F->addFnAttr("cbc-native-idx", Idx);
    else
      cast<GlobalVariable>(GV)->addAttribute("cbc-native-idx", Idx);
    MD->addOperand(MDNode::get(Ctx, MDString::get(Ctx, GV->getName())));
  }
  return true;
}

ModulePass *llvm::createCBCNativeTablePass() {
  return new CBCNativeTableLegacy();
}
