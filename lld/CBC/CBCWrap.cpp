//===- CBCWrap.cpp --------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Host-triple wrap of a finished .cbc: blob + N2C stubs + either a DSO
// .init_array ctor or an explicit __cbc_embed_load for host PIE (libcbc-main).
// Native link is deferred until after the CBC CommonLinkerContext is destroyed
// (see lld/Common/DriverDispatcher.cpp).
//
//===----------------------------------------------------------------------===//

#include "lld/CBC/CBCLink.h"
#include "lld/Common/DeferredNativeLink.h"
#include "lld/Common/ErrorHandler.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"
#include <string>

using namespace llvm;
using namespace lld;

namespace {

Triple hostTripleFromCBC(const Triple &CBC) {
  if (CBC.getArch() != Triple::cbc) {
    if (CBC.getArch() == Triple::UnknownArch)
      return Triple(sys::getDefaultTargetTriple());
    return CBC;
  }
  // Rebuild a host triple from CBC subarch + remaining components.
  StringRef Arch =
      CBC.getSubArch() == Triple::CBCSubArch_aarch64 ? "aarch64" : "x86_64";
  return Triple(Arch, CBC.getVendorName(), CBC.getOSName(),
                CBC.getEnvironmentName());
}

bool isReplaceableNewDelete(StringRef Name) {
  // Itanium mangling of replaceable `operator new` / `operator delete`.
  return Name.starts_with("_Znw") || Name.starts_with("_Zna") ||
         Name.starts_with("_Zdl") || Name.starts_with("_Zda");
}

bool isItaniumExceptionAbi(StringRef Name) {
  // Keep the exit-handler family visible: CBC crt owns atexit/__cxa_atexit.
  // __cxa_thread_atexit (libc++abi's, defined in the CBC image for its thread_local destructors) is NOT in this list:
  // exported by default it would interpose the host's and be called by host code with host dso handles.
  if (Name == "__cxa_atexit" || Name == "__cxa_finalize" ||
      Name == "__cxa_thread_atexit_impl")
    return false;
  return Name.starts_with("__cxa_") || Name == "__gxx_personality_v0" ||
         Name == "__gcc_personality_v0" || Name == "__dynamic_cast";
}

bool isStdExceptionRuntime(StringRef Name) {
  // libc++abi emits these with the same Itanium names as libstdc++.
  // Executable wrap uses -rdynamic, so default-vis N2C stubs interpose
  // host libstdc++ / libcangjie-runtime imports. That shows up as
  // ios_base::Init::~Init → ostream::flush → std::uncaught_exception →
  // CBC N2C stub → SEGV (near-null Load) during ELF fini.
  return Name == "_ZSt9terminatev" || Name == "_ZSt10unexpectedv" ||
         Name == "_ZSt18uncaught_exceptionv" ||
         Name == "_ZSt19uncaught_exceptionsv" ||
         Name == "_ZSt17current_exceptionv" ||
         Name == "_ZSt17rethrow_exceptionSt13exception_ptr" ||
         Name.starts_with("_ZSt13get_terminate") ||
         Name.starts_with("_ZSt13set_terminate") ||
         Name.starts_with("_ZSt14get_unexpected") ||
         Name.starts_with("_ZSt14set_unexpected") ||
         Name.starts_with("_ZSt15get_new_handler") ||
         Name.starts_with("_ZSt15set_new_handler") ||
         Name.starts_with("_ZSt17__throw_");
}

bool isHostAbiInterposer(StringRef Name) {
  // Default-vis N2C stubs are exported with -rdynamic and interpose the
  // same names in libcangjie-runtime / libstdc++ during ELF ctor/dtor.
  // __emutls_get_address: the image's own copy (compiler-rt) must not interpose the host's libgcc one.
  return isReplaceableNewDelete(Name) || isItaniumExceptionAbi(Name) ||
         isStdExceptionRuntime(Name) || Name == "__emutls_get_address";
}

bool isAlwaysHiddenExport(StringRef Name) {
  // __cbc_lib_start is deliberately not hidden: the application of a remote CBC finds it with dlsym(host).
  return Name == "main" || Name == "__cbc_main" || Name == "__cbc_entry" ||
         isHostAbiInterposer(Name);
}

/// ELF symbol for an N2C stub. Executable wrap must not define ELF `main`
/// (that comes from libcbc-main); keep bytecode method name `main` for
/// FindMain and use `__cbc_entry` as the stub symbol.
StringRef elfStubName(StringRef ExportName, bool ForExecutable) {
  if (ForExecutable && ExportName == "main")
    return "__cbc_entry";
  return ExportName;
}

/// FNV-1a over the ordered export names as the image holds them (agents/03), each followed by a NUL. Must match HashExports in the engine
/// (src/runtimesupport/impl/entrypoint.cpp).
uint64_t hashExports(ArrayRef<const cbc::CBCExport *> Exports) {
  uint64_t H = 0xcbf29ce484222325ull;
  for (const cbc::CBCExport *E : Exports) {
    for (unsigned char C : E->imageName)
      H = (H ^ C) * 0x100000001b3ull;
    H = (H ^ 0) * 0x100000001b3ull;
  }
  return H;
}

/// The same hash over the native symbol names (the engine's HashNames), in index order.
uint64_t hashNatives(ArrayRef<std::string> Names) {
  uint64_t H = 0xcbf29ce484222325ull;
  for (const std::string &N : Names) {
    for (unsigned char C : N)
      H = (H ^ C) * 0x100000001b3ull;
    H = (H ^ 0) * 0x100000001b3ull;
  }
  return H;
}

/// The trampoline table and the universal C2I stub (agents/c2_calls.md §6.3 of cbc-engine). Entry i is 16 bytes, or
/// 8 on AArch64 without `bti c` (agents/25 T1: the product is not BTI-guarded); it captures an address inside itself and jumps to the universal stub, which turns it into the
/// index of the export, loads the function handle the engine stored in __cbc_exported_handles[i] and jumps to its
/// C2I entry (FuH + 8). No runtime stub is involved.
std::string buildTableAsm(const Triple &Host,
                          ArrayRef<const cbc::CBCExport *> Exports,
                          bool ForExecutable, unsigned StrideLog2) {
  std::string Asm;
  raw_string_ostream OS(Asm);
  bool IsAArch64 = Host.isAArch64();
  const unsigned Stride = 1u << StrideLog2;
  const bool StubBti = Stride == 16;

  OS << "  .text\n  .p2align 4\n  .hidden __cbc_universal_c2i\n"
        "  .type __cbc_universal_c2i,@function\n__cbc_universal_c2i:\n";
  if (IsAArch64) {
    OS << "  bti c\n"
          "  adrp x10, __cbc_tramp_begin\n"
          "  add x10, x10, :lo12:__cbc_tramp_begin\n"
          "  sub x9, x9, x10\n"
          "  lsr x9, x9, #" + std::to_string(StrideLog2) + "\n"
          "  adrp x10, __cbc_exported_handles\n"
          "  add x10, x10, :lo12:__cbc_exported_handles\n"
          "  ldr x9, [x10, x9, lsl #3]\n"
          "  ldr x16, [x9, #8]\n"
          "  br x16\n";
  } else {
    OS << "  endbr64\n"
          "  leaq __cbc_tramp_begin(%rip), %r11\n"
          "  subq %r11, %rax\n"
          "  shrq $4, %rax\n"
          "  leaq __cbc_exported_handles(%rip), %r11\n"
          "  movq (%r11,%rax,8), %rax\n"
          "  jmp *8(%rax)\n";
  }
  OS << "  .size __cbc_universal_c2i, .-__cbc_universal_c2i\n";

  // Own section: --icf cannot merge entries, and the table is contiguous.
  OS << "  .section .cbc.tramp,\"ax\",@progbits\n  .p2align " << StrideLog2 << "\n"
        "  .globl __cbc_tramp_begin\n  .hidden __cbc_tramp_begin\n"
        "__cbc_tramp_begin:\n";
  for (unsigned I = 0, E = Exports.size(); I != E; ++I) {
    const cbc::CBCExport &Ex = *Exports[I];
    StringRef Sym = elfStubName(Ex.name, ForExecutable);
    // An address-taken function needs a stub, but not an exported name: its address is a table entry (the image
    // and native code are in the same link). Exporting every virtual function and callback by name lets a
    // system library that has a same-named libc++ symbol bind to the stub; only default-visibility definitions
    // are exported.
    bool Hidden = isAlwaysHiddenExport(Ex.name) || !Ex.defaultVis;
    OS << "  .p2align " << StrideLog2 << ", 0xcc\n";
    OS << "  .globl " << Sym << "\n";
    if (Hidden)
      OS << "  .hidden " << Sym << "\n";
    OS << "  .type " << Sym << ",@function\n  .size " << Sym << ", " << Stride << "\n";
    OS << Sym << ":\n";
    if (IsAArch64) {
      if (StubBti)
        OS << "  bti c\n"
              "  adr x9, .\n"
              "  b __cbc_universal_c2i\n"
              "  nop\n";
      else
        OS << "  adr x9, .\n"
              "  b __cbc_universal_c2i\n";
    } else {
      OS << "  endbr64\n"
            "  leaq 0(%rip), %rax\n"
            "  jmp __cbc_universal_c2i\n";
    }
  }
  OS << "  .p2align " << StrideLog2 << ", 0xcc\n  .globl __cbc_tramp_end\n  .hidden __cbc_tramp_end\n"
        "__cbc_tramp_end:\n  .text\n";
  OS.flush();
  return Asm;
}

/// Build the wrap module. When \p ForExecutable is true, omit .init_array
/// (libcbc-main calls __cbc_embed_load after InitCJRuntime) and rename the
/// ELF stub for CBC method `main` to `__cbc_entry`.
std::unique_ptr<Module> buildWrapModule(LLVMContext &Ctx,
                                        const cbc::CBCLinkResult &Result,
                                        bool ForExecutable, bool Embed = true) {
  auto M = std::make_unique<Module>("cbc-wrap", Ctx);
  Triple Host = hostTripleFromCBC(Result.triple);
  M->setTargetTriple(Host);
  if (Host.isAArch64()) {
    // The trampoline entries and the loader start with `bti c`: mark the ELF so that a BTI-enforcing kernel / app
    // treats its pages as guarded (GNU property note) instead of silently running it unguarded.
    M->addModuleFlag(Module::Min, "branch-target-enforcement", 1);
  }

  if (Result.exports.empty()) {
    error("CBC wrap: no method exports (missing __cbc_lib_start?)");
    return nullptr;
  }

  Type *I8Ptr = PointerType::getUnqual(Ctx);
  Type *I64 = Type::getInt64Ty(Ctx);
  Type *I32 = Type::getInt32Ty(Ctx);
  Type *Void = Type::getVoidTy(Ctx);

  // The exports in the order the engine pairs them with trampolines: ascending definition offset (the order in
  // which the file writer emitted the methods flagged EXPORTED).
  SmallVector<const cbc::CBCExport *, 8> Exports;
  for (const cbc::CBCExport &E : Result.exports)
    Exports.push_back(&E);
  llvm::stable_sort(Exports, [](const cbc::CBCExport *A, const cbc::CBCExport *B) {
    return A->offset < B->offset;
  });
  const unsigned N = Exports.size();
  ArrayType *HandlesTy = ArrayType::get(I8Ptr, N);

  // Written by the engine at bind time, read by __cbc_universal_c2i.
  auto *Handles = new GlobalVariable(
      *M, HandlesTy, /*isConstant=*/false, GlobalValue::InternalLinkage,
      Constant::getNullValue(HandlesTy), "__cbc_exported_handles");
  Handles->setAlignment(Align(8));

  // The table itself lives in module asm (section .cbc.tramp); IR sees its start only to describe it.
  auto *TrampBegin = new GlobalVariable(
      *M, Type::getInt8Ty(Ctx), /*isConstant=*/true,
      GlobalValue::ExternalLinkage, nullptr, "__cbc_tramp_begin");
  TrampBegin->setVisibility(GlobalValue::HiddenVisibility);
  // 8-byte stubs when no `bti c` is needed (agents/25 T1); the host descriptor says which.
  const unsigned StrideLog2 = Host.isAArch64() && !Result.stubsNeedBti ? 3 : 4;
  M->appendModuleInlineAsm(buildTableAsm(Host, Exports, ForExecutable, StrideLog2));

  // The product's native symbols (agents/30): entry i is what `ld.native #i` loads. Every entry is a strong reference
  // to a symbol the product defines, so a missing one is a link error and an archive member that defines one is
  // extracted without -u. A read-only array in .data.rel.ro: hidden definitions bind with a relative relocation.
  Constant *NativesPtr = ConstantPointerNull::get(cast<PointerType>(I8Ptr));
  if (!Result.natives.empty()) {
    SmallVector<Constant *, 16> Entries;
    for (const std::string &Name : Result.natives) {
      GlobalValue *Sym = M->getNamedValue(Name);
      if (!Sym)
        Sym = new GlobalVariable(*M, Type::getInt8Ty(Ctx), /*isConstant=*/false,
                                 GlobalValue::ExternalLinkage, nullptr, Name);
      Entries.push_back(Sym);
    }
    ArrayType *NativesTy = ArrayType::get(I8Ptr, Entries.size());
    auto *Natives = new GlobalVariable(
        *M, NativesTy, /*isConstant=*/true, GlobalValue::InternalLinkage,
        ConstantArray::get(NativesTy, Entries), "__cbc_natives");
    Natives->setSection(".data.rel.ro");
    Natives->setAlignment(Align(8));
    NativesPtr = Natives;
  }

  // Host descriptor (CbcHostDescriptor in cbc-engine src/interpreter/trampolines.h): 56 bytes. The host ABI version
  // is the last byte of the magic.
  constexpr uint32_t HostMagic = 0x01484243; // bytes 'C' 'B' 'H' 0x01
  StructType *HostTy = StructType::create(
      Ctx, {I32, I32, I8Ptr, I8Ptr, I8Ptr, I32, I32, I64, I64}, "CbcHostDescriptor");
  auto *Host_ = new GlobalVariable(
      *M, HostTy, /*isConstant=*/false, GlobalValue::ExternalLinkage,
      ConstantStruct::get(
          HostTy,
          {ConstantInt::get(I32, HostMagic), ConstantInt::get(I32, 1u << StrideLog2),
           TrampBegin, Handles, NativesPtr, ConstantInt::get(I32, N),
           ConstantInt::get(I32, Result.natives.size()),
           ConstantInt::get(I64, hashExports(Exports)),
           ConstantInt::get(I64, Result.natives.empty() ? 0 : hashNatives(Result.natives))}),
      "__cbc_host");
  Host_->setAlignment(Align(8));
  // Local references to the descriptor must not be interposed by another image's exported `__cbc_host`.
  auto *HostLocal = GlobalAlias::create(
      HostTy, 0, GlobalValue::InternalLinkage, "__cbc_host.local", Host_, M.get());
  

  if (!Embed)
    return M; // host-only: the application registers the CBC (engine_add_cbc_buffer)

  Constant *BlobInit = ConstantDataArray::get(
      Ctx, ArrayRef<uint8_t>(
               reinterpret_cast<const uint8_t *>(Result.bytes.data()),
               Result.bytes.size()));
  auto *Blob = new GlobalVariable(*M, BlobInit->getType(), /*isConstant=*/true,
                                  GlobalValue::PrivateLinkage, BlobInit,
                                  "__cbc_blob");
  Blob->setAlignment(Align(16));
  Blob->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);

  StructType *DlsymTy = StructType::create(Ctx, {I8Ptr, I8Ptr}, "CbcDlsym");

  // CbcStatus engine_preset_in_host_library_resolver(CbcDlsym *, void *symbolLocation)
  FunctionCallee HostResolver = M->getOrInsertFunction(
      "engine_preset_in_host_library_resolver",
      FunctionType::get(I32, {I8Ptr, I8Ptr}, false));
  // CbcStatus engine_preset_in_executable_resolver(CbcDlsym *): a PIE cannot be dlopen'ed by path.
  FunctionCallee ExeResolver = M->getOrInsertFunction(
      "engine_preset_in_executable_resolver",
      FunctionType::get(I32, {I8Ptr}, false));
  // CbcStatus engine_add_cbc_buffer(const void *, size_t, CbcDlsym): the 16-byte struct travels as two pointer-sized
  // scalars on both SysV x86-64 and AAPCS64.
  FunctionCallee AddBuffer = M->getOrInsertFunction(
      "engine_add_cbc_buffer",
      FunctionType::get(I32, {I8Ptr, I64, I8Ptr, I8Ptr}, false));
  FunctionCallee Load =
      M->getOrInsertFunction("engine_load", FunctionType::get(I32, false));
  // __cbc_lib_start is trampoline 0; the ELF is the caller that runs the static initialisation of its image. It is
  // called through the table (not by name) so that another image's default-visibility export of the same name can
  // never interpose.
  FunctionType *LibStartTy = FunctionType::get(I64, false);

  // Global so libcbc-main can call it; DSO also registers it in .init_array. Hidden: every image has its own copy,
  // and a default-visibility one would be interposed by the executable's (the .init_array entry of a library would
  // run the executable's loader).
  Function *EmbedLoad = Function::Create(FunctionType::get(Void, false),
                                         GlobalValue::ExternalLinkage,
                                         "__cbc_embed_load", *M);
  EmbedLoad->setVisibility(GlobalValue::HiddenVisibility);
  if (Host.isAArch64())
    EmbedLoad->addFnAttr("branch-target-enforcement"); // `bti c`: ld.so calls it through .init_array
  BasicBlock *BB = BasicBlock::Create(Ctx, "entry", EmbedLoad);
  IRBuilder<> B(BB);

  AllocaInst *Resolver = B.CreateAlloca(DlsymTy, nullptr, "resolver");
  if (ForExecutable)
    B.CreateCall(ExeResolver, {Resolver});
  else
    B.CreateCall(HostResolver, {Resolver, HostLocal});
  Value *Ctx0 = B.CreateLoad(I8Ptr, B.CreateStructGEP(DlsymTy, Resolver, 0));
  Value *Find = B.CreateLoad(I8Ptr, B.CreateStructGEP(DlsymTy, Resolver, 1));
  B.CreateCall(AddBuffer, {Blob, ConstantInt::get(I64, Result.bytes.size()),
                           Ctx0, Find});
  // A CBC image that its host ELF does not match (an image or host of another toolchain version, a relinked table)
  // must stop here with a message; going on would call a trampoline that the engine never bound.
  Value *LoadStatus = B.CreateCall(Load);
  BasicBlock *LoadFailed = BasicBlock::Create(Ctx, "load.failed", EmbedLoad);
  BasicBlock *LoadOk = BasicBlock::Create(Ctx, "load.ok", EmbedLoad);
  B.CreateCondBr(B.CreateICmpNE(LoadStatus, ConstantInt::get(I32, 0)), LoadFailed, LoadOk);
  B.SetInsertPoint(LoadFailed);
  FunctionCallee Dprintf = M->getOrInsertFunction(
      "dprintf", FunctionType::get(I32, {I32, I8Ptr}, /*isVarArg=*/true));
  FunctionCallee Abort = M->getOrInsertFunction("abort", FunctionType::get(Void, false));
  B.CreateCall(Dprintf,
               {ConstantInt::get(I32, 2),
                B.CreateGlobalString("cbc: engine_load failed with status %d: the CBC image does not match its host ELF "
                                     "(stale image or host, or a relinked native table)\n"),
                LoadStatus});
  B.CreateCall(Abort);
  B.CreateUnreachable();
  B.SetInsertPoint(LoadOk);
  B.CreateCall(LibStartTy, TrampBegin);
  B.CreateRetVoid();

  if (!ForExecutable) {
    // Emit into .init_array directly. Host codegen of llvm.global_ctors into a
    // bare .o (no crt begin/end) left an empty .ctors and no DT_INIT_ARRAY, so
    // dlopen never ran the wrap ctor.
    auto *InitArrEnt = new GlobalVariable(
        *M, PointerType::getUnqual(Ctx), /*isConstant=*/false,
        GlobalValue::InternalLinkage, EmbedLoad, "__cbc_embed_load.ptr");
    InitArrEnt->setSection(".init_array");
    InitArrEnt->setAlignment(Align(8));
  }

  return M;
}

bool codegenWrapObject(Module &M, const Triple &Host,
                       SmallVectorImpl<char> &OutObj) {
  std::string Err;
  const Target *T = TargetRegistry::lookupTarget(Host, Err);
  if (!T) {
    error("CBC wrap: cannot find host target: " + Err);
    return false;
  }
  TargetOptions Options;
  auto TM = std::unique_ptr<TargetMachine>(T->createTargetMachine(
      Host, "generic", "", Options, Reloc::PIC_, CodeModel::Small,
      CodeGenOptLevel::Default));
  if (!TM) {
    error("CBC wrap: cannot create host TargetMachine");
    return false;
  }
  M.setDataLayout(TM->createDataLayout());
  raw_svector_ostream OS(OutObj);
  legacy::PassManager PM;
  if (TM->addPassesToEmitFile(PM, OS, nullptr, CodeGenFileType::ObjectFile)) {
    error("CBC wrap: host target cannot emit object file");
    return false;
  }
  PM.run(M);
  return errorCount() == 0;
}

bool writeTempObject(ArrayRef<char> ObjBuf, SmallString<256> &TmpPath) {
  int FD = -1;
  if (std::error_code EC =
          sys::fs::createTemporaryFile("cbc-wrap", "o", FD, TmpPath)) {
    error("CBC wrap: cannot create temp object: " + EC.message());
    return false;
  }
  raw_fd_ostream FOS(FD, /*shouldClose=*/true);
  FOS.write(ObjBuf.data(), ObjBuf.size());
  return !FOS.has_error();
}

void appendAotDeps(SmallVectorImpl<std::string> &Storage,
                   ArrayRef<std::string> AotDeps,
                   ArrayRef<std::string> AotDepPaths) {
  auto push = [&](Twine S) { Storage.emplace_back(S.str()); };
  for (size_t I = 0; I != AotDeps.size(); ++I) {
    const std::string &Dep = AotDeps[I];
    // A shared library given as a file is linked by its path (its soname is what DT_NEEDED will say).
    if (I < AotDepPaths.size() && !AotDepPaths[I].empty())
      push(AotDepPaths[I]);
    else if (StringRef(Dep).starts_with("lib") && StringRef(Dep).contains(".so"))
      push(Twine("-l:") + Dep);
    else {
      push("-l");
      push(Dep);
    }
  }
}

/// Compiler runtime for host code in native inputs (__udivti3, __atomic_*...):
/// the CBC-side builtins are bitcode and do not serve ELF code. Asks the host
/// clang next to ld.lld; returns an empty string when it is not found.
std::string findHostBuiltins(const Triple &Host) {
  std::string Self =
      sys::fs::getMainExecutable(/*Argv0=*/nullptr, (void *)&findHostBuiltins);
  SmallString<256> Clang(Self);
  sys::path::remove_filename(Clang);
  sys::path::append(Clang, "clang");
  if (!sys::fs::can_execute(Clang))
    return {};
  SmallString<128> Out;
  if (sys::fs::createTemporaryFile("cbc-rt", "txt", Out))
    return {};
  FileRemover Remove(Out);
  std::string Target = "--target=" + Host.str();
  StringRef Args[] = {Clang, Target, "--print-libgcc-file-name"};
  std::optional<StringRef> Redir[] = {std::nullopt, StringRef(Out), std::nullopt};
  if (sys::ExecuteAndWait(Clang, Args, std::nullopt, Redir) != 0)
    return {};
  auto Buf = MemoryBuffer::getFile(Out);
  if (!Buf)
    return {};
  std::string Path = (*Buf)->getBuffer().trim().str();
  return sys::fs::exists(Path) ? Path : std::string();
}

/// Temp files to delete after the deferred link: newline separated.
/// Writes the version script for the deferred link (agents/24 §6 step 4) to a temporary file and returns its path;
/// empty when there is no script. The path is appended to \p Temps (removed after the link).
std::string writeVersionScript(const cbc::CBCLinkResult &Result,
                               SmallVectorImpl<std::string> &Temps) {
  if (Result.versionScript.empty())
    return {};
  SmallString<256> Path;
  int FD = -1;
  if (std::error_code EC = sys::fs::createTemporaryFile("cbc-vs", "map", FD, Path)) {
    error("CBC wrap: cannot create the version script: " + EC.message());
    return {};
  }
  raw_fd_ostream OS(FD, /*shouldClose=*/true);
  OS << Result.versionScript;
  OS.close();
  Temps.push_back(std::string(Path));
  return std::string(Path);
}

/// --cbc-print-deferred-link: the command line of the deferred native link, one token per word.
void printDeferred(ArrayRef<std::string> Tokens) {
  std::string Line = "cbc-deferred-link:";
  for (const std::string &T : Tokens)
    Line += " " + T;
  message(Line);
}

std::string joinTemps(StringRef Wrap, ArrayRef<std::string> Extra) {
  std::string S = Wrap.str();
  for (const std::string &E : Extra)
    S += "\n" + E;
  return S;
}

/// Absolute path to host clang next to this ld.lld binary.
std::string findSiblingClang() {
  // MainExecAddr lets Linux resolve via /proc/self/exe when argv0 is absent.
  std::string Self =
      sys::fs::getMainExecutable(/*Argv0=*/nullptr, (void *)&findSiblingClang);
  if (Self.empty())
    return {};
  SmallString<256> Clang(Self);
  sys::path::remove_filename(Clang);
  sys::path::append(Clang, "clang");
  if (sys::fs::can_execute(Clang))
    return std::string(Clang);
  return {};
}

} // namespace

namespace lld {
namespace cbc {

bool emitSharedWrap(StringRef outputPath, const CBCLinkResult &result,
                    ArrayRef<StringRef> hostSearchPaths, bool embed) {
  if (result.bytes.empty()) {
    error("CBC wrap: empty CBC payload");
    return false;
  }

  LLVMContext Ctx;
  std::unique_ptr<Module> M =
      buildWrapModule(Ctx, result, /*ForExecutable=*/false, embed);
  if (!M)
    return false;
  Triple Host = hostTripleFromCBC(result.triple);

  SmallVector<char, 0> ObjBuf;
  if (!codegenWrapObject(*M, Host, ObjBuf))
    return false;

  SmallString<256> TmpPath;
  if (!writeTempObject(ObjBuf, TmpPath))
    return false;

  SmallVector<std::string, 32> Storage;
  auto push = [&](Twine S) { Storage.emplace_back(S.str()); };
  SmallVector<std::string, 4> ExtraTemps(result.generatedObjects.begin(),
                                          result.generatedObjects.end());
  std::string VersionScript = writeVersionScript(result, ExtraTemps);
  push("ld.lld");
  push("-shared");
  push("-o");
  push(outputPath);
  push(TmpPath);
  // The user's linker options (agents/24), before what the wrap itself needs.
  for (const std::string &Tok : result.deferredArgs)
    push(Tok);
  for (const std::string &U : result.forwardUndefined) {
    push("-u");
    push(U);
  }
  if (!VersionScript.empty()) {
    push("--version-script=" + VersionScript);
    push("--undefined-version");
  }
  // Native part of the module (agents/31), then native inputs (agents/30 §6)
  // in original order, right after the wrap object.
  for (const std::string &Obj : result.generatedObjects)
    push(Obj);
  for (const std::string &Item : result.nativeForward)
    push(Item);
  // CBC code reaches the product's native symbols through __cbc_natives (agents/30): every entry is a strong
  // reference in the wrap object, which pulls the archive member that defines it, and nothing needs a dynamic
  // symbol. What the product exports is decided by the visibility of its own symbols.
  for (StringRef Dir : hostSearchPaths) {
    if (Dir.empty())
      continue;
    push("-L");
    push(Dir);
  }
  // The ELF is the CBC's host: the libraries its native symbols come from must be DT_NEEDED entries even when the
  // ELF itself references nothing from them, and the trampoline table must never be unmapped.
  push("-z");
  push("nodelete");
  push("--no-as-needed");
  push("-lcbcengine");
  push("-lm");
  push("-ldl");
  appendAotDeps(Storage, result.aotDeps, result.aotDepPaths);
  // The wrap itself calls abort and dprintf (a failed engine_load), so libc is always a dependency of the host ELF.
  // Without it --no-undefined (the NDK's default) fails (agents/24 §5.4).
  push("-lc");
  if (!result.nativeForward.empty() || !result.generatedObjects.empty()) {
    std::string Builtins = !result.hostBuiltins.empty()
                               ? result.hostBuiltins
                               : findHostBuiltins(Host);
    if (!Builtins.empty())
      push(Builtins);
  }

  SmallVector<const char *, 32> Argv;
  for (const std::string &S : Storage)
    Argv.push_back(S.c_str());
  if (result.printDeferredLink)
    printDeferred(Storage);
  setDeferredNativeLink(Argv, joinTemps(TmpPath, ExtraTemps));
  return true;
}

bool emitExecutableWrap(StringRef outputPath, const CBCLinkResult &result,
                        ArrayRef<StringRef> hostSearchPaths) {
  if (result.bytes.empty()) {
    error("CBC wrap: empty CBC payload");
    return false;
  }

  std::string Clang = findSiblingClang();
  if (Clang.empty()) {
    error("CBC wrap: cannot find host clang next to ld.lld");
    return false;
  }

  LLVMContext Ctx;
  std::unique_ptr<Module> M =
      buildWrapModule(Ctx, result, /*ForExecutable=*/true);
  if (!M)
    return false;
  Triple Host = hostTripleFromCBC(result.triple);

  SmallVector<char, 0> ObjBuf;
  if (!codegenWrapObject(*M, Host, ObjBuf))
    return false;

  SmallString<256> TmpPath;
  if (!writeTempObject(ObjBuf, TmpPath))
    return false;

  SmallVector<std::string, 48> Storage;
  auto push = [&](Twine S) { Storage.emplace_back(S.str()); };
  SmallVector<std::string, 4> ExtraTemps(result.generatedObjects.begin(),
                                          result.generatedObjects.end());
  std::string VersionScript = writeVersionScript(result, ExtraTemps);
  push(Clang);
  push("-pie");
  // Export every default-visibility symbol only when asked (--export-dynamic / -rdynamic); the engine needs the host
  // descriptor and the image start function (agents/24 §5.5.4). --dynamic-list and --export-dynamic-symbol arrive with
  // the forwarded options.
  if (result.exportDynamic) {
    push("-rdynamic");
  } else {
    push("-Wl,--export-dynamic-symbol=__cbc_host");
    push("-Wl,--export-dynamic-symbol=__cbc_lib_start");
  }
  push("-o");
  push(outputPath);
  push(TmpPath);
  for (const std::string &Tok : result.deferredArgs) {
    push("-Xlinker");
    push(Tok);
  }
  for (const std::string &U : result.forwardUndefined) {
    push("-Xlinker");
    push("-u");
    push("-Xlinker");
    push(U);
  }
  if (!VersionScript.empty()) {
    push("-Wl,--version-script=" + VersionScript);
    push("-Wl,--undefined-version");
  }
  for (const std::string &Obj : result.generatedObjects)
    push(Obj);
  for (const std::string &Item : result.nativeForward) {
    if (StringRef(Item).starts_with("--"))
      push("-Wl," + Item);
    else
      push(Item);
  }
  for (StringRef Dir : hostSearchPaths) {
    if (Dir.empty())
      continue;
    push("-L");
    push(Dir);
  }
  // -lcbc-main only on this deferred host link (never on ld.lld --cbc).
  push("-lcbc-main");
  push("-Wl,-z,nodelete");
  push("-Wl,--no-as-needed");
  push("-lcbcengine");
  push("-lm");
  push("-ldl");
  appendAotDeps(Storage, result.aotDeps, result.aotDepPaths);

  SmallVector<const char *, 48> Argv;
  for (const std::string &S : Storage)
    Argv.push_back(S.c_str());
  if (result.printDeferredLink)
    printDeferred(Storage);
  setDeferredExternalLink(Argv, joinTemps(TmpPath, ExtraTemps));
  return true;
}

} // namespace cbc
} // namespace lld
