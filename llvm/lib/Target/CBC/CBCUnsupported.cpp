//===- CBCUnsupported.cpp - What CBC bytecode cannot represent ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "CBCUnsupported.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/Analysis/OptimizationRemarkEmitter.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

using namespace llvm;

namespace {

bool isForbiddenFP(const Type *Ty) {
  if (!Ty)
    return false;
  if (Ty->isX86_FP80Ty() || Ty->isFP128Ty() || Ty->isPPC_FP128Ty())
    return true;
  if (auto *ST = dyn_cast<StructType>(Ty)) {
    for (Type *E : ST->elements())
      if (isForbiddenFP(E))
        return true;
  }
  if (auto *AT = dyn_cast<ArrayType>(Ty))
    return isForbiddenFP(AT->getElementType());
  if (auto *VT = dyn_cast<VectorType>(Ty))
    return isForbiddenFP(VT->getElementType());
  return false;
}

bool isHalfLike(const Type *Ty) {
  if (!Ty)
    return false;
  if (Ty->isHalfTy() || Ty->isBFloatTy())
    return true;
  if (auto *ST = dyn_cast<StructType>(Ty)) {
    for (Type *E : ST->elements())
      if (isHalfLike(E))
        return true;
  }
  if (auto *AT = dyn_cast<ArrayType>(Ty))
    return isHalfLike(AT->getElementType());
  if (auto *VT = dyn_cast<VectorType>(Ty))
    return isHalfLike(VT->getElementType());
  return false;
}

bool hasVector(const Type *Ty) {
  if (Ty->isVectorTy())
    return true;
  if (auto *ST = dyn_cast<StructType>(Ty)) {
    for (Type *E : ST->elements())
      if (hasVector(E))
        return true;
  }
  if (auto *AT = dyn_cast<ArrayType>(Ty))
    return hasVector(AT->getElementType());
  return false;
}

/// Describes why a signature cannot be lowered; null when it can.
const char *signatureProblem(const FunctionType *FT, bool IncludeVector = true) {
  auto check = [IncludeVector](const Type *T) -> const char * {
    if (IncludeVector && hasVector(T))
      return "vector type";
    if (isForbiddenFP(T))
      return "long double / fp80 / fp128 type";
    if (isHalfLike(T))
      return "half / bfloat type";
    return nullptr;
  };
  if (const char *P = check(FT->getReturnType()))
    return P;
  for (const Type *T : FT->params())
    if (const char *P = check(T))
      return P;
  return nullptr;
}

CBCUnsupportedKind sigKind(const char *Problem) {
  return StringRef(Problem).starts_with("vector")
             ? CBCUnsupportedKind::VectorSignature
             : CBCUnsupportedKind::FPSignature;
}

bool isTargetIntrinsic(const Function *Callee) {
  if (!Callee || !Callee->isIntrinsic())
    return false;
  StringRef N = Callee->getName();
  return N.starts_with("llvm.x86.") || N.starts_with("llvm.aarch64.") ||
         N.starts_with("llvm.arm.") || N == "llvm.read_register" ||
         N.starts_with("llvm.read_register.") || N.starts_with("llvm.write_register");
}

bool isAlwaysInlineDef(const Function *F) {
  return F && !F->isDeclaration() && F->hasFnAttribute(Attribute::AlwaysInline);
}

const char *kindName(CBCUnsupportedKind K) {
  switch (K) {
  case CBCUnsupportedKind::InlineAsm:
    return "inline assembly";
  case CBCUnsupportedKind::TargetIntrinsic:
    return "target intrinsic";
  case CBCUnsupportedKind::FPType:
    return "long double / fp80 / fp128 operation";
  case CBCUnsupportedKind::HalfType:
    return "half / bfloat operation";
  case CBCUnsupportedKind::VectorSignature:
    return "vector type in a function signature";
  case CBCUnsupportedKind::FPSignature:
    return "unsupported floating-point type in a function signature";
  }
  return "unsupported construct";
}

} // namespace

std::string CBCUnsupportedReason::str() const {
  std::string S = kindName(Kind);
  if (!Detail.empty())
    S += " '" + Detail + "'";
  return S;
}

bool llvm::cbcSignatureLowerable(const FunctionType *FT) {
  return signatureProblem(FT) == nullptr;
}

bool llvm::cbcFunctionNeedsNative(const Function &F, CBCUnsupportedReason *Why,
                                  bool IgnoreSignature) {
  if (F.isDeclaration())
    return false;
  auto yes = [&](CBCUnsupportedKind K, const Instruction *I, std::string D) {
    if (Why) {
      Why->Kind = K;
      Why->I = I;
      Why->Detail = std::move(D);
    }
    return true;
  };

  if (!IgnoreSignature)
    // Vector parameters are fine between bytecode functions (the CBC calling
    // convention splits them); only the host ABI cannot be met (see calls to
    // declarations below and upward forcing in the partition).
    if (const char *P = signatureProblem(F.getFunctionType(), false))
      return yes(sigKind(P), nullptr, P);

  for (const BasicBlock &BB : F)
    for (const Instruction &I : BB) {
      if (const auto *CB = dyn_cast<CallBase>(&I)) {
        if (CB->isInlineAsm()) {
          auto *IA = cast<InlineAsm>(CB->getCalledOperand());
          // Empty asm is a barrier / tied copy, expanded by CBCLowerGlobals.
          if (!IA->getAsmString().trim().empty())
            return yes(CBCUnsupportedKind::InlineAsm, &I, "");
        } else if (const Function *Callee = CB->getCalledFunction()) {
          if (isTargetIntrinsic(Callee))
            return yes(CBCUnsupportedKind::TargetIntrinsic, &I,
                       Callee->getName().str());
          // A call that must pass or return a vector / fp80 value cannot be
          // made from bytecode, unless the callee is always_inline and so
          // disappears.
          // Only a declaration is host code with the host ABI; a definition is
          // bytecode or becomes native and then forces its callers.
          if (Callee->isDeclaration() && !Callee->isIntrinsic())
            if (const char *P = signatureProblem(CB->getFunctionType()))
              return yes(sigKind(P), &I,
                         (Callee->getName() + ": " + P).str());
        }
      }
      if (isForbiddenFP(I.getType()))
        return yes(CBCUnsupportedKind::FPType, &I, "");
      if (isHalfLike(I.getType()))
        return yes(CBCUnsupportedKind::HalfType, &I, "");
      for (const Value *Op : I.operands()) {
        if (isForbiddenFP(Op->getType()))
          return yes(CBCUnsupportedKind::FPType, &I, "");
        if (isHalfLike(Op->getType()))
          return yes(CBCUnsupportedKind::HalfType, &I, "");
      }
    }
  return false;
}

namespace {

bool hasExplicitMode(const Function &F, StringRef &Mode) {
  Mode = F.getFnAttribute("cbc-mode").getValueAsString();
  return !Mode.empty();
}

void markNative(Function &F, const std::string &Why) {
  F.addFnAttr("cbc-mode", "native");
  F.addFnAttr("cbc-auto", Why);
}

} // namespace

bool llvm::cbcClassifyModule(Module &M) {
  bool Changed = false;
  SetVector<Function *> Native;

  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    StringRef Mode;
    bool Explicit = hasExplicitMode(F, Mode);
    if (Explicit && Mode == "native") {
      Native.insert(&F);
      continue;
    }
    if (Explicit) // bytecode: a violation, reported by the link
      continue;
    // main and the runtime entries stay bytecode. What they still contain
    // after optimization is rejected with the construct named; folding often
    // removes it (constant long double arithmetic, for one).
    if (F.getName() == "main" || F.getName().starts_with("__cbc_"))
      continue;
    CBCUnsupportedReason Why;
    if (!cbcFunctionNeedsNative(F, &Why, /*IgnoreSignature=*/
                                F.hasFnAttribute(Attribute::AlwaysInline)))
      continue;
    markNative(F, Why.str());
    Native.insert(&F);
    Changed = true;
    if (F.getContext().getDiagHandlerPtr()->isPassedOptRemarkEnabled(
            "cbc-native-fallback")) {
      DebugLoc DL = Why.I ? Why.I->getDebugLoc() : DebugLoc();
      F.getContext().diagnose(OptimizationRemark("cbc-native-fallback",
                                                 "NativeFallback", DL,
                                                 &F.getEntryBlock())
                              << "'" << ore::NV("Function", &F)
                              << "' compiled as native code: " << Why.str());
    }
  }

  // always_inline callees are inlined before TTI is consulted, so their
  // callers must be native as well.
  for (size_t Idx = 0; Idx < Native.size(); ++Idx) {
    Function *Callee = Native[Idx];
    if (!Callee->hasFnAttribute(Attribute::AlwaysInline))
      continue;
    for (User *U : Callee->users()) {
      auto *CB = dyn_cast<CallBase>(U);
      if (!CB || CB->getCalledFunction() != Callee)
        continue;
      Function *Caller = CB->getFunction();
      StringRef Mode;
      if (hasExplicitMode(*Caller, Mode) || Native.count(Caller))
        continue;
      markNative(*Caller, ("inlines always_inline '" + Callee->getName() +
                           "', which needs native code")
                              .str());
      Native.insert(Caller);
      Changed = true;
    }
  }
  return Changed;
}

PreservedAnalyses CBCNativeClassifyPass::run(Module &M, ModuleAnalysisManager &) {
  // Only CBC bitcode, and only when the TU did not ask for hard errors.
  if (!M.getModuleFlag("CBC"))
    return PreservedAnalyses::all();
  if (auto *Flag = mdconst::dyn_extract_or_null<ConstantInt>(
          M.getModuleFlag("cbc-fallback-error")))
    if (Flag->getZExtValue())
      return PreservedAnalyses::all();
  return cbcClassifyModule(M) ? PreservedAnalyses::none()
                              : PreservedAnalyses::all();
}
