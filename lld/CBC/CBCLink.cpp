//===- CBCLink.cpp --------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Mechanical move of llvm/tools/cbc-ld/cbc-ld.cpp emit pipeline.
// Archive extraction is the cbc-ld 64-round loop, not ELF lazy symbols.
//
//===----------------------------------------------------------------------===//

#include "lld/CBC/CBCLink.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Metadata.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/IR/Module.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/IR/PassManager.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Linker/Linker.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Object/Archive.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/CBCModeList.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/CBCABI.h"
#include "llvm/TargetParser/Triple.h"
#include "CBCFileWriter.h"
#include "CBCGC.h"
#include "llvm/Demangle/Demangle.h"
#include "CBCNative.h"
#include "llvm/Support/GlobPattern.h"
#include "llvm/ADT/StringSet.h"
#include "CBCPartition.h"
#include "CBCUnsupported.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/VirtualFileSystem.h"
#include <set>
#include <utility>
#include <vector>

using namespace llvm;
using namespace lld;

namespace {

const Target *findCBCTarget() {
  for (const Target &T : TargetRegistry::targets())
    if (StringRef(T.getName()) == "cbc")
      return &T;
  return nullptr;
}

/// Require !"CBC" on \p M. Returns false after reporting an error.
bool checkCBCModuleFlag(Module &M, StringRef Ident) {
  if (!M.getModuleFlag(CBCModuleFlagKey)) {
    error("'" + Ident + "' was not compiled with -fcbc (missing CBC module flag)");
    return false;
  }
  return true;
}


/// --exclude-libs for a bitcode archive: its external definitions are not exported (lld gives them STV_HIDDEN).
void hideDefinitions(Module &M) {
  for (GlobalValue &GV : M.global_values()) {
    if (GV.isDeclaration() || GV.hasLocalLinkage() || GV.getVisibility() != GlobalValue::DefaultVisibility)
      continue;
    StringRef N = GV.getName();
    if (N.starts_with("llvm.") || N.starts_with("__cbc"))
      continue;
    GV.setVisibility(GlobalValue::HiddenVisibility);
  }
}

/// --wrap, as lld does it for an undefined reference: `sym` becomes `__wrap_sym`, `__real_sym` becomes `sym`. A module
/// that defines `sym` keeps its direct references.
void applyWrap(Module &M, const StringSet<> &Wrap) {
  auto rename = [&](GlobalValue *Old, StringRef NewName) {
    if (!Old || !Old->isDeclaration())
      return;
    GlobalValue *Existing = M.getNamedValue(NewName);
    if (Existing && Existing != Old) {
      Old->replaceAllUsesWith(Existing);
      Old->eraseFromParent();
    } else {
      Old->setName(NewName);
    }
  };
  for (const auto &E : Wrap) {
    StringRef S = E.getKey();
    std::string Real = ("__real_" + S).str(), Wrapped = ("__wrap_" + S).str();
    // `__real_sym` first: it must become `sym` before `sym` becomes `__wrap_sym` (a module that uses both).
    GlobalValue *R = M.getNamedValue(Real);
    GlobalValue *Orig = M.getNamedValue(S);
    if (Orig && Orig->isDeclaration())
      rename(Orig, Wrapped);
    if (R)
      rename(R, S);
  }
}

bool isExcludedLib(const cbc::CBCLinkRequest &R, StringRef Archive) {
  if (Archive.empty())
    return false;
  for (StringRef L : R.excludeLibs)
    if (L == "ALL" || L == sys::path::filename(Archive))
      return true;
  return false;
}
} // namespace

// Experiment knobs of the whole-program pipeline (agents/39, -mllvm); the default is the shipped pipeline.
static llvm::cl::opt<std::string> CbcSaveModule(
    "cbc-save-module", llvm::cl::Hidden,
    llvm::cl::desc("Write the merged module, after the link's optimization pipeline and before CBC code generation, "
                   "as textual IR to this file"));
static cl::opt<bool> CbcMergeFunctions("cbc-merge-functions", cl::Hidden, cl::init(false),
                                       cl::desc("Run LLVM MergeFunctions in the whole-program pipeline"));
static cl::opt<unsigned> CbcOptLevel("cbc-opt-level", cl::Hidden, cl::init(2),
                                     cl::desc("Optimization level of the whole-program pipeline (1, 2 or 3)"));

bool cbc::linkToMemory(const CBCLinkRequest &request, CBCLinkResult &out) {
  out = CBCLinkResult();
  out.wrap = request.wrap;
  out.hostBuiltins = request.hostBuiltins.str();
  out.versionScript = request.deferredVersionScript;
  out.deferredArgs.assign(request.deferredArgs.begin(), request.deferredArgs.end());
  out.printDeferredLink = request.printDeferredLink;
  out.exportDynamic = request.exportDynamic;
  for (StringRef D : request.aotDeps)
    out.aotDeps.push_back(D.str());
  for (StringRef P : request.aotDepPaths)
    out.aotDepPaths.push_back(P.str());

  if (request.wholeModules.empty()) {
    error("no bitcode input");
    return false;
  }

  std::unique_ptr<CBCModeList> ModeList;
  if (!request.modeLists.empty()) {
    std::vector<std::string> Paths;
    for (StringRef P : request.modeLists)
      Paths.push_back(P.str());
    std::string ListErr;
    ModeList = CBCModeList::create(Paths, *vfs::getRealFileSystem(), ListErr);
    if (!ModeList) {
      error("cannot read --cbc-mode-list: " + ListErr);
      return false;
    }
  }

  LLVMContext Ctx;
  SMDiagnostic Err;
  auto Composite = std::make_unique<Module>("lld-cbc", Ctx);
  Linker L(*Composite);

  Triple ExpectedTriple = request.triple;
  bool SawCBC = false;
  StringSet<> WrapSet;
  for (StringRef W : request.wrapNames)
    WrapSet.insert(W);
  size_t WholeIdx = 0;
  for (MemoryBufferRef MB : request.wholeModules) {
    StringRef FromArchive = WholeIdx < request.wholeModuleArchives.size() ? request.wholeModuleArchives[WholeIdx] : StringRef();
    ++WholeIdx;
    std::unique_ptr<Module> M = parseIR(MB, Err, Ctx);
    if (!M) {
      Err.print("ld.lld", errs());
      error("failed to parse bitcode '" + MB.getBufferIdentifier() + "'");
      return false;
    }
    if (!checkCBCModuleFlag(*M, MB.getBufferIdentifier()))
      return false;
    if (ModeList)
      cbc::applyModeList(*M, *ModeList);
    if (isExcludedLib(request, FromArchive))
      hideDefinitions(*M);
    applyWrap(*M, WrapSet);
    SawCBC = true;
    Triple MT(M->getTargetTriple());
    if (ExpectedTriple.getTriple().empty())
      ExpectedTriple = MT;
    else if (MT != ExpectedTriple) {
      error("bitcode triple mismatch: '" + MB.getBufferIdentifier() + "' is " +
            MT.str() + ", expected " + ExpectedTriple.str());
      return false;
    }
    if (L.linkInModule(std::move(M))) {
      error("failed to link bitcode '" + MB.getBufferIdentifier() + "'");
      return false;
    }
  }
  if (ExpectedTriple.getTriple().empty())
    ExpectedTriple = request.triple;
  // Seed the composite so an empty-dest IRMover path cannot drop the flag.
  if (SawCBC && !Composite->getModuleFlag(CBCModuleFlagKey))
    Composite->addModuleFlag(Module::Error, CBCModuleFlagKey, uint32_t(1));

  // Lazy bitcode archives: cbc-ld 64-round loop (not ELF lazy BitcodeFile).
  std::set<std::pair<std::string, uint64_t>> Extracted;
  for (int Round = 0; Round < 64; ++Round) {
    // Use owned strings: linkInModule can erase declarations and invalidate
    // StringRefs into the composite module. Treat available_externally as still
    // needing a real archive definition (isDeclarationForLinker).
    std::vector<std::string> UndefStorage;
    for (Function &F : *Composite)
      if (F.isDeclarationForLinker() && !F.use_empty() && !F.isIntrinsic())
        UndefStorage.emplace_back(F.getName().str());
    for (GlobalVariable &GV : Composite->globals())
      if (GV.isDeclarationForLinker() && !GV.use_empty())
        UndefStorage.emplace_back(GV.getName().str());
    DenseSet<StringRef> Undef;
    for (const std::string &Name : UndefStorage)
      Undef.insert(Name);
    bool Progress = false;
    for (StringRef Path : request.lazyArchives) {
      ErrorOr<std::unique_ptr<MemoryBuffer>> Buf = MemoryBuffer::getFile(Path);
      if (!Buf) {
        error("cannot read " + Path);
        return false;
      }
      Expected<std::unique_ptr<object::Archive>> Arch =
          object::Archive::create(Buf.get()->getMemBufferRef());
      if (!Arch) {
        error("not an archive: " + Path);
        consumeError(Arch.takeError());
        return false;
      }
      std::vector<std::pair<uint64_t, std::string>> Needed;
      for (object::Archive::Symbol Sym : (*Arch)->symbols()) {
        StringRef Name = Sym.getName();
        if (!Undef.contains(Name))
          continue;
        Expected<object::Archive::Child> Child = Sym.getMember();
        if (!Child) {
          consumeError(Child.takeError());
          continue;
        }
        Expected<uint64_t> Off = Child->getChildOffset();
        if (!Off) {
          consumeError(Off.takeError());
          continue;
        }
        if (Extracted.count({Path.str(), *Off}))
          continue;
        Needed.push_back({*Off, Name.str()});
      }
      for (const auto &Item : Needed) {
        Expected<std::optional<object::Archive::Child>> ChildOrErr =
            (*Arch)->findSym(Item.second);
        if (!ChildOrErr || !*ChildOrErr) {
          if (!ChildOrErr)
            consumeError(ChildOrErr.takeError());
          continue;
        }
        if (!Extracted.insert({Path.str(), Item.first}).second)
          continue;
        Expected<StringRef> Member = (*ChildOrErr)->getBuffer();
        if (!Member) {
          error("bad archive member in " + Path);
          consumeError(Member.takeError());
          return false;
        }
        std::unique_ptr<Module> M =
            parseIR(MemoryBufferRef(*Member, Item.second), Err, Ctx);
        if (!M) {
          Err.print("ld.lld", errs());
          error("failed to parse archive member defining " + Item.second);
          return false;
        }
        if (!checkCBCModuleFlag(*M, Path.str() + "(" + Item.second + ")"))
          return false;
        if (ModeList)
          cbc::applyModeList(*M, *ModeList);
        if (isExcludedLib(request, Path))
          hideDefinitions(*M);
        applyWrap(*M, WrapSet);
        if (L.linkInModule(std::move(M))) {
          error("failed to link member of " + Path + " defining " +
                Item.second);
          return false;
        }
        Progress = true;
      }
    }
    if (!Progress)
      break;
    if (Round == 63) {
      error("archive extraction did not converge");
      return false;
    }
  }

  // -u: a root of the image. It is forwarded to the deferred link only when no CBC code defines it (agents/24 §5.5.6);
  // a symbol the image defines would be undefined in the native link.
  for (StringRef R : request.gcRoots) {
    GlobalValue *GV = Composite->getNamedValue(R);
    if (!GV || GV->isDeclaration())
      out.forwardUndefined.push_back(R.str());
  }
  // --defsym cannot alias a bytecode function: native references would bind to the stub, CBC calls to the original.
  for (StringRef D : request.defsyms) {
    auto [L, Rhs] = D.split('=');
    for (StringRef Sym : {L, Rhs}) {
      GlobalValue *GV = Composite->getNamedValue(Sym.trim());
      if (GV && !GV->isDeclaration()) {
        error("CBC: --defsym=" + D + " names '" + Sym.trim() + "', which is defined by CBC code");
        return false;
      }
    }
  }

  // --version-script: a definition the script makes local is hidden, so the wrap neither exports it nor lets a
  // system library bind to it. The answer is lld's own (agents/24 §6).
  if (request.isLocalByVersionScript)
    for (GlobalValue &GV : Composite->global_values()) {
      if (GV.isDeclaration() || GV.getVisibility() != GlobalValue::DefaultVisibility || GV.hasLocalLinkage())
        continue;
      StringRef N = GV.getName();
      if (N.starts_with("__cbc") || N.starts_with("llvm."))
        continue;
      if (request.isLocalByVersionScript(N))
        GV.setVisibility(GlobalValue::HiddenVisibility);
    }

  // A CBC image has no sections: code that enumerates one with __start_<name> / __stop_<name> (the linker defines
  // them in a native link) would find nothing. Say so at link time instead of failing at run time.
  for (GlobalVariable &GV : Composite->globals())
    if (GV.isDeclaration() && !GV.use_empty() &&
        (GV.getName().starts_with("__start_") || GV.getName().starts_with("__stop_")))
      warn("CBC: '" + GV.getName() + "' enumerates a section, but a CBC image has no sections, so the symbol is not "
           "defined [-Wcbc-section-ignored]");

  // --gc-sections (agents/24 §7). After the version script has hidden what it makes local (those definitions are no
  // longer roots), and before the native C++ check, so that a declaration only dead code used is not an error.
  // What native inputs reference (roots of both the elimination and the internalization) and define (a native
  // definition replaces a weak or linkonce one of the same name, analyzeNativeInputs R5).
  StringSet<> NativeUndefs, NativeDefs;
  if ((request.gcSections || request.internalize) &&
      !cbc::collectNativeUndefs(*Composite, request.nativeInputs, WrapSet, NativeUndefs, &NativeDefs))
    return false;
  if (request.gcSections) {
    StringSet<> Roots;
    for (StringRef R : request.gcRoots)
      Roots.insert(R);
    for (const auto &U : NativeUndefs)
      Roots.insert(U.getKey());
    std::vector<std::string> Removed;
    cbc::gcComposite(*Composite, ExpectedTriple, Roots, request.isDynamicListed, Removed);
    if (!request.printGcSections.empty()) {
      std::error_code GEC;
      raw_fd_ostream GOS(request.printGcSections, GEC, sys::fs::OF_Text);
      if (GEC)
        error("cannot write " + request.printGcSections + ": " + GEC.message());
      else
        for (const std::string &N : Removed)
          GOS << "removing unused definition " << N << "\n";
    }
  }

  if (request.internalize) {
    // As in a LTO link, a hidden definition that nothing outside the whole-program optimization names can be
    // internal: the optimizer then inlines the last call and deletes the out-of-line copy (agents/39 section 3).
    // The names below stay external. Names are matched after --wrap has renamed the references.
    StringSet<> Keep;
    for (StringRef R : request.gcRoots)
      Keep.insert(R);
    for (StringRef R : request.internalizePreserve)
      Keep.insert(R);
    for (const auto &U : NativeUndefs)
      Keep.insert(U.getKey());
    for (const auto &D : NativeDefs)
      Keep.insert(D.getKey());
    // llvm.used: kept alive on purpose, and by a name the program may look up. Aliases and ifuncs name a definition
    // that stays reachable under another name.
    SmallPtrSet<const GlobalValue *, 16> KeepGV;
    SmallVector<GlobalValue *, 16> Used;
    collectUsedGlobalVariables(*Composite, Used, /*CompilerUsed=*/false);
    collectUsedGlobalVariables(*Composite, Used, /*CompilerUsed=*/true);
    for (GlobalValue *GV : Used)
      KeepGV.insert(GV->getAliaseeObject());
    for (GlobalAlias &A : Composite->aliases())
      if (!A.hasLocalLinkage())
        KeepGV.insert(A.getAliaseeObject());
    for (GlobalIFunc &I : Composite->ifuncs())
      KeepGV.insert(I.getResolverFunction());
    unsigned NInt = 0;
    for (Function &F : *Composite) {
      if (F.isDeclaration() || F.hasLocalLinkage() || F.getVisibility() != GlobalValue::HiddenVisibility)
        continue;
      StringRef N = F.getName();
      if (N.starts_with("__cbc") || N.starts_with("llvm.") || N == "main" || Keep.contains(N) || KeepGV.contains(&F) ||
          F.hasFnAttribute("cbc-mode") || F.hasSection() || (F.isInterposable() && !F.hasLinkOnceODRLinkage()))
        continue;
      if (request.isDynamicListed && request.isDynamicListed(N))
        continue;
      F.setComdat(nullptr);
      F.setLinkage(GlobalValue::InternalLinkage);
      F.setVisibility(GlobalValue::DefaultVisibility);
      ++NInt;
    }
    if (errorHandler().verbose)
      message("cbc: internalized " + Twine(NInt) + " functions");
  }

  // A CBC definition is bound symbolically: it cannot be interposed even when --dynamic-list lists it (agents/24 §5.5.3).
  if (request.bsymbolic && request.isDynamicListed)
    for (GlobalValue &GV : Composite->global_values())
      if (!GV.isDeclaration() && !GV.hasLocalLinkage() && GV.getVisibility() == GlobalValue::DefaultVisibility &&
          !GV.getName().starts_with("llvm.") && request.isDynamicListed(GV.getName()))
        warn("CBC: '" + demangle(GV.getName().str()) +
             "' is listed in --dynamic-list but a CBC definition is always bound symbolically; it cannot be interposed");

  // Report every native C++ symbol, not just the first: a port has to see the whole list.
  bool HasNativeCxx = false;
  for (GlobalValue &GV : Composite->global_values()) {
    if (!GV.isDeclaration() || GV.use_empty())
      continue;
    if (GV.getName().starts_with("_Z")) {
      error("native C++ symbol '" + GV.getName() +
            "' is not supported on CBC");
      HasNativeCxx = true;
    }
  }
  if (HasNativeCxx)
    return false;

  // Level 2 (agents/31): decide which functions CBC cannot represent and make
  // them native. What stays bytecode and still contains such a construct after
  // optimization (explicit 'bytecode', 'main', or --cbc-fallback=error) is
  // rejected by CBCRejectUnsupportedIR with the construct named.
  {
    if (!request.fallbackError)
      cbcClassifyModule(*Composite);
  }

  // Level 1 (agents/31): split off the natively compiled functions before any
  // optimization, so nothing is inlined across the boundary.
  {
    cbc::PartitionOptions PO;
    PO.cloneInternal = request.nativeCloneInternal;
    PO.print = request.printPartition;
    PO.warnHot = request.warnNativeHot;
    PO.remarks = request.nativeRemarks;
    std::unique_ptr<Module> NativeMod;
    if (!cbc::partitionComposite(*Composite, NativeMod, PO))
      return false;
    if (NativeMod) {
      SmallVector<char, 0> Obj;
      if (!request.saveNative.empty()) {
        std::error_code SEC;
        raw_fd_ostream LL((request.saveNative + ".ll").str(), SEC, sys::fs::OF_Text);
        if (!SEC)
          NativeMod->print(LL, nullptr);
      }
      if (!cbc::compileNativeModule(*NativeMod, ExpectedTriple, Obj))
        return false;
      // Whatever the native part defines and CBC code declares (module-level assembly defines names no function of
      // the partition carries) is reached through the native table too (agents/24 §5.5.4).
      if (Expected<std::unique_ptr<object::ObjectFile>> NO = object::ObjectFile::createObjectFile(
              MemoryBufferRef(StringRef(Obj.data(), Obj.size()), "cbc-native"))) {
        for (const object::SymbolRef &S : (*NO)->symbols()) {
          Expected<uint32_t> Fl = S.getFlags();
          Expected<StringRef> Nm = S.getName();
          if (!Fl || !Nm) {
            consumeError(Fl.takeError());
            consumeError(Nm.takeError());
            continue;
          }
          if ((*Fl & object::SymbolRef::SF_Global) && !(*Fl & object::SymbolRef::SF_Undefined) && !Nm->empty())
            out.nativeSymbols.push_back(Nm->str());
        }
      } else {
        consumeError(NO.takeError());
      }
      if (!request.saveNative.empty()) {
        std::error_code SEC;
        raw_fd_ostream OO((request.saveNative + ".o").str(), SEC, sys::fs::OF_None);
        if (!SEC)
          OO.write(Obj.data(), Obj.size());
      }
      SmallString<256> Tmp;
      int FD = -1;
      if (std::error_code EC =
              sys::fs::createTemporaryFile("cbc-native", "o", FD, Tmp)) {
        error("CBC: cannot create temp object: " + EC.message());
        return false;
      }
      raw_fd_ostream FOS(FD, /*shouldClose=*/true);
      FOS.write(Obj.data(), Obj.size());
      FOS.close();
      out.generatedObjects.push_back(std::string(Tmp));
    }
  }

  if (!cbc::analyzeNativeInputs(*Composite, request.nativeInputs,
                                ExpectedTriple, out, WrapSet))
    return false;
  // An input without BTI marking leaves the product unmarked unless -z force-bti is given (agents/25 T1).
  out.stubsNeedBti = !out.unmarkedBTI || request.forceBti;

  // --no-undefined / -z defs: what CBC code uses and nothing defines (the engine would look it up at run time).
  if (request.isKnownExternal) {
    StringSet<> Native;
    for (const std::string &N : out.nativeSymbols)
      Native.insert(N);
    bool Failed = false;
    for (GlobalValue &GV : Composite->global_values()) {
      if (!GV.isDeclaration() || GV.use_empty() || GV.hasExternalWeakLinkage())
        continue;
      StringRef N = GV.getName();
      if (N.starts_with("llvm.") || N.starts_with("__cbc") || Native.contains(N) || request.isKnownExternal(N))
        continue;
      if (auto *F = dyn_cast<Function>(&GV)) {
        if (F->isIntrinsic() || F->hasFnAttribute("cbc-native-slot"))
          continue;
      } else if (auto *V = dyn_cast<GlobalVariable>(&GV)) {
        if (V->hasAttribute("cbc-native-slot"))
          continue;
      }
      std::string Msg = "CBC: undefined symbol: " + demangle(N.str());
      if (request.undefinedIsWarning)
        warn(Msg);
      else {
        error(Msg);
        Failed = true;
      }
    }
    if (Failed)
      return false;
  }

  Composite->setTargetTriple(ExpectedTriple);
  if (SawCBC && !Composite->getModuleFlag(CBCModuleFlagKey))
    Composite->addModuleFlag(Module::Error, CBCModuleFlagKey, uint32_t(1));
  Composite->addModuleFlag(Module::Warning, "cbc-whole-program", uint32_t(1));
  // All clang/lld CBC products are wrap (DSO or host PIE). N2C stubs make
  // CBC callbacks legal for qsort/pthread_create/etc.
  Composite->addModuleFlag(Module::Warning, "cbc-wrap", uint32_t(1));
  if (request.shortNames)
    Composite->addModuleFlag(Module::Warning, "cbc-short-names", uint32_t(1));
  if (request.icf)
    Composite->addModuleFlag(Module::Warning, "cbc-icf", uint32_t(1));
  if (!request.aotDeps.empty()) {
    std::string Deps = request.aotDeps[0].str();
    for (size_t I = 1; I < request.aotDeps.size(); ++I) {
      Deps += ':';
      Deps += request.aotDeps[I];
    }
    Composite->getOrInsertNamedMetadata("cbc.aotDeps")
        ->addOperand(MDNode::get(Ctx, MDString::get(Ctx, Deps)));
  }

  // crt is compiled as C, so clang marks it nounwind. C++ throw must stay
  // may-unwind or the optimizer deletes the landing pad.
  for (const char *Name : {"__cbc_raise", "__cbc_nullcheck",
                           "_Unwind_RaiseException", "_Unwind_Resume",
                           "_Unwind_Resume_or_Rethrow"}) {
    Function *F = Composite->getFunction(Name);
    if (!F)
      continue;
    F->removeFnAttr(Attribute::NoUnwind);
    for (User *U : F->users())
      if (auto *CB = dyn_cast<CallBase>(U))
        CB->removeFnAttr(Attribute::NoUnwind);
  }

  // Construct CBC TM before O2 so TargetIRAnalysis uses CBC TTI (no vector
  // registers), not the default TTI that claims 8 vector regs.
  const Target *T = findCBCTarget();
  if (!T) {
    error("CBC target is not registered");
    return false;
  }
  TargetOptions Options;
  // thread_local variables are lowered to __emutls_get_address calls (compiler-rt, linked as CBC): a CBC image has no
  // native TLS segment.
  Options.EmulatedTLS = true;
  auto TM = std::unique_ptr<TargetMachine>(T->createTargetMachine(
      ExpectedTriple, "", "", Options, Reloc::Static, CodeModel::Small,
      CodeGenOptLevel::Default));
  if (!TM) {
    error("cannot create CBC target machine");
    return false;
  }
  Composite->setDataLayout(TM->createDataLayout());

  LoopAnalysisManager LAM;
  FunctionAnalysisManager FAM;
  CGSCCAnalysisManager CGAM;
  ModuleAnalysisManager MAM;
  PipelineTuningOptions PTO;
  PTO.MergeFunctions = CbcMergeFunctions;
  PassBuilder PB(TM.get(), PTO);
  PB.registerModuleAnalyses(MAM);
  PB.registerCGSCCAnalyses(CGAM);
  PB.registerFunctionAnalyses(FAM);
  PB.registerLoopAnalyses(LAM);
  PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);
  ModulePassManager MPM =
      PB.buildPerModuleDefaultPipeline(CbcOptLevel == 1   ? OptimizationLevel::O1
                                       : CbcOptLevel == 3 ? OptimizationLevel::O3
                                                          : OptimizationLevel::O2);
  MPM.run(*Composite, MAM);
  if (!CbcSaveModule.empty()) {
    std::error_code EC;
    raw_fd_ostream ModuleOut(CbcSaveModule, EC, sys::fs::OF_Text);
    if (EC)
      error("cannot open " + Twine(CbcSaveModule) + ": " + EC.message());
    else
      Composite->print(ModuleOut, nullptr);
  }

  // (Native symbols that no CBC code references any more after O2 need no pruning: the table lists only used ones,
  // CBCNativeTable.)

  // agents/30: every declaration the link resolved against a native part of the product (native inputs, the
  // partition's generated natives and shared-variable slots) is reached through the host's native table. The backend
  // numbers the ones that are still used (CBCNativeTable).
  {
    auto Mark = [](GlobalValue *GV) {
      if (!GV || !GV->isDeclaration())
        return;
      if (auto *F = dyn_cast<Function>(GV))
        F->addFnAttr("cbc-native-slot");
      else if (auto *V = dyn_cast<GlobalVariable>(GV))
        V->addAttribute("cbc-native-slot");
    };
    for (const std::string &Name : out.nativeSymbols)
      Mark(Composite->getNamedValue(Name));
    for (GlobalValue &GV : Composite->global_values())
      if (GV.getName().starts_with("__cbc_nat.") ||
          GV.getName().starts_with("__cbc_shared."))
        Mark(&GV);
  }

  // N2C stubs make CBC callbacks legal for qsort/pthread_create/etc. Keep
  // rejecting pthread_atfork (fork, not attach) and the existing
  // signal/sigaction async crt guard.
  bool Failed = false;
  for (Function &F : *Composite) {
    if (!F.isDeclaration() || F.use_empty())
      continue;
    if (F.getName() == "pthread_atfork") {
      error("'pthread_atfork' is not supported on CBC: fork handlers are "
            "not N2C-attached");
      Failed = true;
    }
  }
  if (Failed)
    return false;

  // Before codegen: SynthesizeEntry (in the emit pipeline) renames main→__cbc_main.
  if (Function *Main = Composite->getFunction("main"))
    out.hasMain = !Main->isDeclaration();
  else if (Function *Renamed = Composite->getFunction("__cbc_main"))
    out.hasMain = !Renamed->isDeclaration();

  SmallVector<char, 0> Buf;
  raw_svector_ostream OS(Buf);
  legacy::PassManager CodeGen;
  if (TM->addPassesToEmitFile(CodeGen, OS, nullptr,
                              CodeGenFileType::ObjectFile)) {
    error("CBC target cannot emit an object file");
    return false;
  }
  CodeGen.run(*Composite);
  if (errorCount())
    return false;

  out.bytes = std::move(Buf);
  out.triple = ExpectedTriple;

  // Every export gets a trampoline (index 0 == __cbc_lib_start). The universal C2I entry passes all argument
  // registers and the caller's stack arguments through, so varargs and large signatures need no special case.
  SmallVector<llvm::CBCExport, 0> CodegenExports =
      CBCTakeExportsFromTargetMachine(*TM);
  out.exports.clear();
  for (const llvm::CBCExport &E : CodegenExports) {
    cbc::CBCExport OutE;
    OutE.name = E.Name;
    OutE.imageName = E.ImageName.empty() ? E.Name : E.ImageName;
    OutE.offset = E.Offset;
    OutE.defaultVis = E.DefaultVis;
    OutE.addressTaken = E.AddressTaken;
    out.exports.push_back(std::move(OutE));
  }
  {
    CBCImageMap M = CBCTakeMapFromTargetMachine(*TM);
    out.map.fileBytes = M.FileBytes;
    out.map.dataImageBytes = M.DataImageBytes;
    out.map.natives = M.Natives;
    for (auto &P : M.Methods)
      out.map.methods.emplace_back(P.first, P.second);
    out.map.imageNames.assign(M.ImageNames.begin(), M.ImageNames.end());
    out.map.foldedMethods = M.FoldedMethods;
    out.map.foldedBytes = M.FoldedBytes;
  }
  out.natives.clear();
  if (NamedMDNode *Nat = Composite->getNamedMetadata("cbc.natives"))
    for (MDNode *Node : Nat->operands())
      if (Node->getNumOperands())
        if (auto *S = dyn_cast<MDString>(Node->getOperand(0)))
          out.natives.push_back(S->getString().str());
  if (out.exports.empty() || out.exports[0].name != "__cbc_lib_start") {
    error("CBC wrap requires __cbc_lib_start as export index 0");
    return false;
  }
  return errorCount() == 0;
}
