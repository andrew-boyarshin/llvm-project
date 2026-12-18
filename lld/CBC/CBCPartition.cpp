//===- CBCPartition.cpp - Native functions in a CBC product ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "CBCPartition.h"
#include "CBCUnsupported.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/Transforms/Utils/ValueMapper.h"
#include "llvm/IR/Constant.h"
#include "llvm/IR/ReplaceConstant.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Demangle/Demangle.h"
#include <optional>

using namespace llvm;
using namespace lld;

void cbc::applyModeList(Module &M, const CBCModeList &List) {
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    std::string Demangled = demangle(F.getName());
    CBCModeList::Match Hit =
        List.query(M.getSourceFileName(), M.getSourceFileName(), F.getName(),
                   Demangled == F.getName() ? StringRef() : StringRef(Demangled));
    if (Hit.M == CBCModeList::Mode::None)
      continue;
    if (Hit.M == CBCModeList::Mode::NativeHint) {
      // A hint never overrides what the source or an earlier list decided.
      if (F.hasFnAttribute("cbc-mode"))
        continue;
      F.addFnAttr("cbc-mode", "native");
      F.addFnAttr("cbc-native-hint", "1");
      F.addFnAttr("cbc-mode-origin", "mode list " + List.describe(Hit));
      continue;
    }
    F.removeFnAttr("cbc-mode");
    F.removeFnAttr("cbc-native-hint");
    if (Hit.M != CBCModeList::Mode::Auto)
      F.addFnAttr("cbc-mode", CBCModeList::modeName(Hit.M));
    F.addFnAttr("cbc-mode-origin", "mode list " + List.describe(Hit));
  }
}

namespace {

/// Can a call with this signature cross the bytecode/native boundary?
bool sigLegal(FunctionType *FT) { return cbcSignatureLowerable(FT); }

bool isNativeMode(const Function &F) {
  return F.getFnAttribute("cbc-mode").getValueAsString() == "native";
}

std::string describeFn(const Function &F) {
  std::string D = demangle(F.getName());
  return "'" + D + "'";
}

std::string origin(const Function &F) {
  Attribute A = F.getFnAttribute("cbc-mode-origin");
  return A.isValid() ? A.getValueAsString().str() : std::string();
}

struct Partitioner {
  Module &C;
  const cbc::PartitionOptions &Opts;
  SetVector<Function *> Native;     // definitions compiled natively
  DenseMap<Function *, std::string> Reason;
  DenseMap<Function *, Function *> ForcedBy; // callee that forced F native
  SetVector<Function *> Clones;     // internal copies placed in N
  SetVector<GlobalVariable *> NativeData;
  SetVector<GlobalVariable *> CloneConst;
  SetVector<GlobalVariable *> Shared; // image variables native code reaches by slot
  /// Clones whose original is still used by bytecode (it stays in C).
  SetVector<Function *> LiveClones;
  bool Failed = false;
  /// Native-hint functions the partition cannot honour (reason by function);
  /// the driver makes them bytecode and partitions again.
  MapVector<Function *, std::string> Demote;

  Partitioner(Module &C, const cbc::PartitionOptions &O) : C(C), Opts(O) {}

  void err(const Twine &T) {
    error("CBC: " + T);
    Failed = true;
  }

  static bool isHint(const Function &F) {
    return F.hasFnAttribute("cbc-native-hint");
  }

  /// The seed (mode-list or attribute) function that made \p F native, by
  /// following ForcedBy.
  Function *rootOf(Function *F) const {
    SmallPtrSet<Function *, 8> Seen;
    while (Seen.insert(F).second) {
      auto It = ForcedBy.find(F);
      if (It == ForcedBy.end())
        break;
      F = It->second;
    }
    return F;
  }

  /// Report a conflict caused by native function \p N. When it is a hint, the
  /// hint is withdrawn instead (the driver partitions again); otherwise it is
  /// an error.
  void conflict(Function *N, const Twine &Msg) {
    Function *Root = N ? rootOf(N) : nullptr;
    if (Root && isHint(*Root)) {
      Demote.insert({Root, Msg.str()});
      return;
    }
    err(Msg);
  }

  /// A conflict about \p F, which is native or a clone: blame the hints that
  /// can reach it (a clone is blamed on the native functions that call it).
  void conflictAt(Function *F, const Twine &Msg) {
    SmallVector<Function *, 8> Work{F};
    SmallPtrSet<Function *, 8> Seen;
    SmallVector<Function *, 4> Hints;
    bool Other = false;
    while (!Work.empty()) {
      Function *X = Work.pop_back_val();
      if (!Seen.insert(X).second)
        continue;
      if (Native.count(X)) {
        Function *R = rootOf(X);
        if (isHint(*R))
          Hints.push_back(R);
        else
          Other = true;
        continue;
      }
      for (User *U : X->users())
        if (auto *I = dyn_cast<Instruction>(U))
          Work.push_back(const_cast<Function *>(I->getFunction()));
    }
    if (Other || Hints.empty()) {
      err(Msg);
      return;
    }
    for (Function *H : Hints)
      Demote.insert({H, Msg.str()});
  }

  /// A function whose body lives in the bytecode module.
  bool bytecodeSide(const Function *F) const {
    return !Native.count(const_cast<Function *>(F)) &&
           (!Clones.count(const_cast<Function *>(F)) ||
            LiveClones.count(const_cast<Function *>(F)));
  }

  void computeLiveClones() {
    bool Changed = true;
    while (Changed) {
      Changed = false;
      for (Function *H : Clones) {
        if (LiveClones.count(H))
          continue;
        for (const User *U : H->users()) {
          bool Live = false;
          if (auto *I = dyn_cast<Instruction>(U))
            Live = bytecodeSide(I->getFunction());
          else
            Live = true;
          if (Live) {
            LiveClones.insert(H);
            Changed = true;
            break;
          }
        }
      }
    }
  }

  bool inN(const Function *F) const {
    return Native.count(const_cast<Function *>(F)) ||
           Clones.count(const_cast<Function *>(F));
  }

  static bool isForbiddenName(StringRef N) {
    return N == "main" || N == "__cbc_main" || N.starts_with("__cbc_");
  }

  /// Functions that contain C++ exception handling or call the unwinder.
  static bool hasEH(const Function &F) {
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB) {
        if (isa<InvokeInst>(I) || isa<LandingPadInst>(I) || isa<ResumeInst>(I) ||
            isa<CleanupReturnInst>(I) || isa<CatchReturnInst>(I))
          return true;
        if (const auto *CB = dyn_cast<CallBase>(&I))
          if (const Function *Callee = CB->getCalledFunction()) {
            StringRef N = Callee->getName();
            if (N.starts_with("__cxa_") || N.starts_with("_Unwind_"))
              return true;
          }
      }
    return false;
  }

  /// Callers (functions with a call or other instruction use) of \p F.
  void forEachInstructionUser(Function *F,
                              function_ref<void(Function *Caller, bool Direct)> CB) {
    for (Use &U : F->uses()) {
      auto *I = dyn_cast<Instruction>(U.getUser());
      if (!I)
        continue;
      auto *Call = dyn_cast<CallBase>(I);
      bool Direct = Call && Call->getCalledOperand() == F &&
                    !Call->isArgOperand(&U);
      CB(I->getFunction(), Direct);
    }
  }

  bool seed() {
    for (Function &F : C) {
      if (F.isDeclaration() || !isNativeMode(F))
        continue;
      if (isHint(F)) {
        std::string Why;
        if (isForbiddenName(F.getName()))
          Why = "is part of the CBC runtime or entry";
        else if (hasEH(F))
          Why = "contains C++ exception handling";
        else if (!sigLegal(F.getFunctionType()))
          Why = "has a signature that cannot cross the boundary";
        if (!Why.empty()) {
          Demote.insert({&F, Why});
          continue;
        }
      }
      if (isForbiddenName(F.getName())) {
        Attribute Auto = F.getFnAttribute("cbc-auto");
        err("'" + F.getName() +
            "' is part of the CBC runtime or entry and cannot be native" +
            (Auto.isValid() ? " (it contains " + Auto.getValueAsString().str() +
                                  "); move that code into a separate function"
                            : origin(F).empty() ? "" : " (" + origin(F) + ")"));
        continue;
      }
      if (hasEH(F)) {
        err(describeFn(F) +
            ": native functions cannot contain C++ exception handling; use "
            "-fno-exceptions for this function or isolate the native code in a "
            "leaf function");
        continue;
      }
      Native.insert(&F);
      Attribute Auto = F.getFnAttribute("cbc-auto");
      Reason[&F] = Auto.isValid() ? "automatic: " + Auto.getValueAsString().str()
                   : origin(F).empty() ? "attribute"
                                       : origin(F);
    }
    // ifunc resolvers run at load time and are host code (agents/31 §5.10).
    for (GlobalIFunc &GI : C.ifuncs()) {
      auto *R = dyn_cast_or_null<Function>(
          GI.getResolver() ? GI.getResolver()->stripPointerCasts() : nullptr);
      if (!R || R->isDeclaration())
        continue;
      Native.insert(R);
      Reason[R] = "resolver of ifunc " + demangle(GI.getName());
    }
    return !Failed;
  }

  /// Upward forcing: callers/address-takers of native functions whose
  /// signature cannot cross the boundary become native themselves.
  void forceUpward() {
    SmallVector<Function *, 16> Work(Native.begin(), Native.end());
    while (!Work.empty()) {
      Function *N = Work.pop_back_val();
      if (sigLegal(N->getFunctionType()))
        continue;
      forEachInstructionUser(N, [&](Function *Caller, bool) {
        if (Native.count(Caller))
          return;
        if (Caller->getFnAttribute("cbc-mode").getValueAsString() ==
            "bytecode") {
          conflict(N, describeFn(*Caller) + " is 'cbc(bytecode)' but would have to be "
              "native because it uses " + describeFn(*N) +
              ", whose signature cannot cross the bytecode/native boundary");
          return;
        }
        if (isForbiddenName(Caller->getName())) {
          conflict(N, "'" + demangle(Caller->getName()) +
              "' would have to be native because it calls " + describeFn(*N) +
              "; " + describeFn(*N) + " is native and its signature cannot "
              "cross the bytecode/native boundary: wrap the vector code in a "
              "function taking pointers/scalars, or mark both 'native'");
          return;
        }
        if (hasEH(*Caller)) {
          conflict(N, describeFn(*Caller) + " would have to be native because it uses " +
              describeFn(*N) + " but contains C++ exception handling");
          return;
        }
        Native.insert(Caller);
        ForcedBy[Caller] = N;
        Reason[Caller] = "calls " + demangle(N->getName()) +
                         " whose signature cannot cross the boundary";
        Work.push_back(Caller);
      });
    }
  }

  static bool cloneable(const Function &F) {
    if (F.isDeclaration() || F.isIntrinsic())
      return false;
    switch (F.getLinkage()) {
    case GlobalValue::InternalLinkage:
    case GlobalValue::PrivateLinkage:
    case GlobalValue::LinkOnceODRLinkage:
    case GlobalValue::WeakODRLinkage:
    case GlobalValue::AvailableExternallyLinkage:
      break;
    default:
      return false;
    }
    if (isForbiddenName(F.getName()) || hasEH(F))
      return false;
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB)
        for (const Use &Op : I.operands())
          if (auto *GV = dyn_cast<GlobalVariable>(Op.get()->stripPointerCasts()))
            if (GV->isThreadLocal())
              return false;
    return true;
  }

  /// Add the stay-native closure: direct callees that are internal or
  /// linkonce are cloned into N.
  void closure() {
    if (!Opts.cloneInternal)
      return;
    SmallVector<Function *, 16> Work(Native.begin(), Native.end());
    while (!Work.empty()) {
      Function *F = Work.pop_back_val();
      for (BasicBlock &BB : *F)
        for (Instruction &I : BB)
          if (auto *Call = dyn_cast<CallBase>(&I))
            if (Function *Callee = Call->getCalledFunction())
              if (!inN(Callee) && cloneable(*Callee)) {
                Clones.insert(Callee);
                Work.push_back(Callee);
              }
    }
  }

  /// Collect the functions and variables an instruction-level / initializer
  /// operand tree references.
  static void collectRefs(const Value *V, SmallPtrSetImpl<const Constant *> &Seen,
                          SmallVectorImpl<GlobalValue *> &Out) {
    if (auto *GV = dyn_cast<GlobalValue>(V)) {
      Out.push_back(const_cast<GlobalValue *>(GV));
      if (auto *GA = dyn_cast<GlobalAlias>(GV))
        collectRefs(GA->getAliasee(), Seen, Out);
      return;
    }
    auto *Cst = dyn_cast<Constant>(V);
    if (!Cst || !Seen.insert(Cst).second)
      return;
    for (const Use &Op : Cst->operands())
      collectRefs(Op.get(), Seen, Out);
  }

  void refsOf(const Function &F, SmallVectorImpl<GlobalValue *> &Out) {
    SmallPtrSet<const Constant *, 16> Seen;
    for (const BasicBlock &BB : F)
      for (const Instruction &I : BB)
        for (const Use &Op : I.operands())
          collectRefs(Op.get(), Seen, Out);
  }

  /// Does a use of \p V from the bytecode side exist (function not in N, or a
  /// global initializer/alias that stays in C)?
  bool usedFromBytecode(const GlobalValue *G, const Function *&UserFn) {
    SmallVector<const User *, 8> Work;
    SmallPtrSet<const User *, 16> Seen;
    for (const User *U : G->users())
      Work.push_back(U);
    while (!Work.empty()) {
      const User *U = Work.pop_back_val();
      if (!Seen.insert(U).second)
        continue;
      if (auto *I = dyn_cast<Instruction>(U)) {
        if (bytecodeSide(I->getFunction())) {
          UserFn = I->getFunction();
          return true;
        }
        continue;
      }
      if (auto *GV = dyn_cast<GlobalVariable>(U)) {
        if (GV->getName().starts_with("llvm."))
          continue; // llvm.used / ctor lists stay in C and name functions only
        if (!NativeData.count(const_cast<GlobalVariable *>(GV)) &&
            !CloneConst.count(const_cast<GlobalVariable *>(GV)))
          return true;
        continue;
      }
      if (isa<GlobalAlias>(U) || isa<GlobalIFunc>(U))
        return true;
      for (const User *UU : U->users())
        Work.push_back(UU);
    }
    return false;
  }

  /// Data placement for N1: constants are cloned, variables used only by native
  /// code move to N, variables used by both sides stay in the image and are
  /// reached by a slot (N2).
  void classifyData() {
    SetVector<GlobalVariable *> Wanted;
    auto scan = [&](Function *F) {
      SmallVector<GlobalValue *, 16> Refs;
      refsOf(*F, Refs);
      for (GlobalValue *GV : Refs)
        if (auto *V = dyn_cast<GlobalVariable>(GV))
          if (!V->isDeclaration() && !V->getName().starts_with("llvm."))
            Wanted.insert(V);
    };
    for (Function *F : Native)
      scan(F);
    for (Function *F : Clones)
      scan(F);
    for (size_t I = 0; I < Wanted.size(); ++I) {
      GlobalVariable *G = Wanted[I];
      bool Const = G->isConstant() &&
                   (G->hasPrivateLinkage() || G->hasLocalLinkage() ||
                    G->hasGlobalUnnamedAddr() || G->hasLinkOnceODRLinkage());
      if (Const) {
        CloneConst.insert(G);
      } else {
        NativeData.insert(G);
      }
      // An initializer pulls what it references into N.
      if (G->hasInitializer()) {
        SmallVector<GlobalValue *, 8> Refs;
        SmallPtrSet<const Constant *, 16> Seen;
        collectRefs(G->getInitializer(), Seen, Refs);
        for (GlobalValue *R : Refs)
          if (auto *V = dyn_cast<GlobalVariable>(R))
            if (!V->isDeclaration())
              Wanted.insert(V);
      }
    }
    // Variables used by both sides stay in the image; native code reaches
    // them through a pointer slot the bytecode side fills at startup (N2).
    // Static native data cannot hold the address of such a variable, because
    // the address only exists at run time: a variable (or a constant that
    // would be cloned) whose initializer names a shared variable is shared
    // itself, which is what the variable it names would have forced anyway
    // when its initializer is read by bytecode. Both rules feed each other.
    auto refsShared = [&](GlobalVariable *G) {
      if (!G->hasInitializer())
        return false;
      SmallVector<GlobalValue *, 8> Refs;
      SmallPtrSet<const Constant *, 16> Seen;
      collectRefs(G->getInitializer(), Seen, Refs);
      for (GlobalValue *R : Refs)
        if (auto *V = dyn_cast<GlobalVariable>(R))
          if (Shared.count(V))
            return true;
      return false;
    };
    auto share = [&](GlobalVariable *G, const char *Why) {
      if (G->isThreadLocal()) {
        std::string Msg = "thread-local '" + demangle(G->getName()) + "' is " +
                          Why + "; CBC TLS is emulated and native TLS is not, "
                          "so it cannot be shared";
        // Withdraw the hints whose native code uses it; otherwise an error.
        SmallVector<Function *, 4> Users;
        for (const User *U : G->users())
          if (auto *I = dyn_cast<Instruction>(U))
            if (inN(I->getFunction()))
              Users.push_back(const_cast<Function *>(I->getFunction()));
        if (Users.empty())
          err(Msg);
        for (Function *U : Users)
          conflictAt(U, Msg);
      }
      Shared.insert(G);
      NativeData.remove(G);
      CloneConst.remove(G);
    };
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (GlobalVariable *G : NativeData) {
        const Function *UserFn = nullptr;
        if (usedFromBytecode(G, UserFn))
          share(G, "used by native and bytecode code");
        else if (refsShared(G))
          share(G, "initialized with the address of a shared variable");
        else
          continue;
        Changed = true;
        break;
      }
      if (Changed)
        continue;
      for (GlobalVariable *G : CloneConst)
        if (refsShared(G)) {
          share(G, "initialized with the address of a shared variable");
          Changed = true;
          break;
        }
    }
  }

  /// Bytecode-side functions called or address-taken from N.
  SmallVector<Function *, 16> stubTargets() {
    SetVector<Function *> Out;
    auto scan = [&](Function *F) {
      SmallVector<GlobalValue *, 16> Refs;
      refsOf(*F, Refs);
      for (GlobalValue *GV : Refs)
        if (auto *Fn = dyn_cast<Function>(GV))
          if (!Fn->isIntrinsic() && !inN(Fn) && !Fn->isDeclaration())
            Out.insert(Fn);
    };
    for (Function *F : Native)
      scan(F);
    for (Function *F : Clones)
      scan(F);
    // Native-owned data and cloned constants (vtables, tables of function pointers) can hold bytecode function
    // addresses: those need a stub as well.
    auto scanInit = [&](GlobalVariable *G) {
      SmallVector<GlobalValue *, 8> Refs;
      SmallPtrSet<const Constant *, 16> Seen;
      if (G->hasInitializer())
        collectRefs(G->getInitializer(), Seen, Refs);
      for (GlobalValue *R : Refs)
        if (auto *Fn = dyn_cast<Function>(R))
          if (!Fn->isIntrinsic() && !inN(Fn) && !Fn->isDeclaration())
            Out.insert(Fn);
    };
    for (GlobalVariable *G : NativeData)
      scanInit(G);
    for (GlobalVariable *G : CloneConst)
      scanInit(G);
    return SmallVector<Function *, 16>(Out.begin(), Out.end());
  }

  /// Is the address (not just a direct call) of \p F used by native code?
  bool addressTakenFromN(const Function *F) {
    for (const Use &U : F->uses()) {
      const User *Usr = U.getUser();
      if (auto *I = dyn_cast<Instruction>(Usr)) {
        if (!inN(I->getFunction()))
          continue;
        auto *Call = dyn_cast<CallBase>(I);
        if (Call && Call->getCalledOperand() == F && !Call->isArgOperand(&U))
          continue;
        return true;
      }
      if (isa<GlobalVariable>(Usr) &&
          (NativeData.count(const_cast<GlobalVariable *>(cast<GlobalVariable>(Usr))) ||
           CloneConst.count(const_cast<GlobalVariable *>(cast<GlobalVariable>(Usr)))))
        return true;
      if (isa<Constant>(Usr) && !isa<GlobalVariable>(Usr))
        return true; // conservative: reached through a constant expression
    }
    return false;
  }

  bool needsRename(const Function &F) const {
    bool Plain = F.getLinkage() == GlobalValue::ExternalLinkage &&
                 F.getVisibility() == GlobalValue::DefaultVisibility;
    return !Plain || F.getName().starts_with("_Z");
  }

  void print() {
    for (Function *F : Native)
      lld::outs() << "cbc-partition: " << demangle(F->getName()) << " native ("
             << Reason.lookup(F) << ")\n";
    for (Function *F : Clones)
      lld::outs() << "cbc-partition: " << demangle(F->getName())
             << " cloned into native\n";
    for (GlobalVariable *G : NativeData)
      lld::outs() << "cbc-partition: global " << demangle(G->getName())
             << " native-owned\n";
    for (GlobalVariable *G : Shared)
      lld::outs() << "cbc-partition: global " << demangle(G->getName())
             << " shared (image variable, native access through a slot)\n";
  }
};

} // namespace

/// agents/31 §5.5: a declaration annotated in one file must agree with the
/// definition (or with the absence of a bytecode definition) in the link.
static bool checkModeDecls(Module &C) {
  NamedMDNode *Decls = C.getNamedMetadata("cbc.mode.decls");
  if (!Decls)
    return true;
  bool Ok = true;
  DenseSet<std::pair<StringRef, StringRef>> Seen;
  for (const MDNode *N : Decls->operands()) {
    if (N->getNumOperands() < 2)
      continue;
    StringRef Name = cast<MDString>(N->getOperand(0))->getString();
    StringRef Declared = cast<MDString>(N->getOperand(1))->getString();
    StringRef File = N->getNumOperands() > 2
                         ? cast<MDString>(N->getOperand(2))->getString()
                         : StringRef("a module");
    if (!Seen.insert({Name, File}).second)
      continue;
    Function *F = C.getFunction(Name);
    if (!F || F->isDeclaration()) {
      // Defined elsewhere (a native input or library) or not at all: that is
      // native code by definition.
      if (Declared == "bytecode") {
        error("CBC: '" + demangle(Name) + "' is declared 'cbc(bytecode)' in " +
              File + " but has no bytecode definition in this link");
        Ok = false;
      }
      continue;
    }
    bool DefNative = F->getFnAttribute("cbc-mode").getValueAsString() == "native";
    StringRef DefMode = DefNative ? "native"
                        : F->getFnAttribute("cbc-mode").getValueAsString() == "bytecode"
                            ? "bytecode"
                            : "bytecode (not marked native)";
    if ((Declared == "native") != DefNative) {
      error("CBC: '" + demangle(Name) + "' is declared " + Declared + " in " +
            File + " but defined as " + DefMode);
      Ok = false;
    }
  }
  return Ok;
}

bool cbc::partitionComposite(Module &C, std::unique_ptr<Module> &N,
                             const PartitionOptions &Opts) {
  N.reset();
  if (!checkModeDecls(C))
    return false;
  // Constructor/destructor aliases (C1 -> C2, D1 -> D2) are the same function under another name. The partition,
  // the stubs and the native references work on functions, so point every use at the aliasee; the alias itself stays
  // as the exported name.
  for (GlobalAlias &GA : llvm::make_early_inc_range(C.aliases()))
    if (auto *F = dyn_cast<Function>(GA.getAliasee()->stripPointerCasts()))
      if (!GA.use_empty() && !F->isInterposable())
        GA.replaceAllUsesWith(F);
  // Native hints (mode list section [native-hint]) are honoured when the
  // partition allows it. A hint that causes a conflict is withdrawn (it stays
  // bytecode) and the partition is computed again; anything else that fails is
  // an error as before.
  std::vector<std::pair<std::string, std::string>> Withdrawn;
  auto withdraw = [&](Partitioner &Part) {
    for (auto &[F, Why] : Part.Demote) {
      Withdrawn.emplace_back(describeFn(*F), Why);
      F->removeFnAttr("cbc-mode");
      F->removeFnAttr("cbc-native-hint");
    }
  };
  std::optional<Partitioner> PO;
  for (;;) {
    PO.emplace(C, Opts);
    Partitioner &Cur = *PO;
    if (!Cur.seed())
      return false;
    if (!Cur.Demote.empty()) {
      withdraw(Cur);
      continue;
    }
    if (Cur.Native.empty() && C.getModuleInlineAsm().empty())
      return true;
    for (GlobalIFunc &GI : C.ifuncs())
      if (Triple(C.getTargetTriple()).isAndroid()) {
        error("CBC: ifunc '" + demangle(GI.getName()) +
              "' is not supported on Android CBC");
        return false;
      }
    Cur.forceUpward();
    if (Cur.Failed)
      return false;
    if (Cur.Demote.empty()) {
      Cur.closure();
      Cur.computeLiveClones();
      Cur.classifyData();
      if (Cur.Failed)
        return false;
    }
    if (Cur.Demote.empty())
      break;
    withdraw(Cur);
  }
  Partitioner &P = *PO;
  // A native function has no exception handling (checked above), so a
  // personality routine it still names is dead and would drag a bytecode
  // function into the native module.
  for (Function *F : P.Native)
    F->setPersonalityFn(nullptr);
  for (Function *F : P.Clones)
    F->setPersonalityFn(nullptr);
  if (Opts.print || Opts.remarks)
    for (auto &[Name, Why] : Withdrawn)
      message("remark: " + Name + " stays bytecode (native hint withdrawn: " +
              Why + ") [-Rcbc-native]");
  if (Opts.print)
    P.print();

  // Bytecode functions called from N need a stub; their signature must be
  // representable.
  SmallVector<Function *, 16> Stubs = P.stubTargets();
  for (Function *F : Stubs)
    if (!sigLegal(F->getFunctionType())) {
      error("CBC: native code uses bytecode function " + describeFn(*F) +
            " whose signature cannot cross the boundary; mark it native");
      return false;
    }

  if (Opts.remarks) {
    for (Function *F : P.Native)
      message("remark: " + describeFn(*F) + " compiled as native code (" +
              P.Reason.lookup(F) + ") [-Rcbc-native]");
    for (Function *F : P.Clones)
      message("remark: " + describeFn(*F) +
              " cloned into native code [-Rcbc-native]");
    SmallPtrSet<const Function *, 16> StubSet(Stubs.begin(), Stubs.end());
    auto edges = [&](Function *F) {
      SmallPtrSet<const Function *, 4> Seen;
      for (BasicBlock &BB : *F)
        for (Instruction &I : BB)
          if (auto *CB = dyn_cast<CallBase>(&I))
            if (const Function *Callee = CB->getCalledFunction())
              if (StubSet.contains(Callee) && Seen.insert(Callee).second)
                message("remark: native function " + describeFn(*F) +
                        " calls bytecode function " + describeFn(*Callee) +
                        " through a stub (slow path) [-Rcbc-native]");
    };
    for (Function *F : P.Native)
      edges(F);
    for (Function *F : P.Clones)
      edges(F);
  }

  // A native loop that calls bytecode on every iteration pays a native ->
  // bytecode transition each time (agents/31 §12.1, measured costs).
  if (Opts.warnHot) {
    SmallPtrSet<const Function *, 16> StubSet(Stubs.begin(), Stubs.end());
    auto check = [&](Function *F) {
      if (F->isDeclaration())
        return;
      DominatorTree DT(*F);
      LoopInfo LI(DT);
      if (LI.empty())
        return;
      for (BasicBlock &BB : *F) {
        if (!LI.getLoopFor(&BB))
          continue;
        for (Instruction &I : BB)
          if (auto *CB = dyn_cast<CallBase>(&I))
            if (const Function *Callee = CB->getCalledFunction())
              if (StubSet.contains(Callee)) {
                warn("CBC: native function " + describeFn(*F) +
                     " calls bytecode function " + describeFn(*Callee) +
                     " inside a loop; every call crosses from native to "
                     "bytecode code (see agents/31 §12.1); move the callee "
                     "into native code or batch the work "
                     "[-Wcbc-native-hot]");
                return;
              }
      }
    };
    for (Function *F : P.Native)
      check(F);
    for (Function *F : P.Clones)
      check(F);
  }

  // Aliases of native functions (agents/31 §5.7). The alias must not stay in C: deleteBody() below would leave it
  // pointing at a declaration (invalid IR, and LazyCallGraph then runs the inliner pipeline on the body-less
  // aliasee). Instead the alias moves into N, next to its aliasee, where the native link defines the same exported
  // name; C reaches the function through the aliasee's name (every use is redirected below).
  SmallPtrSet<const GlobalAlias *, 4> NativeAliases;
  for (GlobalAlias &GA : C.aliases()) {
    const GlobalObject *Obj = GA.getAliaseeObject();
    if (auto *F = dyn_cast_or_null<Function>(Obj)) {
      if (!P.Native.count(const_cast<Function *>(F)))
        continue;
      if (GA.getAliasee()->stripPointerCasts() != F) {
        error("CBC: alias '" + demangle(GA.getName()) +
              "' of native function " + describeFn(*F) +
              " has an offset aliasee, which is not supported");
        return false;
      }
      NativeAliases.insert(&GA);
    } else if (auto *V = dyn_cast_or_null<GlobalVariable>(Obj)) {
      if (P.NativeData.count(const_cast<GlobalVariable *>(V)) ||
          P.CloneConst.count(const_cast<GlobalVariable *>(V))) {
        error("CBC: alias '" + demangle(GA.getName()) + "' of native data '" +
              demangle(V->getName()) + "' is not supported");
        return false;
      }
    }
  }

  // Names the bytecode side uses for native functions.
  SmallVector<Function *, 16> NativeUsedByC;
  for (Function *F : P.Native) {
    bool UsedByC = false;
    for (const User *U : F->users()) {
      if (auto *I = dyn_cast<Instruction>(U)) {
        if (P.bytecodeSide(I->getFunction()))
          UsedByC = true;
      } else {
        UsedByC = true; // initializers, ctor lists, aliases, constant users
      }
    }
    if (UsedByC)
      NativeUsedByC.push_back(F);
    if (UsedByC && P.needsRename(*F)) {
      F->setName("__cbc_nat." + F->getName());
      F->setLinkage(GlobalValue::ExternalLinkage);
      F->setVisibility(GlobalValue::DefaultVisibility);
      F->setUnnamedAddr(GlobalValue::UnnamedAddr::None);
      F->setComdat(nullptr);
      F->setDSOLocal(false);
    } else if (UsedByC) {
      F->setUnnamedAddr(GlobalValue::UnnamedAddr::None);
    }
  }
  // Bytecode functions called from native code: the wrap emits a stub with
  // the same name; internal ones need an external, hidden name first.
  for (Function *F : Stubs) {
    if (F->hasLocalLinkage() || F->isWeakForLinker() ||
        F->hasAvailableExternallyLinkage()) {
      F->setLinkage(GlobalValue::ExternalLinkage);
      F->setVisibility(GlobalValue::HiddenVisibility);
      F->setComdat(nullptr);
    }
    F->setUnnamedAddr(GlobalValue::UnnamedAddr::None);
    F->addFnAttr("cbc-export");
    if (P.addressTakenFromN(F))
      F->addFnAttr("cbc-addr-taken");
  }

  // Clone, then strip C.
  ValueToValueMapTy VMap;
  // ifuncs and the names bytecode uses for them.
  for (GlobalIFunc &GI : C.ifuncs()) {
    if (GI.getLinkage() != GlobalValue::ExternalLinkage ||
        GI.getVisibility() != GlobalValue::DefaultVisibility ||
        GI.getName().starts_with("_Z")) {
      GI.setName("__cbc_nat." + GI.getName());
      GI.setLinkage(GlobalValue::ExternalLinkage);
      GI.setVisibility(GlobalValue::DefaultVisibility);
    }
  }
  auto Keep = [&](const GlobalValue *GV) -> bool {
    if (isa<GlobalIFunc>(GV))
      return true;
    if (const auto *A = dyn_cast<GlobalAlias>(GV))
      return NativeAliases.contains(A);
    if (const auto *F = dyn_cast<Function>(GV))
      return P.inN(F);
    if (const auto *V = dyn_cast<GlobalVariable>(GV))
      return P.NativeData.count(const_cast<GlobalVariable *>(V)) ||
             P.CloneConst.count(const_cast<GlobalVariable *>(V));
    return false;
  };
  N = CloneModule(C, VMap, Keep);

  // The names the bytecode side uses for native functions are reached through the host's native table (agents/30),
  // so they need no dynamic symbol: hide them. A native function that kept its own plain name is the product's API
  // and stays as it is.
  for (Function *F : P.Native)
    if (F->getName().starts_with("__cbc_nat."))
      cast<Function>(VMap[F])->setVisibility(GlobalValue::HiddenVisibility);
  for (GlobalIFunc &GI : N->ifuncs())
    if (GI.getName().starts_with("__cbc_nat."))
      GI.setVisibility(GlobalValue::HiddenVisibility);

  // Hosts: clones and internal constants are private to N.
  for (Function *F : P.Clones) {
    auto *NF = cast<Function>(VMap[F]);
    NF->setLinkage(GlobalValue::InternalLinkage);
    NF->setVisibility(GlobalValue::DefaultVisibility);
    NF->setComdat(nullptr);
  }
  for (GlobalVariable *G : P.CloneConst) {
    auto *NG = cast<GlobalVariable>(VMap[G]);
    if (!NG->hasLocalLinkage())
      NG->setLinkage(GlobalValue::InternalLinkage);
    NG->setComdat(nullptr);
  }
  for (GlobalVariable *G : P.NativeData) {
    auto *NG = cast<GlobalVariable>(VMap[G]);
    if (NG->isWeakForLinker() && NG->hasLinkOnceLinkage())
      NG->setLinkage(GlobalValue::WeakODRLinkage);
    // CBC visibility rules: nothing but explicit default-visibility externals
    // is exported from the host module.
  }
  // Drop what must never reach the host module.
  SmallVector<GlobalVariable *, 4> Drop;
  for (GlobalVariable &G : N->globals())
    if (G.getName().starts_with("llvm.") && G.isDeclaration())
      Drop.push_back(&G);
  for (GlobalVariable *G : Drop)
    G->eraseFromParent();
  if (NamedMDNode *MD = N->getNamedMetadata("cbc.aotDeps"))
    N->eraseNamedMetadata(MD);
  if (NamedMDNode *MD = N->getNamedMetadata("cbc.mode.decls"))
    N->eraseNamedMetadata(MD);
  for (Function &F : *N) {
    F.removeFnAttr("cbc");
    F.removeFnAttr("no-jump-tables");
    F.removeFnAttr("cbc-export");
    F.removeFnAttr("cbc-addr-taken");
  }
  // Hidden/internal definitions in C that N still declares keep their
  // visibility (same output object).

  // N2: shared variables. N reaches them through a slot it defines; C stores
  // the image address of each into its slot before any constructor runs.
  if (!P.Shared.empty()) {
    LLVMContext &Ctx = C.getContext();
    Type *PtrTy = PointerType::get(Ctx, 0);
    Function *Bind = Function::Create(
        FunctionType::get(Type::getVoidTy(Ctx), false),
        GlobalValue::InternalLinkage, "__cbc_native_bind", &C);
    Bind->addFnAttr(Attribute::NoInline);
    IRBuilder<> B(BasicBlock::Create(Ctx, "entry", Bind));
    for (GlobalVariable *G : P.Shared) {
      std::string SlotName = "__cbc_shared." + G->getName().str();
      auto *CSlot = new GlobalVariable(C, PtrTy, false,
                                       GlobalValue::ExternalLinkage, nullptr,
                                       SlotName);
      B.CreateStore(G, CSlot);

      auto *NSlot = new GlobalVariable(
          *N, PtrTy, false, GlobalValue::ExternalLinkage,
          Constant::getNullValue(PtrTy), SlotName);
      NSlot->setVisibility(GlobalValue::HiddenVisibility); // reached through the native table
      auto *NG = cast<GlobalVariable>(VMap[G]);
      SmallVector<Constant *, 1> One{NG};
      convertUsersOfConstantsToInstructions(One);
      SmallVector<Use *, 8> Uses;
      for (Use &U : NG->uses())
        Uses.push_back(&U);
      for (Use *U : Uses) {
        auto *I = cast<Instruction>(U->getUser());
        BasicBlock::iterator At = I->getIterator();
        if (auto *PN = dyn_cast<PHINode>(I))
          At = PN->getIncomingBlock(*U)->getTerminator()->getIterator();
        IRBuilder<> LB(At->getParent(), At);
        U->set(LB.CreateLoad(PtrTy, NSlot, G->getName() + ".addr"));
      }
      NG->eraseFromParent();
    }
    B.CreateRetVoid();
    // Priority 0 runs before every other constructor (stable sort, first).
    StructType *EntryTy = StructType::get(
        Type::getInt32Ty(Ctx), PtrTy, PtrTy);
    SmallVector<Constant *, 8> Entries;
    Entries.push_back(ConstantStruct::get(
        EntryTy, ConstantInt::get(Type::getInt32Ty(Ctx), 0), Bind,
        Constant::getNullValue(PtrTy)));
    if (GlobalVariable *Old = C.getGlobalVariable("llvm.global_ctors")) {
      if (Old->hasInitializer())
        if (auto *Arr = dyn_cast<ConstantArray>(Old->getInitializer()))
          for (Value *Op : Arr->operands())
            Entries.push_back(cast<Constant>(Op));
      Old->eraseFromParent();
    }
    auto *ArrTy = ArrayType::get(EntryTy, Entries.size());
    new GlobalVariable(C, ArrTy, false, GlobalValue::AppendingLinkage,
                       ConstantArray::get(ArrTy, Entries), "llvm.global_ctors");
  }

  // The bytecode side sees an ifunc as an ordinary native function; glibc's
  // dlsym returns the address the resolver picked. Module-level asm moves to N.
  for (GlobalIFunc &GI : llvm::make_early_inc_range(C.ifuncs())) {
    auto *Decl = Function::Create(cast<FunctionType>(GI.getValueType()),
                                  GlobalValue::ExternalLinkage,
                                  GI.getAddressSpace(), "", &C);
    Decl->takeName(&GI);
    GI.replaceAllUsesWith(Decl);
    GI.eraseFromParent();
  }
  C.removeModuleInlineAsm();

  // The aliases now live in N. Whatever in C still named one refers to the aliasee instead.
  for (const GlobalAlias *CA : NativeAliases) {
    auto *GA = const_cast<GlobalAlias *>(CA);
    auto *F = const_cast<Function *>(cast<Function>(GA->getAliaseeObject()));
    GA->replaceAllUsesWith(F);
    GA->eraseFromParent();
  }

  // Strip bodies of the native functions from C; native-owned data and cloned
  // constants without remaining users disappear.
  for (Function *F : P.Native) {
    F->deleteBody();
    F->setLinkage(GlobalValue::ExternalLinkage);
    F->setComdat(nullptr);
  }
  // Every native function that bytecode calls is reached through the host's native table, whatever its name: an
  // executable that does not export its symbols (agents/24 §5.5.4) must not be searched by name for it.
  for (Function *F : NativeUsedByC)
    F->addFnAttr("cbc-native-slot");
  for (GlobalVariable *G : P.NativeData) {
    G->replaceAllUsesWith(PoisonValue::get(G->getType()));
    G->eraseFromParent();
  }

  // Both halves must be valid IR, and native code must not name a bytecode definition that has no stub
  // (agents/31 §5.7: the failure otherwise surfaces as a crash in a later pass or as a dlopen error).
  for (Module *M : {&C, N.get()}) {
    std::string Msg;
    raw_string_ostream OS(Msg);
    if (verifyModule(*M, &OS)) {
      error("CBC: internal error after partitioning (" +
            std::string(M == &C ? "bytecode" : "native") + " module): " +
            OS.str());
      return false;
    }
  }
  StringSet<> StubNames;
  for (Function *F : Stubs)
    StubNames.insert(F->getName());
  auto checkDecl = [&](const GlobalValue &D, StringRef Kind) {
    // CloneModule declares every function of C in N; only referenced ones matter.
    if (D.use_empty() || D.getName().starts_with("llvm."))
      return true;
    const GlobalValue *Def = C.getNamedValue(D.getName());
    if (!Def || Def->isDeclaration() || StubNames.contains(D.getName()))
      return true;
    std::string From;
    for (const User *U : D.users())
      if (auto *I = dyn_cast<Instruction>(U)) {
        From = " (used by '" + demangle(I->getFunction()->getName()) + "')";
        break;
      }
    error("CBC: native code references the bytecode " + Kind.str() + " '" +
          demangle(D.getName()) + "'" + From +
          ", which has no stub; this is a partitioner bug (agents/31 §5.7)");
    return false;
  };
  bool Ok = true;
  for (const Function &F : *N)
    if (F.isDeclaration())
      Ok &= checkDecl(F, "function");
  for (const GlobalVariable &G : N->globals())
    if (G.isDeclaration())
      Ok &= checkDecl(G, "variable");
  return Ok;
}

bool cbc::compileNativeModule(Module &N, const Triple &Host,
                              SmallVectorImpl<char> &Obj) {
  std::string Err;
  const Target *T = TargetRegistry::lookupTarget(Host, Err);
  if (!T) {
    error("CBC: no host target for native functions: " + Err);
    return false;
  }
  TargetOptions Options;
  auto TM = std::unique_ptr<TargetMachine>(T->createTargetMachine(
      Host, "", "", Options, Reloc::PIC_, CodeModel::Small,
      CodeGenOptLevel::Default));
  if (!TM) {
    error("CBC: cannot create host target machine");
    return false;
  }
  N.setTargetTriple(Host);
  N.setDataLayout(TM->createDataLayout());

  LoopAnalysisManager LAM;
  FunctionAnalysisManager FAM;
  CGSCCAnalysisManager CGAM;
  ModuleAnalysisManager MAM;
  PassBuilder PB(TM.get());
  PB.registerModuleAnalyses(MAM);
  PB.registerCGSCCAnalyses(CGAM);
  PB.registerFunctionAnalyses(FAM);
  PB.registerLoopAnalyses(LAM);
  PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);
  ModulePassManager MPM =
      PB.buildPerModuleDefaultPipeline(OptimizationLevel::O2);
  MPM.run(N, MAM);

  raw_svector_ostream OS(Obj);
  legacy::PassManager CodeGen;
  if (TM->addPassesToEmitFile(CodeGen, OS, nullptr,
                              CodeGenFileType::ObjectFile)) {
    error("CBC: host target cannot emit an object file");
    return false;
  }
  CodeGen.run(N);
  return errorCount() == 0;
}
