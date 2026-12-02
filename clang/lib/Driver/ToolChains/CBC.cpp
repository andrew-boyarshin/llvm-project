#include "CBC.h"
#include "clang/Driver/CommonArgs.h"
#include "clang/Driver/Compilation.h"
#include "clang/Driver/Driver.h"
#include "clang/Options/Options.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include <optional>

using namespace clang::driver;
using namespace clang::driver::tools;
using namespace clang;
using namespace llvm::opt;

static std::string sysrootOfNdk(const llvm::Twine &Ndk) {
  llvm::SmallString<256> Prebuilt;
  llvm::sys::path::append(Prebuilt, Ndk, "toolchains", "llvm", "prebuilt");
  std::error_code EC;
  for (llvm::sys::fs::directory_iterator I(Prebuilt, EC), E; !EC && I != E; I.increment(EC)) {
    llvm::SmallString<256> SysRoot(I->path());
    llvm::sys::path::append(SysRoot, "sysroot");
    if (llvm::sys::fs::is_directory(SysRoot))
      return std::string(SysRoot);
  }
  return {};
}

std::string cbc::findAndroidNdkSysRoot() {
  for (const char *Var : {"ANDROID_NDK_ROOT", "ANDROID_NDK_HOME"})
    if (auto V = llvm::sys::Process::GetEnv(Var))
      if (!V->empty())
        if (std::string R = sysrootOfNdk(*V); !R.empty())
          return R;
  llvm::SmallString<256> Sdk;
  if (auto V = llvm::sys::Process::GetEnv("ANDROID_HOME"))
    Sdk = *V;
  else if (auto V = llvm::sys::Process::GetEnv("ANDROID_SDK_ROOT"))
    Sdk = *V;
  else if (auto Home = llvm::sys::Process::GetEnv("HOME"))
    llvm::sys::path::append(Sdk, *Home, "Android", "Sdk");
  if (Sdk.empty())
    return {};
  llvm::SmallString<256> NdkDir(Sdk);
  llvm::sys::path::append(NdkDir, "ndk");
  std::string Best, BestName;
  std::error_code EC;
  for (llvm::sys::fs::directory_iterator I(NdkDir, EC), E; !EC && I != E; I.increment(EC)) {
    std::string Name = std::string(llvm::sys::path::filename(I->path()));
    // versions compare numerically per component: "28.2.13676358" > "9.0.0"
    auto Key = [](llvm::StringRef S) {
      std::string K;
      llvm::SmallVector<llvm::StringRef, 4> Parts;
      S.split(Parts, '.');
      for (llvm::StringRef P : Parts) {
        K += std::string(10 - std::min<size_t>(10, P.size()), '0');
        K += P.str();
      }
      return K;
    };
    if (!Best.empty() && Key(Name) <= Key(BestName))
      continue;
    if (std::string R = sysrootOfNdk(I->path()); !R.empty()) {
      Best = R;
      BestName = Name;
    }
  }
  return Best;
}

std::string cbc::getTargetDirName(const llvm::Triple &T) {
  // Only the Android AArch64 flavour is planned (agents/28); the glibc name is
  // kept so a later AArch64 Linux flavour needs no renaming. The Android API
  // level is deliberately not part of the name.
  if (T.getArch() == llvm::Triple::aarch64 || T.isCBCHostAArch64())
    return T.isAndroid() ? "cbc.aarch64-unknown-linux-android"
                         : "cbc.aarch64-unknown-linux-gnu";
  return "cbc.x86_64-unknown-linux-gnu";
}

void cbc::Linker::ConstructJob(Compilation &C, const JobAction &JA,
                               const InputInfo &Output,
                               const InputInfoList &Inputs, const ArgList &Args,
                               const char *) const {
  ArgStringList CmdArgs;
  // --cbc must be first so ELF option parsing selects CBC mode.
  CmdArgs.push_back("--cbc");
  if (getToolChain().getTriple().isAndroid() && !Args.hasArg(options::OPT_shared))
    getToolChain().getDriver().Diag(diag::err_drv_cbc_android_shared_only);
  if (Args.hasArg(options::OPT_shared))
    CmdArgs.push_back("-shared");
  CmdArgs.push_back("-o");
  CmdArgs.push_back(Output.getFilename());
  // Host compiler runtime for natively compiled code (agents/30 §3.3): the
  // NDK ships it next to the sysroot; on glibc the link finds libgcc itself.
  if (getToolChain().getTriple().isAndroid()) {
    std::string SR = getToolChain().getDriver().SysRoot;
    if (SR.empty())
      SR = cbc::findAndroidNdkSysRoot();
    if (!SR.empty()) {
      SmallString<256> Clang(SR);
      llvm::sys::path::append(Clang, "..", "lib", "clang");
      std::error_code EC;
      std::string Found;
      for (llvm::sys::fs::directory_iterator I(Clang, EC), E; !EC && I != E;
           I.increment(EC)) {
        SmallString<256> Lib(I->path());
        llvm::sys::path::append(Lib, "lib", "linux",
                                "libclang_rt.builtins-aarch64-android.a");
        if (llvm::sys::fs::exists(Lib) && Lib.str().str() > Found)
          Found = std::string(Lib);
      }
      if (!Found.empty())
        CmdArgs.push_back(Args.MakeArgString("--cbc-host-builtins=" + Found));
    }
  }
  for (const Arg *A : Args.filtered(options::OPT_R_Joined))
    if (StringRef(A->getValue()) == "cbc-native")
      CmdArgs.push_back("--cbc-native-remarks");
  for (const Arg *A : Args.filtered(options::OPT_W_Joined))
    if (StringRef(A->getValue()) == "no-cbc-native-hot") {
      A->claim();
      CmdArgs.push_back("--no-cbc-warn-native-hot");
    }
  if (const Arg *A = Args.getLastArg(options::OPT_fcbc_fallback_EQ)) {
    A->claim();
    CmdArgs.push_back(
        Args.MakeArgString(Twine("--cbc-fallback=") + A->getValue()));
  }
  for (const Arg *A : Args.filtered(options::OPT_fcbc_mode_list_EQ)) {
    A->claim();
    CmdArgs.push_back(
        Args.MakeArgString(Twine("--cbc-mode-list=") + A->getValue()));
  }

  const std::string TargetDir = cbc::getTargetDirName(getToolChain().getTriple());
  SmallString<256> Crt(getToolChain().getDriver().Dir);
  llvm::sys::path::append(Crt, "..", "lib", TargetDir, "crt-cbc.bc");
  CmdArgs.push_back("--crt");
  CmdArgs.push_back(Args.MakeArgString(Crt));
  CmdArgs.push_back("--no-native-validation");
  // Emulated TLS: the calls to __emutls_get_address appear in code generation, after archive members were chosen.
  CmdArgs.push_back("-u");
  CmdArgs.push_back("__emutls_get_address");

  SmallString<256> CbcLib(getToolChain().getDriver().Dir);
  llvm::sys::path::append(CbcLib, "..", "lib", TargetDir);
  // libc++.a / libc++abi.a live directly in lib/<TargetDir>.
  SmallString<256> LibDir(CbcLib);
  SmallString<256> NativeDir(CbcLib);
  llvm::sys::path::append(NativeDir, "native");
  // -L before -l: ELF lld resolves libraries in argv order. CBC lib first
  // so -lc++ finds bitcode libc++.a before any host libc++.so.
  CmdArgs.push_back("-L");
  CmdArgs.push_back(Args.MakeArgString(LibDir));
  // Host PIE deferred link finds libcbc-main.a here (never pass -lcbc-main
  // on the --cbc argv; that would look for bitcode).
  CmdArgs.push_back("-L");
  CmdArgs.push_back(Args.MakeArgString(NativeDir));
  // Both DSO and PIE wrap need -lcbcengine / libcangjie-runtime; inject
  // CANGJIE_HOME before user -L so the SDK wins by default.
  std::optional<std::string> CjHome = llvm::sys::Process::GetEnv("CANGJIE_HOME");
  if (!CjHome || CjHome->empty()) {
    getToolChain().getDriver().Diag(diag::err_drv_cbc_missing_cangjie_home);
    return;
  }
  SmallString<256> ToolsLib(*CjHome);
  llvm::sys::path::append(ToolsLib, "tools", "lib");
  CmdArgs.push_back("-L");
  CmdArgs.push_back(Args.MakeArgString(ToolsLib));
  const char *RuntimeSubdir = nullptr;
  const llvm::Triple &TT = getToolChain().getTriple();
  if (TT.getArch() == llvm::Triple::x86_64 || TT.isCBCHostX86_64())
    RuntimeSubdir = "linux_x86_64_cjnative";
  else if (TT.getArch() == llvm::Triple::aarch64 || TT.isCBCHostAArch64())
    RuntimeSubdir =
        TT.isAndroid() ? "linux_android_aarch64_cjnative" : "linux_aarch64_cjnative";
  if (RuntimeSubdir) {
    SmallString<256> RuntimeLib(*CjHome);
    llvm::sys::path::append(RuntimeLib, "runtime", "lib", RuntimeSubdir);
    CmdArgs.push_back("-L");
    CmdArgs.push_back(Args.MakeArgString(RuntimeLib));
  }
  Args.addAllArgs(CmdArgs, {options::OPT_L});
  getToolChain().AddFilePathLibArgs(Args, CmdArgs);

  // Linker options of the clang driver that ld.lld --cbc must see (agents/37 §5). Without this they were accepted
  // and dropped.
  Args.AddAllArgs(CmdArgs, options::OPT_z);
  if (const Arg *A = Args.getLastArg(options::OPT_rdynamic)) {
    A->claim();
    CmdArgs.push_back("--export-dynamic");
  }
  if (const Arg *A = Args.getLastArg(options::OPT_s)) {
    A->claim();
    CmdArgs.push_back("-s");
  }
  for (const Arg *A : Args.filtered(options::OPT_u)) {
    A->claim();
    CmdArgs.push_back("-u");
    CmdArgs.push_back(A->getValue());
  }
  // A CBC executable is always position independent (a PIE wrap); for a shared library -pie means nothing.
  if (!Args.hasArg(options::OPT_shared)) {
    if (const Arg *A = Args.getLastArg(options::OPT_pie, options::OPT_no_pie)) {
      if (A->getOption().matches(options::OPT_pie))
        A->claim();
      else
        getToolChain().getDriver().Diag(diag::err_drv_unsupported_opt) << A->getAsString(Args);
    }
  }
  // A CBC executable is dynamic (the engine is a shared library), and the CBC link is ld.lld.
  if (const Arg *A = Args.getLastArg(options::OPT_static, options::OPT_static_pie))
    getToolChain().getDriver().Diag(diag::err_drv_unsupported_opt) << A->getAsString(Args);
  if (const Arg *A = Args.getLastArg(options::OPT_fuse_ld_EQ)) {
    StringRef V = A->getValue();
    if (V != "lld" && V != "ld.lld" && !V.ends_with("/ld.lld") && !V.ends_with("/lld"))
      getToolChain().getDriver().Diag(diag::err_drv_unsupported_opt) << A->getAsString(Args);
  }

  AddLinkerInputs(getToolChain(), Inputs, Args, CmdArgs, JA);

  if (getToolChain().ShouldLinkCXXStdlib(Args)) {
    CmdArgs.push_back("-lc++");
    CmdArgs.push_back("-lc++abi");
  } else {
    SmallString<256> Stub(CbcLib);
    llvm::sys::path::append(Stub, "cbc_can_catch_stub.bc");
    CmdArgs.push_back(Args.MakeArgString(Stub));
  }
  // compiler-rt builtins use the per-target resource layout:
  // <resource-dir>/lib/<TargetDir>/libclang_rt.builtins.a
  SmallString<256> Builtins(getToolChain().getDriver().ResourceDir);
  llvm::sys::path::append(Builtins, "lib", TargetDir, "libclang_rt.builtins.a");
  CmdArgs.push_back(Args.MakeArgString(Builtins));

  // Do not call gnutools::Linker::ConstructJob (crt1.o, -dynamic-linker, -lc).
  const char *Prog = Args.MakeArgString(getToolChain().GetLinkerPath());
  C.addCommand(std::make_unique<Command>(
      JA, *this, ResponseFileSupport::None(), Prog, CmdArgs, Inputs, Output));
}
