//===- CBCNative.cpp - Native (host ELF) inputs of a CBC link -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Symbol flow between the CBC composite module and host ELF objects/archives
// (agents/30 §4, rules R1-R8). Uses llvm::object only; native inputs never
// enter lld's ELF symbol table.
//
//===----------------------------------------------------------------------===//

#include "CBCNative.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Module.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

using namespace llvm;
using namespace lld;

namespace {

struct NativeDef {
  uint8_t visibility = ELF::STV_DEFAULT;
  uint8_t type = ELF::STT_NOTYPE;
  bool weak = false;
};

struct NativeMember {
  std::string name; // "x.o" or "libx.a(member.o)"
  std::unique_ptr<object::ObjectFile> obj;
  StringMap<NativeDef> defs;
  StringSet<> undefs;
  bool hasInitArray = false;
  bool hasBTI = false;
  bool lazy = false;
  bool extracted = false;
};

// GNU property note: GNU_PROPERTY_AARCH64_FEATURE_1_AND (0xc0000000), bit 0 is
// BTI.
bool noteHasBTI(StringRef Data) {
  auto U32 = [&](size_t Off) {
    return support::endian::read32le(Data.data() + Off);
  };
  size_t Off = 0;
  while (Off + 16 <= Data.size()) {
    uint32_t NameSz = U32(Off), DescSz = U32(Off + 4), Type = U32(Off + 8);
    size_t Desc = Off + 12 + alignTo(NameSz, 4);
    size_t End = Desc + alignTo(DescSz, 8);
    if (End > Data.size() || Type != 5 /*NT_GNU_PROPERTY_TYPE_0*/)
      return false;
    for (size_t P = Desc; P + 8 <= Desc + DescSz;) {
      uint32_t PType = U32(P), PSize = U32(P + 4);
      if (PType == 0xc0000000u && PSize >= 4 && P + 12 <= Data.size())
        return U32(P + 8) & 1;
      P += 8 + alignTo(PSize, 8);
    }
    Off = End;
  }
  return false;
}

bool scanMember(NativeMember &M) {
  auto *ELFObj = dyn_cast<object::ELFObjectFileBase>(M.obj.get());
  if (!ELFObj) {
    error("CBC: native input '" + M.name + "' is not an ELF object");
    return false;
  }
  for (const object::ELFSymbolRef Sym : ELFObj->symbols()) {
    Expected<StringRef> Name = Sym.getName();
    if (!Name) {
      consumeError(Name.takeError());
      continue;
    }
    if (Name->empty())
      continue;
    Expected<uint32_t> Flags = Sym.getFlags();
    if (!Flags) {
      consumeError(Flags.takeError());
      continue;
    }
    if (!(*Flags & object::SymbolRef::SF_Global) &&
        !(*Flags & object::SymbolRef::SF_Weak))
      continue;
    if (*Flags & object::SymbolRef::SF_Undefined) {
      M.undefs.insert(*Name);
      continue;
    }
    if (*Flags & (object::SymbolRef::SF_Common))
      continue;
    NativeDef D;
    D.visibility = Sym.getOther() & 3;
    D.type = Sym.getELFType();
    D.weak = *Flags & object::SymbolRef::SF_Weak;
    M.defs[*Name] = D;
  }
  for (const object::SectionRef Sec : ELFObj->sections()) {
    Expected<StringRef> SName = Sec.getName();
    if (!SName) {
      consumeError(SName.takeError());
      continue;
    }
    if (SName->starts_with(".init_array") || SName->starts_with(".ctors"))
      M.hasInitArray = true;
    if (*SName == ".note.gnu.property") {
      Expected<StringRef> Data = Sec.getContents();
      if (Data)
        M.hasBTI = noteHasBTI(*Data);
      else
        consumeError(Data.takeError());
    }
  }
  return true;
}

/// Reads every object and archive member of \p Inputs and scans its symbols.
bool loadNativeMembers(ArrayRef<cbc::CBCNativeInput> Inputs,
                       std::vector<std::unique_ptr<NativeMember>> &Members) {
  for (const cbc::CBCNativeInput &In : Inputs) {
    if (In.kind == cbc::CBCNativeInput::Object) {
      auto M = std::make_unique<NativeMember>();
      M->name = In.path;
      Expected<std::unique_ptr<object::ObjectFile>> O =
          object::ObjectFile::createObjectFile(In.mb);
      if (!O) {
        error("CBC: cannot read native input '" + In.path +
              "': " + toString(O.takeError()));
        return false;
      }
      M->obj = std::move(*O);
      Members.push_back(std::move(M));
      continue;
    }
    Expected<std::unique_ptr<object::Archive>> Ar =
        object::Archive::create(In.mb);
    if (!Ar) {
      error("CBC: not an archive: '" + In.path +
            "': " + toString(Ar.takeError()));
      return false;
    }
    Error Err = Error::success();
    for (const object::Archive::Child &C : (*Ar)->children(Err)) {
      Expected<MemoryBufferRef> MB = C.getMemoryBufferRef();
      if (!MB) {
        consumeError(MB.takeError());
        continue;
      }
      Expected<std::unique_ptr<object::ObjectFile>> O =
          object::ObjectFile::createObjectFile(*MB);
      if (!O) {
        consumeError(O.takeError());
        continue;
      }
      auto M = std::make_unique<NativeMember>();
      M->name = In.path + "(" + MB->getBufferIdentifier().str() + ")";
      M->obj = std::move(*O);
      M->lazy = In.kind == cbc::CBCNativeInput::Archive;
      Members.push_back(std::move(M));
    }
    if (Err) {
      error("CBC: bad archive '" + In.path + "': " + toString(std::move(Err)));
      return false;
    }
  }
  for (auto &M : Members)
    if (!scanMember(*M))
      return false;
  return true;
}

/// --wrap: what the native objects really reference (agents/24 §5.6). An undefined `sym` is `__wrap_sym`, an undefined
/// `__real_sym` is `sym`.
void applyWrapToUndefs(std::vector<std::unique_ptr<NativeMember>> &Members, const StringSet<> &Wrap) {
  if (Wrap.empty())
    return;
  for (auto &M : Members) {
    StringSet<> New;
    for (auto &U : M->undefs) {
      StringRef N = U.getKey();
      if (Wrap.contains(N))
        New.insert(("__wrap_" + N).str());
      else if (N.starts_with("__real_") && Wrap.contains(N.drop_front(7)))
        New.insert(N.drop_front(7));
      else
        New.insert(N);
    }
    M->undefs = std::move(New);
  }
}

} // namespace

bool cbc::analyzeNativeInputs(Module &Composite,
                              ArrayRef<CBCNativeInput> Inputs,
                              const Triple &T, CBCLinkResult &Out,
                              const StringSet<> &Wrap) {
  if (Inputs.empty())
    return true;

  // Forwarded argv, original order.
  for (const CBCNativeInput &In : Inputs) {
    if (In.kind == CBCNativeInput::WholeArchive)
      Out.nativeForward.push_back("--whole-archive");
    Out.nativeForward.push_back(In.path);
    if (In.kind == CBCNativeInput::WholeArchive)
      Out.nativeForward.push_back("--no-whole-archive");
  }

  std::vector<std::unique_ptr<NativeMember>> Members;
  if (!loadNativeMembers(Inputs, Members))
    return false;
  applyWrapToUndefs(Members, Wrap);

  // Composite view.
  StringMap<GlobalValue *> CbcDefs;
  StringSet<> CbcUsedDecls;
  for (GlobalValue &GV : Composite.global_values()) {
    if (GV.getName().empty() || GV.getName().starts_with("llvm."))
      continue;
    if (GV.isDeclaration()) {
      if (!GV.use_empty())
        CbcUsedDecls.insert(GV.getName());
    } else if (!GV.hasLocalLinkage()) {
      CbcDefs[GV.getName()] = &GV;
    }
  }

  // Closure: eager members, then lazy members that define something needed.
  StringSet<> Needed;
  for (auto &E : CbcUsedDecls)
    Needed.insert(E.getKey());
  for (auto &M : Members)
    if (!M->lazy) {
      M->extracted = true;
      for (auto &U : M->undefs)
        Needed.insert(U.getKey());
    }
  for (bool Progress = true; Progress;) {
    Progress = false;
    for (auto &M : Members) {
      if (M->extracted)
        continue;
      bool Hit = false;
      for (auto &D : M->defs)
        if (Needed.contains(D.getKey())) {
          Hit = true;
          break;
        }
      if (!Hit)
        continue;
      M->extracted = true;
      Progress = true;
      for (auto &U : M->undefs)
        Needed.insert(U.getKey());
    }
  }

  bool Ok = true;
  StringMap<NativeMember *> NativeDefs; // symbol -> first definer
  for (auto &M : Members) {
    if (!M->extracted)
      continue;
    for (auto &D : M->defs) {
      StringRef Name = D.getKey();
      const NativeDef &Def = D.getValue();
      auto It = NativeDefs.find(Name);
      if (It == NativeDefs.end() || (It->second->defs[Name].weak && !Def.weak))
        NativeDefs[Name] = M.get();
      // R5.
      auto C = CbcDefs.find(Name);
      if (C == CbcDefs.end())
        continue;
      GlobalValue *GV = C->second;
      if (Def.weak)
        continue; // CBC wins silently.
      if (Name == "main") {
        error("CBC: a native 'main' ('" + M->name +
              "') is not supported; CBC provides main via libcbc-main");
        Ok = false;
      } else if (GV->isWeakForLinker()) {
        // Weak CBC definition loses to the native one.
        if (auto *F = dyn_cast<Function>(GV)) {
          F->deleteBody();
          F->setLinkage(GlobalValue::ExternalLinkage);
        } else if (auto *V = dyn_cast<GlobalVariable>(GV)) {
          V->setInitializer(nullptr);
          V->setLinkage(GlobalValue::ExternalLinkage);
        } else {
          continue;
        }
        CbcUsedDecls.insert(Name);
        CbcDefs.erase(C);
      } else {
        error("CBC: '" + Name + "' is defined both as CBC code and in native "
              "input " + M->name);
        Ok = false;
      }
    }
  }

  // R1/R6/R7: CBC references a native definition.
  for (auto &E : CbcUsedDecls) {
    StringRef Name = E.getKey();
    auto It = NativeDefs.find(Name);
    if (It == NativeDefs.end())
      continue;
    const NativeDef &D = It->second->defs[Name];
    if (D.type == ELF::STT_TLS) {
      error("CBC: native thread-local '" + Name + "' (" + It->second->name +
            ") cannot be used from CBC code: CBC TLS is emulated");
      Ok = false;
      continue;
    }
    if (D.type == ELF::STT_GNU_IFUNC && T.isAndroid()) {
      error("CBC: native ifunc '" + Name + "' (" + It->second->name +
            ") is not supported on Android");
      Ok = false;
      continue;
    }
    // Any visibility: the symbol is reached through the host's native table, not by name (agents/30), so a hidden
    // or internal-to-the-product symbol works. (.protected remains accepted; it is only needed for native code that
    // addresses the symbol pc-relatively in a shared object.)
    Out.nativeSymbols.push_back(Name.str());
  }

  // R2/R3: native code references a CBC definition.
  bool HasImports = false;
  StringSet<> Reported;
  for (auto &M : Members) {
    if (!M->extracted)
      continue;
    for (auto &U : M->undefs) {
      auto C = CbcDefs.find(U.getKey());
      if (C == CbcDefs.end())
        continue;
      GlobalValue *GV = C->second;
      if (auto *F = dyn_cast<Function>(GV)) {
        F->addFnAttr("cbc-export");
        HasImports = true;
      } else if (isa<GlobalVariable>(GV) || isa<GlobalAlias>(GV)) {
        if (Reported.insert(U.getKey()).second) {
          error("CBC: native object '" + M->name + "' references CBC data '" +
                U.getKey() + "'; CBC globals have no ELF address. Pass a "
                "pointer, or define '" + U.getKey() + "' on the native side.");
          Ok = false;
        }
      }
    }
  }
  // R8.
  if (HasImports)
    for (auto &M : Members)
      if (M->extracted && M->hasInitArray)
        warn("CBC: native constructor in '" + M->name +
             "' may run before the CBC image is loaded; give it "
             "init_priority > 65535");

  // BTI (AArch64): one unmarked input drops the whole product's marking.
  if (T.isAArch64())
    for (auto &M : Members)
      if (M->extracted && !M->hasBTI) {
        Out.unmarkedBTI = true;
        warn("CBC: native input '" + M->name +
             "' lacks BTI; the product will not be BTI-guarded (pass "
             "-Wl,-z,force-bti to force it)");
      }

  llvm::sort(Out.nativeSymbols);
  return Ok;
}

bool cbc::collectNativeUndefs(const Module &Composite,
                              ArrayRef<CBCNativeInput> Inputs,
                              const StringSet<> &Wrap, StringSet<> &Out, StringSet<> *Defs) {
  if (Inputs.empty())
    return true;
  std::vector<std::unique_ptr<NativeMember>> Members;
  if (!loadNativeMembers(Inputs, Members))
    return false;
  applyWrapToUndefs(Members, Wrap);
  // The same closure as analyzeNativeInputs, with what the composite declares today (a superset of what survives
  // the elimination, so the roots are too).
  StringSet<> Needed;
  for (const GlobalValue &GV : Composite.global_values())
    if (GV.isDeclaration() && !GV.use_empty())
      Needed.insert(GV.getName());
  for (auto &M : Members)
    if (!M->lazy) {
      M->extracted = true;
      for (auto &U : M->undefs)
        Needed.insert(U.getKey());
    }
  for (bool Progress = true; Progress;) {
    Progress = false;
    for (auto &M : Members) {
      if (M->extracted)
        continue;
      bool Hit = false;
      for (auto &D : M->defs)
        if (Needed.contains(D.getKey())) {
          Hit = true;
          break;
        }
      if (!Hit)
        continue;
      M->extracted = true;
      Progress = true;
      for (auto &U : M->undefs)
        Needed.insert(U.getKey());
    }
  }
  for (auto &M : Members)
    if (M->extracted) {
      for (auto &U : M->undefs)
        Out.insert(U.getKey());
      if (Defs)
        for (auto &D : M->defs)
          Defs->insert(D.getKey());
    }
  return true;
}
