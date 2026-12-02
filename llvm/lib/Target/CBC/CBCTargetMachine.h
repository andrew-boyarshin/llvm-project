#ifndef LLVM_LIB_TARGET_CBC_CBCTARGETMACHINE_H
#define LLVM_LIB_TARGET_CBC_CBCTARGETMACHINE_H

#include "CBCFileWriter.h"
#include "CBCSubtarget.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/CodeGen/CodeGenTargetMachineImpl.h"
#include "llvm/CodeGen/MachineFunction.h"

namespace llvm {
struct CBCMachineFunctionInfo : public MachineFunctionInfo {
  unsigned MaxOutgoingSlots = 0;
  /// The return value does not fit the result registers, so the function takes
  /// a hidden `sret` pointer first that is not in its IR parameter list.
  bool DemotedSRet = false;
  CBCMachineFunctionInfo(const Function &, const TargetSubtargetInfo *) {}
};

class CBCTargetMachine : public CodeGenTargetMachineImpl {
  CBCSubtarget Subtarget;
  std::unique_ptr<TargetLoweringObjectFile> TLOF;
public:
  /// Filled by CBCAsmPrinter::emitEndOfAsmFile for native shared-library wrap.
  SmallVector<CBCExport, 0> Exports;
  /// Filled by CBCAsmPrinter::emitEndOfAsmFile for a link map.
  CBCImageMap Map;

  CBCTargetMachine(const Target &T, const Triple &TT, StringRef CPU,
                   StringRef FS, const TargetOptions &Options,
                   std::optional<Reloc::Model> RM,
                   std::optional<CodeModel::Model> CM, CodeGenOptLevel OL,
                   bool JIT);
  const CBCSubtarget *getSubtargetImpl(const Function &) const override {
    return &Subtarget;
  }
  TargetPassConfig *createPassConfig(PassManagerBase &PM) override;
  TargetLoweringObjectFile *getObjFileLowering() const override {
    return TLOF.get();
  }
  TargetTransformInfo getTargetTransformInfo(const Function &F) const override;
  void registerPassBuilderCallbacks(PassBuilder &PB) override;
  MachineFunctionInfo *
  createMachineFunctionInfo(BumpPtrAllocator &Allocator, const Function &F,
                            const TargetSubtargetInfo *STI) const override;
};
} // namespace llvm

#endif
