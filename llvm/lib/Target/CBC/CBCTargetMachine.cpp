#include "CBCTargetMachine.h"
#include "CBC.h"
#include "CBCTargetObjectFile.h"
#include "CBCTargetTransformInfo.h"
#include "CBCUnsupported.h"
#include "llvm/Passes/PassBuilder.h"
#include "TargetInfo/CBCTargetInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/ReplaceConstant.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Transforms/IPO/ExpandVariadics.h"

using namespace llvm;

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeCBCTarget() {
  RegisterTargetMachine<CBCTargetMachine> X(getTheCBCTarget());
  PassRegistry &PR = *PassRegistry::getPassRegistry();
  initializeCBCDAGToDAGISelLegacyPass(PR);
  initializeCBCRejectUnsupportedIRLegacyPass(PR);
  initializeCBCLowerGlobalsLegacyPass(PR);
  initializeCBCNativeTableLegacyPass(PR);
  initializeCBCSynthesizeEntryLegacyPass(PR);
  initializeCBCLowerSjLjLegacyPass(PR);
  initializeCBCLowerEHLegacyPass(PR);
}

static Reloc::Model getReloc(std::optional<Reloc::Model> RM) {
  return RM.value_or(Reloc::Static);
}

static bool isSupportedCBCTriple(const Triple &TT) {
  // Host-triple bitcode (-fcbc) or legacy cbc_<arch>-* private triples.
  // AArch64: the Android flavour (agents/26); the backend itself is OS-neutral.
  return TT.isCBCHostX86_64() || TT.getArch() == Triple::x86_64 ||
         TT.isCBCHostAArch64() || TT.getArch() == Triple::aarch64;
}

/// Keep the host arch/OS/ABI for data layout, but force CBC object format so
/// AsmPrinter uses CBCStreamer (not ELF) under -fcbc host triples.
static Triple makeCBCMachineTriple(const Triple &TT) {
  if (TT.getObjectFormat() == Triple::CBC)
    return TT;
  return Triple(TT.getArch(), TT.getSubArch(), TT.getVendor(), TT.getOS(),
                TT.getEnvironment(), Triple::CBC);
}

CBCTargetMachine::CBCTargetMachine(
    const Target &T, const Triple &TT, StringRef CPU, StringRef FS,
    const TargetOptions &Options, std::optional<Reloc::Model> RM,
    std::optional<CodeModel::Model> CM, CodeGenOptLevel OL, bool JIT)
    : CodeGenTargetMachineImpl(T, makeCBCMachineTriple(TT), CPU, FS, Options,
                               getReloc(RM),
                               getEffectiveCodeModel(CM, CodeModel::Small), OL),
      Subtarget(makeCBCMachineTriple(TT), CPU, FS, *this),
      TLOF(new CBCTargetObjectFile()) {
  if (!isSupportedCBCTriple(TT))
    report_fatal_error(
        "unsupported CBC host flavour (supported: x86_64, aarch64)");
  initAsmInfo();
}

MachineFunctionInfo *CBCTargetMachine::createMachineFunctionInfo(
    BumpPtrAllocator &Allocator, const Function &F,
    const TargetSubtargetInfo *STI) const {
  return MachineFunctionInfo::create<CBCMachineFunctionInfo>(Allocator, F, STI);
}

void CBCTargetMachine::registerPassBuilderCallbacks(PassBuilder &PB) {
  // Level 2 (agents/31): decide before any inliner runs, in clang's prelink
  // pipeline and in lld's.
  PB.registerPipelineStartEPCallback(
      [](ModulePassManager &MPM, OptimizationLevel) {
        MPM.addPass(CBCNativeClassifyPass());
      });
}

TargetTransformInfo
CBCTargetMachine::getTargetTransformInfo(const Function &F) const {
  return TargetTransformInfo(std::make_unique<CBCTTIImpl>(this, F));
}

namespace {
/// Emulated TLS (the generic LowerEmuTLS pass has created `__emutls_v.<name>` for every thread_local variable):
/// every access to the variable becomes `__emutls_get_address(&__emutls_v.<name>)`, a function of compiler-rt that is
/// part of the CBC image. A CBC image has no native TLS segment, and CBCLowerGlobals would otherwise turn the
/// variable into one shared slot of the image.
class CBCStripThreadLocalAddress : public ModulePass {
public:
  static char ID;
  CBCStripThreadLocalAddress() : ModulePass(ID) {}
  bool runOnModule(Module &M) override {
    SmallVector<GlobalVariable *, 8> Tls;
    for (GlobalVariable &G : M.globals())
      if (G.isThreadLocal() && M.getNamedGlobal(("__emutls_v." + G.getName()).str()))
        Tls.push_back(&G);
    if (Tls.empty())
      return false;
    LLVMContext &Ctx = M.getContext();
    Type *Ptr = PointerType::getUnqual(Ctx);
    FunctionCallee GetAddress =
        M.getOrInsertFunction("__emutls_get_address", FunctionType::get(Ptr, {Ptr}, false));
    SmallVector<Constant *, 8> Vars(Tls.begin(), Tls.end());
    convertUsersOfConstantsToInstructions(Vars);
    for (GlobalVariable *G : Tls) {
      GlobalVariable *Control = M.getNamedGlobal(("__emutls_v." + G->getName()).str());
      for (Use &U : make_early_inc_range(G->uses())) {
        auto *I = cast<Instruction>(U.getUser());
        if (auto *II = dyn_cast<IntrinsicInst>(I);
            II && II->getIntrinsicID() == Intrinsic::threadlocal_address) {
          IRBuilder<> B(II);
          CallInst *Call = B.CreateCall(GetAddress, {Control});
          II->replaceAllUsesWith(Call);
          II->eraseFromParent();
          continue;
        }
        Instruction *At = I;
        if (auto *Phi = dyn_cast<PHINode>(I))
          At = Phi->getIncomingBlock(U)->getTerminator();
        IRBuilder<> B(At);
        U.set(B.CreateCall(GetAddress, {Control}));
      }
    }
    for (GlobalVariable *G : Tls)
      if (G->use_empty())
        G->eraseFromParent();
    return true;
  }
};
char CBCStripThreadLocalAddress::ID = 0;
} // namespace

namespace {
/// Instruction selection turns extensions, truncations and freezes into real MOV64rr/FMOV64rr nodes, and the register
/// coalescer then gives both operands one register. LLVM deletes such identity moves only when they are COPYs, so
/// delete these after register allocation: each one is two bytes of bytecode that does nothing.
class CBCRemoveIdentityMoves : public MachineFunctionPass {
public:
  static char ID;
  CBCRemoveIdentityMoves() : MachineFunctionPass(ID) {}
  StringRef getPassName() const override { return "CBC identity move removal"; }
  bool runOnMachineFunction(MachineFunction &MF) override {
    bool Changed = false;
    for (MachineBasicBlock &MBB : MF)
      for (MachineInstr &MI : llvm::make_early_inc_range(MBB)) {
        unsigned Opc = MI.getOpcode();
        if ((Opc != CBC::MOV64rr && Opc != CBC::FMOV64rr) ||
            MI.getOperand(0).getReg() != MI.getOperand(1).getReg())
          continue;
        MI.eraseFromParent();
        Changed = true;
      }
    return Changed;
  }
};
char CBCRemoveIdentityMoves::ID = 0;
} // namespace

namespace {
/// A CBC call and `ld.fnptr` name their target, so every function needs a name. Optimisations create unnamed private
/// functions (MergeFunctions moves the body of an interposable function into one), and IR may contain them as is.
class CBCNameAnonFunctions : public ModulePass {
public:
  static char ID;
  CBCNameAnonFunctions() : ModulePass(ID) {}
  bool runOnModule(Module &M) override {
    bool Changed = false;
    for (Function &F : M)
      if (!F.hasName()) {
        F.setName("__unnamed_fn"); // the symbol table makes it unique
        Changed = true;
      }
    return Changed;
  }
};
char CBCNameAnonFunctions::ID = 0;
} // namespace

namespace {
class CBCPassConfig : public TargetPassConfig {
public:
  CBCPassConfig(CBCTargetMachine &TM, PassManagerBase &PM)
      : TargetPassConfig(TM, PM) {}
  void addIRPasses() override {
    addPass(new CBCNameAnonFunctions());
    // Before LowerGlobals so fp80 globals get a clean error, not image layout.
    addPass(createCBCRejectUnsupportedIRPass());
    addPass(createExpandVariadicsPass(ExpandVariadicsMode::Lowering));
    addPass(createIndirectBrExpandPass());
    addPass(createCBCLowerEHPass());
    // thread_local -> __emutls_v.* control objects and __emutls_get_address calls, before the globals get an image slot.
    if (TM->useEmulatedTLS())
      addPass(new CBCStripThreadLocalAddress());
    addPass(createCBCNativeTablePass());
    addPass(createCBCLowerGlobalsPass());
    // After LowerGlobals so fence→atomicrmw rewriting is visible; expands
    // nand/min/max/FP RMW to cmpxchg and >64-bit atomics to libcalls.
    addPass(createAtomicExpandLegacyPass());
    addPass(createCBCSynthesizeEntryPass());
    addPass(createCBCLowerSjLjPass());
    TargetPassConfig::addIRPasses();
  }
  void addPreEmitPass() override { addPass(new CBCRemoveIdentityMoves()); }
  bool addInstSelector() override {
    addPass(createCBCISelDag(getTM<CBCTargetMachine>()));
    return false;
  }
};
} // namespace

TargetPassConfig *CBCTargetMachine::createPassConfig(PassManagerBase &PM) {
  return new CBCPassConfig(*this, PM);
}

void llvm::CBCStoreExportsOnTargetMachine(TargetMachine &TM,
                                          SmallVector<CBCExport, 0> Exports) {
  static_cast<CBCTargetMachine &>(TM).Exports = std::move(Exports);
}

void llvm::CBCStoreMapOnTargetMachine(TargetMachine &TM, CBCImageMap Map) {
  static_cast<CBCTargetMachine &>(TM).Map = std::move(Map);
}

CBCImageMap llvm::CBCTakeMapFromTargetMachine(TargetMachine &TM) {
  return std::move(static_cast<CBCTargetMachine &>(TM).Map);
}

SmallVector<CBCExport, 0>
llvm::CBCTakeExportsFromTargetMachine(TargetMachine &TM) {
  return std::move(static_cast<CBCTargetMachine &>(TM).Exports);
}
