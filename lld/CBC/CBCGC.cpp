//===- CBCGC.cpp - dead-code elimination of the CBC composite -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A mark-and-sweep over the linked module (agents/36 D3). LLVM's GlobalDCE cannot be used as is: it treats every
// externally visible definition as live (a hidden definition of the CBC image is not exported), and it does not know
// that a constructor whose `llvm.global_ctors` entry names a variable lives and dies with that variable.
//
//===----------------------------------------------------------------------===//

#include "CBCGC.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/RuntimeLibcalls.h"

using namespace llvm;
using namespace lld;

namespace {

/// A constructor or destructor entry of llvm.global_ctors / llvm.global_dtors.
struct CtorEntry {
  Constant *Whole; // the {i32, ptr, ptr} struct
  Function *Fn;    // null if the entry does not name a function
  GlobalValue *Assoc; // the variable the entry is tied to, or null
};

SmallVector<CtorEntry, 16> readCtorList(GlobalVariable *GV) {
  SmallVector<CtorEntry, 16> Out;
  if (!GV || !GV->hasInitializer())
    return Out;
  auto *Arr = dyn_cast<ConstantArray>(GV->getInitializer());
  if (!Arr)
    return Out;
  for (Value *Op : Arr->operands()) {
    auto *S = cast<Constant>(Op);
    CtorEntry E{S, nullptr, nullptr};
    if (S->getNumOperands() > 1)
      E.Fn = dyn_cast<Function>(S->getOperand(1)->stripPointerCasts());
    if (S->getNumOperands() > 2) {
      Value *A = S->getOperand(2);
      if (!isa<ConstantPointerNull>(A))
        E.Assoc = dyn_cast<GlobalValue>(A->stripPointerCasts());
      // The ELF lowering (and so a native link) ties a constructor to a variable in two ways. If the variable is in a
      // comdat, the constructor joins the group and `.init_array` is a root: the constructor always runs. Only
      // without a comdat does it get SHF_LINK_ORDER, which makes it live exactly when the variable is. Do the same.
      if (E.Assoc && E.Assoc->hasComdat())
        E.Assoc = nullptr;
    }
    Out.push_back(E);
  }
  return Out;
}

bool isRuntimeName(StringRef N, const TargetLibraryInfo &TLI,
                   const RTLIB::RuntimeLibcallsInfo &RL) {
  for (StringRef P : {"__cbc", "__emutls", "__gcc_", "__gxx_", "__cxa_", "_Unwind_"})
    if (N.starts_with(P))
      return true;
  if (TLI.has(TLI.getLibFunc(N)))
    return true;
  return RL.getSupportedLibcallImpl(N) != RTLIB::Unsupported;
}

} // namespace

void cbc::gcComposite(Module &M, const Triple &T, const StringSet<> &ExtraRoots,
                      const std::function<bool(StringRef)> &IsRoot,
                      std::vector<std::string> &Removed) {
  TargetLibraryInfoImpl TLII(T);
  TargetLibraryInfo TLI(TLII);
  RTLIB::RuntimeLibcallsInfo RL(T);

  GlobalVariable *Ctors = M.getGlobalVariable("llvm.global_ctors");
  GlobalVariable *Dtors = M.getGlobalVariable("llvm.global_dtors");
  SmallVector<CtorEntry, 16> CtorEntries = readCtorList(Ctors);
  SmallVector<CtorEntry, 16> DtorEntries = readCtorList(Dtors);

  SmallPtrSet<const GlobalValue *, 32> Live;
  SmallVector<const GlobalValue *, 64> Work;
  SmallPtrSet<const Constant *, 32> SeenConst;
  DenseMap<const GlobalValue *, SmallVector<Function *, 2>> TiedCtors;

  auto markGV = [&](const GlobalValue *GV) {
    if (Live.insert(GV).second)
      Work.push_back(GV);
  };
  auto visit = [&](const Constant *Root) {
    SmallVector<const Constant *, 16> Stack{Root};
    while (!Stack.empty()) {
      const Constant *C = Stack.pop_back_val();
      if (auto *GV = dyn_cast<GlobalValue>(C)) {
        markGV(GV);
        continue;
      }
      if (!SeenConst.insert(C).second)
        continue;
      if (auto *BA = dyn_cast<BlockAddress>(C)) {
        markGV(BA->getFunction());
        continue;
      }
      for (const Use &U : C->operands())
        if (auto *Op = dyn_cast<Constant>(U.get()))
          Stack.push_back(Op);
    }
  };
  auto addEntries = [&](ArrayRef<CtorEntry> Entries) {
    for (const CtorEntry &E : Entries) {
      if (!E.Fn)
        continue;
      if (E.Assoc)
        TiedCtors[E.Assoc].push_back(E.Fn);
      else
        markGV(E.Fn);
    }
  };
  addEntries(CtorEntries);
  addEntries(DtorEntries);

  SmallVector<GlobalValue *, 16> Used;
  collectUsedGlobalVariables(M, Used, /*CompilerUsed=*/false);
  collectUsedGlobalVariables(M, Used, /*CompilerUsed=*/true);
  for (GlobalValue *GV : Used)
    markGV(GV);

  for (GlobalValue &GV : M.global_values()) {
    if (GV.isDeclaration() || GV.getName().starts_with("llvm."))
      continue;
    StringRef N = GV.getName();
    bool Root = N == "main" || ExtraRoots.contains(N) || isRuntimeName(N, TLI, RL) || (IsRoot && IsRoot(N));
    if (!Root)
      if (auto *F = dyn_cast<Function>(&GV))
        Root = F->hasFnAttribute("cbc-export");
    // What the product exports (an executable wrap passes -rdynamic).
    if (!Root && !GV.hasLocalLinkage() && GV.getVisibility() == GlobalValue::DefaultVisibility)
      Root = true;
    if (Root)
      markGV(&GV);
  }

  while (!Work.empty()) {
    const GlobalValue *GV = Work.pop_back_val();
    if (auto *F = dyn_cast<Function>(GV)) {
      if (F->isDeclaration())
        continue;
      if (F->hasPersonalityFn())
        visit(F->getPersonalityFn());
      if (F->hasPrefixData())
        visit(F->getPrefixData());
      if (F->hasPrologueData())
        visit(F->getPrologueData());
      for (const BasicBlock &BB : *F)
        for (const Instruction &I : BB)
          for (const Use &U : I.operands())
            if (auto *C = dyn_cast<Constant>(U.get()))
              visit(C);
    } else if (auto *V = dyn_cast<GlobalVariable>(GV)) {
      if (V->hasInitializer())
        visit(V->getInitializer());
      auto It = TiedCtors.find(V);
      if (It != TiedCtors.end())
        for (Function *Fn : It->second)
          markGV(Fn);
    } else if (auto *A = dyn_cast<GlobalAlias>(GV)) {
      visit(A->getAliasee());
      // An alias is a name for its aliasee: a tied constructor of the alias counts for the aliasee's users too.
      auto It = TiedCtors.find(A);
      if (It != TiedCtors.end())
        for (Function *Fn : It->second)
          markGV(Fn);
    } else if (auto *I = dyn_cast<GlobalIFunc>(GV)) {
      visit(I->getResolver());
    }
  }

  // Sweep. First the constructor lists: an entry is kept when its function is live and, if it is tied to a
  // variable, that variable is.
  auto rewriteList = [&](GlobalVariable *GV, ArrayRef<CtorEntry> Entries) {
    if (!GV)
      return;
    SmallVector<Constant *, 16> Keep;
    for (const CtorEntry &E : Entries)
      if (E.Fn && Live.contains(E.Fn) && (!E.Assoc || Live.contains(E.Assoc)))
        Keep.push_back(E.Whole);
    if (Keep.size() == Entries.size())
      return;
    auto *Ty = cast<ArrayType>(GV->getValueType());
    if (Keep.empty()) {
      GV->eraseFromParent();
      return;
    }
    auto *NewTy = ArrayType::get(Ty->getElementType(), Keep.size());
    auto *New = new GlobalVariable(M, NewTy, GV->isConstant(), GV->getLinkage(),
                                   ConstantArray::get(NewTy, Keep), "", nullptr,
                                   GV->getThreadLocalMode(), GV->getAddressSpace());
    New->copyAttributesFrom(GV);
    std::string Name = GV->getName().str();
    GV->eraseFromParent();
    New->setName(Name);
  };
  rewriteList(Ctors, CtorEntries);
  rewriteList(Dtors, DtorEntries);

  SmallVector<GlobalValue *, 64> Dead;
  for (GlobalValue &GV : M.global_values())
    if (!GV.isDeclaration() && !GV.getName().starts_with("llvm.") && !Live.contains(&GV))
      Dead.push_back(&GV);
  for (GlobalValue *GV : Dead)
    Removed.push_back(GV->getName().str());

  // Drop what the dead definitions refer to, then the definitions.
  for (GlobalValue *GV : Dead) {
    if (auto *F = dyn_cast<Function>(GV)) {
      F->deleteBody();
      F->setComdat(nullptr);
      F->setLinkage(GlobalValue::ExternalLinkage);
    } else if (auto *V = dyn_cast<GlobalVariable>(GV)) {
      V->setInitializer(nullptr);
      V->setComdat(nullptr);
      V->setLinkage(GlobalValue::ExternalLinkage);
    }
  }
  for (GlobalValue *GV : Dead) {
    if (isa<GlobalAlias>(GV) || isa<GlobalIFunc>(GV)) {
      GV->removeDeadConstantUsers();
      if (!GV->use_empty())
        GV->replaceAllUsesWith(PoisonValue::get(GV->getType()));
      GV->eraseFromParent();
    }
  }
  // Declarations nothing uses (the dead bodies were their only users).
  SmallVector<GlobalValue *, 64> Unused;
  for (GlobalValue &GV : M.global_values()) {
    if (!GV.isDeclaration() || GV.getName().starts_with("llvm."))
      continue;
    if (auto *F = dyn_cast<Function>(&GV))
      if (F->isIntrinsic())
        continue;
    GV.removeDeadConstantUsers();
    if (GV.use_empty())
      Unused.push_back(&GV);
  }
  for (GlobalValue *GV : Unused)
    GV->eraseFromParent();
}
