#ifndef LLVM_LIB_TARGET_CBC_CBCISELLOWERING_H
#define LLVM_LIB_TARGET_CBC_CBCISELLOWERING_H

#include "llvm/CodeGen/TargetLowering.h"
#include <cstdint>

namespace llvm {
class CBCSubtarget;
class CBCTargetLowering : public TargetLowering {
  /// Host flavour (agents/28): selects argument registers and the tail register.
  bool IsAArch64;
  unsigned TailReg;

public:
  CBCTargetLowering(const TargetMachine &TM, const CBCSubtarget &STI);
  const char *getTargetNodeName(unsigned Opcode) const override {
    return nullptr;
  }

  SDValue LowerReturn(SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
                      const SmallVectorImpl<ISD::OutputArg> &Outs,
                      const SmallVectorImpl<SDValue> &OutVals, const SDLoc &DL,
                      SelectionDAG &DAG) const override;
  SDValue LowerCall(CallLoweringInfo &CLI,
                     SmallVectorImpl<SDValue> &InVals) const override;
  void AdjustInstrPostInstrSelection(MachineInstr &MI,
                                     SDNode *Node) const override;
  SDValue LowerFormalArguments(SDValue Chain, CallingConv::ID CallConv,
                               bool IsVarArg,
                               const SmallVectorImpl<ISD::InputArg> &Ins,
                               const SDLoc &DL, SelectionDAG &DAG,
                               SmallVectorImpl<SDValue> &InVals) const override;
  MachineBasicBlock *
  EmitInstrWithCustomInserter(MachineInstr &MI,
                              MachineBasicBlock *MBB) const override;
  SDValue LowerOperation(SDValue Op, SelectionDAG &DAG) const override;
  /// AAPCS64: an array of scalars (HFA or small composite) occupies consecutive registers or none.
  bool functionArgumentNeedsConsecutiveRegisters(
      Type *Ty, CallingConv::ID CallConv, bool IsVarArg,
      const DataLayout &DL) const override {
    return IsAArch64 && Ty->isArrayTy();
  }

  /// x86-64: a `{float, float}` aggregate travels as one `<2 x float>` in the low half of an SSE register. CBC has no
  /// vectors, so such a value is one 64-bit floating-point register that holds both floats.
  MVT getRegisterTypeForCallingConv(LLVMContext &Context, CallingConv::ID CC,
                                    EVT VT) const override {
    if (VT == MVT::v2f32)
      return MVT::f64;
    return TargetLowering::getRegisterTypeForCallingConv(Context, CC, VT);
  }
  unsigned getNumRegistersForCallingConv(LLVMContext &Context,
                                         CallingConv::ID CC,
                                         EVT VT) const override {
    if (VT == MVT::v2f32)
      return 1;
    return TargetLowering::getNumRegistersForCallingConv(Context, CC, VT);
  }
  unsigned getVectorTypeBreakdownForCallingConv(
      LLVMContext &Context, CallingConv::ID CC, EVT VT, EVT &IntermediateVT,
      unsigned &NumIntermediates, MVT &RegisterVT) const override {
    if (VT == MVT::v2f32) {
      IntermediateVT = RegisterVT = MVT::f64;
      NumIntermediates = 1;
      return 1;
    }
    return TargetLowering::getVectorTypeBreakdownForCallingConv(
        Context, CC, VT, IntermediateVT, NumIntermediates, RegisterVT);
  }

  // An any-extending byte or halfword load is a zero-extending one: LDRAW8 and the two-byte sequence zero the upper
  // bits. Saying so lets the DAG know it (also for the value as it is copied to another basic block), so a later
  // zero-extension needs no `and`.
  SDValue PerformDAGCombine(SDNode *N, DAGCombinerInfo &DCI) const override;
  bool CanLowerReturn(CallingConv::ID CallConv, MachineFunction &MF,
                      bool IsVarArg, const SmallVectorImpl<ISD::OutputArg> &Outs,
                      LLVMContext &Context, const Type *RetTy) const override;
  EVT getSetCCResultType(const DataLayout &DL, LLVMContext &Context,
                         EVT VT) const override;
  AtomicExpansionKind
  shouldExpandAtomicRMWInIR(const AtomicRMWInst *RMW) const override;
  ISD::NodeType getExtendForAtomicCmpSwapArg() const override {
    return ISD::ZERO_EXTEND;
  }
  // Keep SDIV/SREM nodes for constant divisors. Magic-mul expansion is wrong
  // for CBC W32 values (bits 63:32 undefined after Binary32).
  bool isIntDivCheap(EVT VT, AttributeList) const override {
    return VT == MVT::i32 || VT == MVT::i64;
  }
  // [base + disp] only. Engine rewrite truncates disp to uint32; no index.
  bool isLegalAddressingMode(const DataLayout &DL, const AddrMode &AM,
                             Type *Ty, unsigned AddrSpace,
                             Instruction *I = nullptr) const override {
    (void)DL;
    (void)Ty;
    (void)AddrSpace;
    (void)I;
    if (AM.BaseGV || AM.ScalableOffset)
      return false;
    if (AM.Scale != 0)
      return false;
    if (AM.BaseOffs < 0 || static_cast<uint64_t>(AM.BaseOffs) > UINT32_MAX)
      return false;
    return true;
  }
  // Unaligned i16 must stay a single SEXTLOAD. If LegalizeDAG splits it into
  // two i8 ZEXTLOADs + OR, the sign bit of a packed/unaligned short is lost.
  bool allowsMisalignedMemoryAccesses(
      EVT VT, unsigned AddrSpace = 0, Align Alignment = Align(1),
      MachineMemOperand::Flags Flags = MachineMemOperand::MONone,
      unsigned *Fast = nullptr) const override {
    (void)AddrSpace;
    (void)Alignment;
    (void)Flags;
    if (!VT.isSimple())
      return false;
    MVT SVT = VT.getSimpleVT();
    if (SVT != MVT::i8 && SVT != MVT::i16 && SVT != MVT::i32 &&
        SVT != MVT::i64 && SVT != MVT::f32 && SVT != MVT::f64)
      return false;
    if (Fast)
      *Fast = 1;
    return true;
  }
  std::pair<unsigned, const TargetRegisterClass *> getRegForInlineAsmConstraint(
      const TargetRegisterInfo *TRI, StringRef Constraint,
      MVT VT) const override;
  Register getExceptionPointerRegister(ExceptionHandling,
                                       const Constant *) const override;
  Register getExceptionSelectorRegister(ExceptionHandling,
                                        const Constant *) const override;
};
} // namespace llvm

#endif
