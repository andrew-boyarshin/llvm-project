#include "CBCISelLowering.h"
#include "CBC.h"
#include "MCTargetDesc/CBCEncoding.h"
#include "CBCSubtarget.h"
#include "CBCTargetMachine.h"
#include "llvm/CodeGen/CallingConvLower.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Support/MathExtras.h"
#include <string>

#include "llvm/Support/CommandLine.h"
using namespace llvm;

static cl::opt<bool> RetNoFill(
    "cbc-ret-no-fill", cl::Hidden, cl::init(true),
    cl::desc("Do not set the result registers that carry nothing to zero before a return (on by default: RET names "
             "the registers it returns, and the engine reads only those; -cbc-ret-no-fill=false zero-fills the "
             "rest)"));

#define DEBUG_TYPE "cbc-lower"

namespace {

constexpr MCPhysReg X64IntRegs[] = {CBC::IR1, CBC::IR2, CBC::IR3, CBC::IR4, CBC::IR5, CBC::IR6};
constexpr MCPhysReg A64IntRegs[] = {CBC::IR1, CBC::IR2, CBC::IR3, CBC::IR4,
                                    CBC::IR5, CBC::IR6, CBC::IR7, CBC::IR8};
constexpr MCPhysReg FpRegs[]     = {CBC::FR0, CBC::FR1, CBC::FR2, CBC::FR3,
                                    CBC::FR4, CBC::FR5, CBC::FR6, CBC::FR7};

/// The second half of a split value (an `i128` is two `i64` parts) is placed where the first half decided: the
/// first call records the placement of the pair in the pending list, the last call completes it.
void addPendingTail(CCState &State, unsigned ValNo, MVT ValVT, MVT LocVT,
                    CCValAssign::LocInfo LocInfo) {
  SmallVectorImpl<CCValAssign> &Pending = State.getPendingLocs();
  CCValAssign First = Pending.pop_back_val();
  if (First.isRegLoc())
    State.addLoc(CCValAssign::getReg(ValNo, ValVT, First.getLocReg(), LocVT, LocInfo));
  else
    State.addLoc(CCValAssign::getMem(ValNo, ValVT, First.getLocMemOffset(), LocVT, LocInfo));
}

} // namespace

/// System V x86-64 `__int128`: two consecutive integer registers when two are left, otherwise both halves go on
/// the stack at 16-byte alignment (the remaining registers stay available to later arguments).
static bool CC_CBC_Int128_X64(unsigned ValNo, MVT ValVT, MVT LocVT,
                              CCValAssign::LocInfo LocInfo,
                              ISD::ArgFlagsTy ArgFlags, CCState &State) {
  if (!ArgFlags.isSplit() && !ArgFlags.isSplitEnd())
    return false; // an ordinary i64: the next rules
  if (ArgFlags.isSplitEnd()) {
    addPendingTail(State, ValNo, ValVT, LocVT, LocInfo);
    return true;
  }
  unsigned Idx = State.getFirstUnallocated(X64IntRegs);
  if (Idx + 2 <= std::size(X64IntRegs)) {
    MCRegister Lo = State.AllocateReg(X64IntRegs[Idx]);
    MCRegister Hi = State.AllocateReg(X64IntRegs[Idx + 1]);
    State.addLoc(CCValAssign::getReg(ValNo, ValVT, Lo, LocVT, LocInfo));
    State.getPendingLocs().push_back(CCValAssign::getReg(ValNo, ValVT, Hi, LocVT, LocInfo));
  } else {
    int64_t Off = State.AllocateStack(16, Align(16));
    State.addLoc(CCValAssign::getMem(ValNo, ValVT, Off, LocVT, LocInfo));
    State.getPendingLocs().push_back(CCValAssign::getMem(ValNo, ValVT, Off + 8, LocVT, LocInfo));
  }
  return true;
}

/// AAPCS64 `__int128`: the next even/odd register pair, or the stack at 16-byte alignment with every remaining
/// integer register marked used.
static bool CC_CBC_Int128_A64(unsigned ValNo, MVT ValVT, MVT LocVT,
                              CCValAssign::LocInfo LocInfo,
                              ISD::ArgFlagsTy ArgFlags, CCState &State) {
  if (!ArgFlags.isSplit() && !ArgFlags.isSplitEnd())
    return false; // an ordinary i64: the next rules
  if (ArgFlags.isSplitEnd()) {
    addPendingTail(State, ValNo, ValVT, LocVT, LocInfo);
    return true;
  }
  unsigned Idx = State.getFirstUnallocated(A64IntRegs);
  if (Idx % 2)
    ++Idx; // skip one register: the pair starts at an even register
  if (Idx + 2 <= std::size(A64IntRegs)) {
    for (unsigned I = 0; I < Idx; ++I)
      State.AllocateReg(A64IntRegs[I]); // mark the skipped register used
    MCRegister Lo = State.AllocateReg(A64IntRegs[Idx]);
    MCRegister Hi = State.AllocateReg(A64IntRegs[Idx + 1]);
    State.addLoc(CCValAssign::getReg(ValNo, ValVT, Lo, LocVT, LocInfo));
    State.getPendingLocs().push_back(CCValAssign::getReg(ValNo, ValVT, Hi, LocVT, LocInfo));
  } else {
    for (MCPhysReg R : A64IntRegs)
      State.AllocateReg(R);
    int64_t Off = State.AllocateStack(16, Align(16));
    State.addLoc(CCValAssign::getMem(ValNo, ValVT, Off, LocVT, LocInfo));
    State.getPendingLocs().push_back(CCValAssign::getMem(ValNo, ValVT, Off + 8, LocVT, LocInfo));
  }
  return true;
}

/// AAPCS64 composite passed as an array of scalars (HFA, or up to 16 bytes of integers): every member in
/// consecutive registers of its class, otherwise the whole block on the stack and the class's registers are
/// used up. Members are collected until the last one arrives.
static bool CC_CBC_Block_A64(unsigned ValNo, MVT ValVT, MVT LocVT,
                             CCValAssign::LocInfo LocInfo,
                             ISD::ArgFlagsTy ArgFlags, CCState &State) {
  SmallVectorImpl<CCValAssign> &Pending = State.getPendingLocs();
  Pending.push_back(CCValAssign::getPending(ValNo, ValVT, LocVT, LocInfo));
  if (!ArgFlags.isInConsecutiveRegsLast())
    return true;
  // All members have arrived.
  bool Float = LocVT.isFloatingPoint();
  ArrayRef<MCPhysReg> Regs = Float ? ArrayRef<MCPhysReg>(FpRegs) : ArrayRef<MCPhysReg>(A64IntRegs);
  unsigned Idx = State.getFirstUnallocated(Regs);
  unsigned N = Pending.size();
  if (!Float && ArgFlags.getNonZeroOrigAlign() >= Align(16) && Idx % 2) {
    ++Idx; // 16-byte aligned integer composite: even register
  }
  SmallVector<CCValAssign, 4> Members(Pending.begin(), Pending.end());
  Pending.clear();
  if (Idx + N <= Regs.size()) {
    for (unsigned I = 0; I < Idx; ++I)
      State.AllocateReg(Regs[I]);
    for (CCValAssign &M : Members) {
      MCRegister R = State.AllocateReg(Regs[Idx++]);
      State.addLoc(CCValAssign::getReg(M.getValNo(), M.getValVT(), R, M.getLocVT(), M.getLocInfo()));
    }
    return true;
  }
  for (MCPhysReg R : Regs)
    State.AllocateReg(R);
  // The members of a `float` HFA keep their memory layout on the stack, two to a slot; the block as a whole takes
  // whole slots. LowerCall and LowerFormalArguments assemble and split the shared slots.
  unsigned MemberSize = LocVT == MVT::f32 ? 4 : 8;
  int64_t Off = State.AllocateStack(alignTo(MemberSize * N, 8),
                                    Align(ArgFlags.getNonZeroOrigAlign() >= Align(16) ? 16 : 8));
  for (CCValAssign &M : Members) {
    State.addLoc(CCValAssign::getMem(M.getValNo(), M.getValVT(), Off, M.getLocVT(), M.getLocInfo()));
    Off += MemberSize;
  }
  return true;
}

#define GET_CALLING_CONV_IMPL
#include "CBCGenCallingConv.inc"

SDValue CBCTargetLowering::PerformDAGCombine(SDNode *N,
                                             DAGCombinerInfo &DCI) const {
  if (N->getOpcode() != ISD::LOAD)
    return SDValue();
  auto *Ld = cast<LoadSDNode>(N);
  EVT MemVT = Ld->getMemoryVT();
  if (Ld->getExtensionType() != ISD::EXTLOAD || Ld->isIndexed() ||
      (MemVT != MVT::i8 && MemVT != MVT::i16) || !Ld->getValueType(0).isInteger())
    return SDValue();
  SelectionDAG &DAG = DCI.DAG;
  SDValue NewLd = DAG.getExtLoad(ISD::ZEXTLOAD, SDLoc(N), Ld->getValueType(0),
                                 Ld->getChain(), Ld->getBasePtr(), MemVT,
                                 Ld->getMemOperand());
  DCI.CombineTo(N, NewLd, NewLd.getValue(1));
  return SDValue(N, 0);
}


CBCTargetLowering::CBCTargetLowering(const TargetMachine &TM,
                                     const CBCSubtarget &STI)
    : TargetLowering(TM, STI), IsAArch64(STI.isAArch64()),
      TailReg(STI.getTailReg()) {
  addRegisterClass(MVT::i32, &CBC::GPRRegClass);
  addRegisterClass(MVT::i64, &CBC::GPRRegClass);
  addRegisterClass(MVT::f32, &CBC::FPRRegClass);
  addRegisterClass(MVT::f64, &CBC::FPRRegClass);
  computeRegisterProperties(STI.getRegisterInfo());
  setTargetDAGCombine(ISD::LOAD);
  // compiler-rt is linked as IR before code generation, so a libcall that only instruction selection introduces
  // (i128 division, conversions) cannot be resolved: have the IR passes expand everything wider than 64 bits.
  setMaxDivRemBitWidthSupported(64);
  setMaxLargeFPConvertBitWidthSupported(64);
  setBooleanContents(ZeroOrOneBooleanContent);
  for (MVT VT : {MVT::i32, MVT::i64, MVT::f32, MVT::f64}) {
    setOperationAction(ISD::LOAD, VT, Legal);
    setOperationAction(ISD::STORE, VT, Legal);
  }
  for (MVT VT : {MVT::i32, MVT::i64}) {
    setLoadExtAction(ISD::EXTLOAD, VT, MVT::i8, Legal);
    setLoadExtAction(ISD::ZEXTLOAD, VT, MVT::i8, Legal);
    setLoadExtAction(ISD::SEXTLOAD, VT, MVT::i8, Legal);
    setTruncStoreAction(VT, MVT::i8, Legal);
    setLoadExtAction(ISD::EXTLOAD, VT, MVT::i16, Legal);
    setLoadExtAction(ISD::ZEXTLOAD, VT, MVT::i16, Legal);
    setLoadExtAction(ISD::SEXTLOAD, VT, MVT::i16, Legal);
    setTruncStoreAction(VT, MVT::i16, Legal);
  }
  // Narrowing an FP value on its way to memory (and widening on the way back) is a conversion, which the 32-bit/64-bit
  // FP store and load instructions do not perform: have the legalizer split it into FP_ROUND + store and load + FP_EXTEND.
  // (Truncating stores default to Legal; without this `*out = (float)double_value` stored the raw 64-bit register.)
  setTruncStoreAction(MVT::f64, MVT::f32, Expand);
  setTruncStoreAction(MVT::f64, MVT::f16, Expand);
  setTruncStoreAction(MVT::f32, MVT::f16, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::f64, MVT::f32, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::f64, MVT::f16, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::f32, MVT::f16, Expand);
  setOperationAction(ISD::ADD, MVT::i32, Legal);
  setOperationAction(ISD::ADD, MVT::i64, Legal);
  setOperationAction(ISD::SUB, MVT::i64, Legal);
  setOperationAction(ISD::AND, MVT::i64, Legal);
  setOperationAction(ISD::OR, MVT::i64, Legal);
  setOperationAction(ISD::XOR, MVT::i64, Legal);
  for (MVT VT : {MVT::i32, MVT::i64}) {
    setOperationAction(ISD::MUL, VT, Legal);
    setOperationAction(ISD::SHL, VT, Legal);
    setOperationAction(ISD::SRL, VT, Legal);
    setOperationAction(ISD::SRA, VT, Legal);
  }
  setOperationAction(ISD::SETCC, MVT::i32, Legal);
  setOperationAction(ISD::SETCC, MVT::i64, Legal);
  setOperationAction(ISD::BR_CC, MVT::i32, Legal);
  setOperationAction(ISD::BR_CC, MVT::i64, Legal);
  setOperationAction(ISD::BRCOND, MVT::Other, Expand);
  for (MVT VT : {MVT::i32, MVT::i64}) {
    setOperationAction(ISD::SELECT, VT, Expand);
    setOperationAction(ISD::SELECT_CC, VT, Legal);
  }
  setOperationAction(ISD::ConstantFP, MVT::f32, Legal);
  setOperationAction(ISD::ConstantFP, MVT::f64, Legal);
  setOperationAction(ISD::GlobalAddress, MVT::i64, Custom);
  for (MVT VT : {MVT::i32, MVT::i64}) {
    setOperationAction(ISD::UMUL_LOHI, VT, Legal);
    setOperationAction(ISD::SMUL_LOHI, VT, Legal);
    setOperationAction(ISD::SDIV, VT, Legal);
    setOperationAction(ISD::UDIV, VT, Legal);
    setOperationAction(ISD::SREM, VT, Legal);
    setOperationAction(ISD::UREM, VT, Legal);
    for (unsigned Opc :
         {ISD::CTPOP, ISD::CTLZ, ISD::CTTZ, ISD::CTLZ_ZERO_POISON,
          ISD::CTTZ_ZERO_POISON, ISD::BSWAP, ISD::BITREVERSE, ISD::ROTL,
          ISD::ROTR, ISD::FSHL, ISD::FSHR})
      setOperationAction(static_cast<unsigned>(Opc), VT, Expand);
  }
  for (MVT VT : {MVT::f32, MVT::f64}) {
    setOperationAction(ISD::FADD, VT, Legal);
    setOperationAction(ISD::FSUB, VT, Legal);
    setOperationAction(ISD::FMUL, VT, Legal);
    setOperationAction(ISD::FDIV, VT, Legal);
    setOperationAction(ISD::FNEG, VT, Legal);
    setOperationAction(ISD::FABS, VT, Legal);
    setOperationAction(ISD::FSQRT, VT, Legal);
    setOperationAction(ISD::SETCC, VT, Legal);
    setOperationAction(ISD::BR_CC, VT, Legal);
    setOperationAction(ISD::SELECT_CC, VT, Legal);
    setOperationAction(ISD::FREM, VT, LibCall);
    setOperationAction(ISD::FMA, VT, LibCall);
    setOperationAction(ISD::FMINNUM, VT, LibCall);
    setOperationAction(ISD::FMAXNUM, VT, LibCall);
    setOperationAction(ISD::FCEIL, VT, LibCall);
    setOperationAction(ISD::FFLOOR, VT, LibCall);
    setOperationAction(ISD::FTRUNC, VT, LibCall);
    setOperationAction(ISD::FROUND, VT, LibCall);
    setOperationAction(ISD::FNEARBYINT, VT, LibCall);
    setOperationAction(ISD::FRINT, VT, LibCall);
    setOperationAction(ISD::FCOPYSIGN, VT, Expand);
    setOperationAction(ISD::SELECT, VT, Expand);
    // The math library functions that LLVM turns into ISD nodes (llvm.sin, llvm.pow, ... also appear without
    // -ffast-math, e.g. for pow with a constant exponent) are calls into libm.
    for (unsigned Opc : {ISD::FSIN, ISD::FCOS, ISD::FTAN, ISD::FASIN, ISD::FACOS,
                         ISD::FATAN, ISD::FATAN2, ISD::FSINH, ISD::FCOSH,
                         ISD::FTANH, ISD::FPOW, ISD::FPOWI, ISD::FEXP, ISD::FEXP2,
                         ISD::FEXP10, ISD::FLOG, ISD::FLOG2, ISD::FLOG10,
                         ISD::FLDEXP, ISD::FCBRT})
      setOperationAction(static_cast<unsigned>(Opc), VT, LibCall);
  }
  setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i64, Custom);
  setOperationAction(ISD::STACKSAVE, MVT::Other, Custom);
  setOperationAction(ISD::STACKSAVE, MVT::i64, Custom);
  setOperationAction(ISD::STACKRESTORE, MVT::Other, Custom);
  setOperationAction(ISD::FRAMEADDR, MVT::i64, Custom);
  for (unsigned Opc : {ISD::SHL_PARTS, ISD::SRL_PARTS, ISD::SRA_PARTS})
    setOperationAction(Opc, MVT::i64, Custom);

  // Engine atomics are seq_cst through $cbc:A*.v for 8–64-bit integers.
  // Default MaxAtomicSizeInBitsSupported is 0 (everything becomes a libcall).
  setMaxAtomicSizeInBitsSupported(64);
  // Default ATOMIC_CMP_SWAP_WITH_SUCCESS is Expand, which assumes CAS returns
  // the old value. CBC CAS returns only a boolean — mark Legal so ISel sees it.
  for (MVT VT : {MVT::i8, MVT::i16, MVT::i32, MVT::i64})
    setOperationAction(ISD::ATOMIC_CMP_SWAP_WITH_SUCCESS, VT, Legal);
}

TargetLowering::AtomicExpansionKind
CBCTargetLowering::shouldExpandAtomicRMWInIR(const AtomicRMWInst *RMW) const {
  unsigned Size = RMW->getType()->getPrimitiveSizeInBits();
  if (Size > 64)
    return AtomicExpansionKind::None; // AtomicExpand emits libcalls by size
  switch (RMW->getOperation()) {
  case AtomicRMWInst::Xchg:
  case AtomicRMWInst::Add:
  case AtomicRMWInst::Sub:
  case AtomicRMWInst::And:
  case AtomicRMWInst::Or:
  case AtomicRMWInst::Xor:
    return AtomicExpansionKind::None;
  default:
    // nand/min/max/FP/wrap/… — expand to cmpxchg; AtomicExpand casts FP.
    return AtomicExpansionKind::CmpXChg;
  }
}

SDValue CBCTargetLowering::LowerReturn(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::OutputArg> &Outs,
    const SmallVectorImpl<SDValue> &OutVals, const SDLoc &DL,
    SelectionDAG &DAG) const {
  SmallVector<CCValAssign, 4> RVLocs;
  CCState CCInfo(CallConv, IsVarArg, DAG.getMachineFunction(), RVLocs,
                 *DAG.getContext());
  CCInfo.AnalyzeReturn(Outs, IsAArch64 ? RetCC_CBC_A64 : RetCC_CBC_X64);
  SDValue Glue;
  bool HasIR1 = false, HasIR2 = false, HasFR0 = false, HasFR1 = false;
  bool HasFR2 = false, HasFR3 = false;
  if (RVLocs.empty() && !RetNoFill) {
    Chain = DAG.getCopyToReg(Chain, DL, CBC::IR1,
                             DAG.getConstant(0, DL, MVT::i64), Glue);
    Glue = Chain.getValue(1);
    HasIR1 = true;
  }
  for (unsigned i = 0; i != RVLocs.size(); ++i) {
    CCValAssign &VA = RVLocs[i];
    Chain = DAG.getCopyToReg(Chain, DL, VA.getLocReg(), OutVals[i], Glue);
    Glue = Chain.getValue(1);
    Register R = VA.getLocReg();
    if (R == CBC::IR1)
      HasIR1 = true;
    else if (R == CBC::IR2)
      HasIR2 = true;
    else if (R == CBC::FR0)
      HasFR0 = true;
    else if (R == CBC::FR1)
      HasFR1 = true;
    else if (R == CBC::FR2)
      HasFR2 = true;
    else if (R == CBC::FR3)
      HasFR3 = true;
  }
  bool FourFloats = HasFR2 || HasFR3; // (FR2/FR3 only exist on AArch64)
  bool FloatRet = !RVLocs.empty() && RVLocs[0].getLocReg() == CBC::FR0;
  // RET/FRET Use both result regs; define any unused half so copies into the
  // second register are not DCE'd for two-register aggregates.
  if (RetNoFill) {
  } else if (FloatRet) {
    if (!HasFR0) {
      Chain = DAG.getCopyToReg(Chain, DL, CBC::FR0,
                               DAG.getConstantFP(0.0, DL, MVT::f64), Glue);
      Glue = Chain.getValue(1);
    }
    if (!HasFR1) {
      Chain = DAG.getCopyToReg(Chain, DL, CBC::FR1,
                               DAG.getConstantFP(0.0, DL, MVT::f64), Glue);
      Glue = Chain.getValue(1);
    }
    if (FourFloats) {
      for (auto [Has, R] : {std::pair(HasFR2, CBC::FR2), std::pair(HasFR3, CBC::FR3)}) {
        if (Has)
          continue;
        Chain = DAG.getCopyToReg(Chain, DL, R, DAG.getConstantFP(0.0, DL, MVT::f64), Glue);
        Glue = Chain.getValue(1);
      }
    }
  } else {
    if (!HasIR1) {
      Chain = DAG.getCopyToReg(Chain, DL, CBC::IR1,
                               DAG.getConstant(0, DL, MVT::i64), Glue);
      Glue = Chain.getValue(1);
    }
    if (!HasIR2) {
      Chain = DAG.getCopyToReg(Chain, DL, CBC::IR2,
                               DAG.getConstant(0, DL, MVT::i64), Glue);
      Glue = Chain.getValue(1);
    }
  }
  // Every register that carries the result is a use of the return (see RET in CBCInstrInfo.td).
  SmallVector<SDValue, 8> RetOps;
  for (CCValAssign &VA : RVLocs)
    RetOps.push_back(DAG.getTargetConstant(VA.getLocReg(), DL, MVT::i32));
  RetOps.push_back(Chain);
  if (Glue.getNode())
    RetOps.push_back(Glue);
  unsigned Opc = FloatRet ? CBC::FRET : CBC::RET;
  return SDValue(DAG.getMachineNode(Opc, DL, MVT::Other, RetOps), 0);
}

SDValue CBCTargetLowering::LowerCall(CallLoweringInfo &CLI,
                                     SmallVectorImpl<SDValue> &InVals) const {
  SelectionDAG &DAG = CLI.DAG;
  SDLoc DL = CLI.DL;
  CLI.IsTailCall = false;
  SmallVector<CCValAssign, 16> ArgLocs;
  CCState CCInfo(CLI.CallConv, CLI.IsVarArg, DAG.getMachineFunction(), ArgLocs,
                 *DAG.getContext());
  CCInfo.AnalyzeCallOperands(CLI.Outs, IsAArch64 ? CC_CBC_A64 : CC_CBC_X64);

  SDValue Chain = CLI.Chain;
  SDValue Glue;
  SmallVector<unsigned, 12> ArgRegs; // physical registers that carry arguments
  MachineRegisterInfo &MRI = DAG.getMachineFunction().getRegInfo();
  // Stack arguments first, then the register arguments: the register copies
  // must be adjacent to the call. The stack words are computed and stored in
  // between otherwise, and a custom inserter (SELECT_*) expanding into
  // several blocks would then leave the argument physical registers live
  // across blocks (machine verifier: "Using an undefined physical register").
  for (unsigned Pass = 0; Pass != 2; ++Pass)
  for (unsigned I = 0; I != ArgLocs.size(); ++I) {
    CCValAssign &VA = ArgLocs[I];
    if (VA.isMemLoc() != (Pass == 0))
      continue;
    SDValue Val = CLI.OutVals[I];
    if (VA.isMemLoc() && CLI.Outs[I].Flags.isByVal()) {
      // The aggregate is copied word by word into the outgoing slots; Val is the address of the source.
      unsigned Size = CLI.Outs[I].Flags.getByValSize();
      unsigned Slot = VA.getLocMemOffset() / 8;
      unsigned Words = (Size + 7) / 8;
      auto *Info = DAG.getMachineFunction().getInfo<CBCMachineFunctionInfo>();
      Info->MaxOutgoingSlots = std::max(Info->MaxOutgoingSlots, Slot + Words);
      for (unsigned W = 0; W != Words; ++W) {
        unsigned Off = W * 8, Left = Size - Off;
        SDValue Word;
        if (Left >= 8) {
          Word = DAG.getLoad(MVT::i64, DL, Chain,
                             DAG.getNode(ISD::ADD, DL, MVT::i64, Val,
                                         DAG.getConstant(Off, DL, MVT::i64)),
                             MachinePointerInfo());
          Chain = Word.getValue(1);
        } else {
          // The last, partial word: assemble exactly `Left` bytes so nothing past the object is read.
          Word = DAG.getConstant(0, DL, MVT::i64);
          unsigned Done = 0;
          for (unsigned Piece : {4u, 2u, 1u}) {
            if (Left - Done < Piece)
              continue;
            MVT PT = Piece == 4 ? MVT::i32 : Piece == 2 ? MVT::i16 : MVT::i8;
            SDValue Part = DAG.getExtLoad(
                ISD::ZEXTLOAD, DL, MVT::i64, Chain,
                DAG.getNode(ISD::ADD, DL, MVT::i64, Val,
                            DAG.getConstant(Off + Done, DL, MVT::i64)),
                MachinePointerInfo(), PT);
            Chain = Part.getValue(1);
            if (Done)
              Part = DAG.getNode(ISD::SHL, DL, MVT::i64, Part,
                                 DAG.getConstant(8 * Done, DL, MVT::i64));
            Word = DAG.getNode(ISD::OR, DL, MVT::i64, Word, Part);
            Done += Piece;
          }
        }
        Register VReg = MRI.createVirtualRegister(&CBC::GPRRegClass);
        Chain = DAG.getCopyToReg(Chain, DL, VReg, Word);
        SDValue Ops[] = {DAG.getRegister(VReg, MVT::i64),
                         DAG.getTargetConstant(Slot + W, DL, MVT::i64), Chain};
        Chain = SDValue(DAG.getMachineNode(CBC::STU64, DL, MVT::Other, Ops), 0);
      }
      Glue = SDValue();
      continue;
    }
    if (VA.isMemLoc()) {
      // The second `float` of a shared slot is stored together with the first.
      if (VA.getLocMemOffset() % 8 == 4)
        continue;
      if (I + 1 != ArgLocs.size() && ArgLocs[I + 1].isMemLoc() &&
          ArgLocs[I + 1].getLocMemOffset() == VA.getLocMemOffset() + 4) {
        auto Bits = [&](SDValue V) {
          return DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i64,
                             DAG.getNode(ISD::BITCAST, DL, MVT::i32, V));
        };
        SDValue Hi = DAG.getNode(ISD::SHL, DL, MVT::i64, Bits(CLI.OutVals[I + 1]),
                                 DAG.getConstant(32, DL, MVT::i64));
        Val = DAG.getNode(ISD::OR, DL, MVT::i64, Bits(Val), Hi);
      }
      if (Val.getValueType() == MVT::i32)
        Val = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i64, Val);
      else if (Val.getValueType() == MVT::f32) {
        Val = DAG.getNode(ISD::BITCAST, DL, MVT::i32, Val);
        Val = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i64, Val);
      } else if (Val.getValueType() == MVT::f64)
        Val = DAG.getNode(ISD::BITCAST, DL, MVT::i64, Val);
      Register VReg = MRI.createVirtualRegister(&CBC::GPRRegClass);
      // Chain only. Gluing this copy to the call as well cycles the scheduler:
      // the call would depend on the copy by glue and on the store by chain,
      // while the store depends on the copy.
      Chain = DAG.getCopyToReg(Chain, DL, VReg, Val);
      unsigned Slot = VA.getLocMemOffset() / 8;
      auto *Info =
          DAG.getMachineFunction().getInfo<CBCMachineFunctionInfo>();
      Info->MaxOutgoingSlots = std::max(Info->MaxOutgoingSlots, Slot + 1);
      SDValue Ops[] = {DAG.getRegister(VReg, MVT::i64),
                       DAG.getTargetConstant(Slot, DL, MVT::i64), Chain};
      Chain = SDValue(DAG.getMachineNode(CBC::STU64, DL, MVT::Other, Ops), 0);
      Glue = SDValue();
      continue;
    }
    ArgRegs.push_back(VA.getLocReg());
    Chain = DAG.getCopyToReg(Chain, DL, VA.getLocReg(), CLI.OutVals[I], Glue);
    Glue = Chain.getValue(1);
  }

  SDValue Callee = CLI.Callee;
  StringRef CalleeName;
  bool ViaNativeTable = false;
  if (auto *G = dyn_cast<GlobalAddressSDNode>(Callee)) {
    const GlobalValue *GV = G->getGlobal();
    // Itanium complete-object constructors are aliases of the base constructor.
    if (const auto *Alias = dyn_cast<GlobalAlias>(GV))
      if (const auto *Fn = dyn_cast<Function>(Alias->getAliaseeObject()))
        GV = Fn;
    CalleeName = GV->getName();
    Callee = DAG.getTargetGlobalAddress(GV, DL, MVT::i64);
    // A function of the product's native part is reached through the host's native table (agents/34): load its
    // address (`ld.native #i`) and call it indirectly; the engine decides interpreted-or-native at run time.
    if (const auto *Fn = dyn_cast<Function>(GV))
      if (Fn->hasFnAttribute("cbc-native-idx")) {
        Callee = SDValue(DAG.getMachineNode(CBC::LD_FNPTR, DL, MVT::i64, Callee), 0);
        ViaNativeTable = true;
      }
  } else if (auto *E = dyn_cast<ExternalSymbolSDNode>(Callee)) {
    const char *Sym = E->getSymbol();
    if (!Sym)
      Sym = "memset";
    CalleeName = Sym;
    Callee = DAG.getTargetExternalSymbol(Sym, MVT::i64);
  }
  bool Indirect = ViaNativeTable ||
                  (CalleeName.empty() && !isa<GlobalAddressSDNode>(CLI.Callee) &&
                   !isa<ExternalSymbolSDNode>(CLI.Callee));

  if (CalleeName == "__cbc_fcb") {
    SDValue V = SDValue(
        DAG.getMachineNode(CBC::LD_FCB, DL, DAG.getVTList(MVT::i64, MVT::Other),
                           Chain),
        0);
    InVals.push_back(V);
    return V.getValue(1);
  }

  /* The nullcheck must sit in __cbc_raise's frame, not the caller's, so a
     region covering the call does not catch the marker. */
  if (CalleeName == "__cbc_nullcheck")
    return SDValue(DAG.getMachineNode(CBC::NULLCHECK, DL, MVT::Other, Chain), 0);

  if (CalleeName == "__cbc_image_base") {
    SDVTList VTs = DAG.getVTList(MVT::i64, MVT::i64, MVT::Other, MVT::Glue);
    SDValue Addr = SDValue(DAG.getMachineNode(CBC::LEA_IMAGE, DL, VTs, Chain), 0);
    InVals.push_back(Addr);
    return Addr.getValue(2);
  }

  // The call names only its callee: the engine does not place or move arguments, it enters the callee with the
  // registers and stack slots LLVM filled in. The register arguments become implicit uses in
  // AdjustInstrPostInstrSelection (the operand list is their classes, 1 = float).
  SmallVector<SDValue, 8> Ops;
  Ops.push_back(Callee);
  Ops.push_back(DAG.getTargetConstant(ArgRegs.size(), DL, MVT::i32));
  for (unsigned R : ArgRegs)
    Ops.push_back(DAG.getTargetConstant(R, DL, MVT::i32));
  // Outgoing stack words of this call (the engine copies exactly these to a native callee).
  Ops.push_back(DAG.getTargetConstant((CCInfo.getStackSize() + 7) / 8, DL, MVT::i32));
  const uint32_t *Mask =
      DAG.getSubtarget().getRegisterInfo()->getCallPreservedMask(
          DAG.getMachineFunction(), CLI.CallConv);
  if (Mask)
    Ops.push_back(DAG.getRegisterMask(Mask));
  Ops.push_back(Chain);
  if (Glue.getNode())
    Ops.push_back(Glue);

  SDVTList VTs = DAG.getVTList(MVT::Other, MVT::Glue);
  unsigned CallOpc = Indirect ? CBC::CALL_INDIRECT : CBC::CALL;
  SDValue Call = SDValue(DAG.getMachineNode(CallOpc, DL, VTs, Ops), 0);
  Chain = Call.getValue(0);
  Glue = Call.getValue(1);

  unsigned IntRet = 0, FloatRetN = 0;
  for (const ISD::InputArg &In : CLI.Ins) {
    Register Reg;
    static const MCPhysReg FRets[] = {CBC::FR0, CBC::FR1, CBC::FR2, CBC::FR3};
    if (In.VT.isFloatingPoint())
      Reg = FRets[FloatRetN++]; // CanLowerReturn limits the count per flavour
    else
      Reg = IntRet++ == 0 ? CBC::IR1 : CBC::IR2;
    SDValue V = DAG.getCopyFromReg(Chain, DL, Reg, In.VT, Glue);
    InVals.push_back(V);
    Chain = V.getValue(1);
    Glue = V.getValue(2);
  }
  return Chain;
}

void CBCTargetLowering::AdjustInstrPostInstrSelection(MachineInstr &MI,
                                                      SDNode *) const {
  if (MI.getOpcode() == CBC::RET || MI.getOpcode() == CBC::FRET) {
    if (RetNoFill)
      for (unsigned I = MI.getNumOperands(); I-- != 0;)
        if (MI.getOperand(I).isReg() && MI.getOperand(I).isImplicit() && MI.getOperand(I).isUse())
          MI.removeOperand(I);
    for (unsigned I = 0, N = MI.getNumOperands(); I != N; ++I)
      if (MI.getOperand(I).isImm())
        MI.addOperand(MachineOperand::CreateReg(MI.getOperand(I).getImm(), /*isDef=*/false, /*isImp=*/true));
    return;
  }
  if ((MI.getOpcode() != CBC::CALL && MI.getOpcode() != CBC::CALL_INDIRECT) ||
      MI.getNumOperands() < 2 || !MI.getOperand(1).isImm())
    return;
  unsigned N = MI.getOperand(1).getImm();
  for (unsigned I = 0; I < N && 2 + I < MI.getNumOperands(); ++I)
    MI.addOperand(MachineOperand::CreateReg(
        MI.getOperand(2 + I).getImm(), /*isDef=*/false, /*isImp=*/true));
  // Results: IR1, IR2, FR0, FR1 (the host C convention; LowerCall reads the ones its type needs).
  for (MCPhysReg R : {CBC::IR1, CBC::IR2, CBC::FR0, CBC::FR1, CBC::FR2, CBC::FR3})
    MI.addOperand(MachineOperand::CreateReg(R, /*isDef=*/true, /*isImp=*/true));
}

SDValue CBCTargetLowering::LowerFormalArguments(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::InputArg> &Ins, const SDLoc &DL,
    SelectionDAG &DAG, SmallVectorImpl<SDValue> &InVals) const {
  MachineFunction &MF = DAG.getMachineFunction();
  SmallVector<CCValAssign, 16> ArgLocs;
  CCState CCInfo(CallConv, IsVarArg, MF, ArgLocs, *DAG.getContext());
  CCInfo.AnalyzeFormalArguments(Ins, IsAArch64 ? CC_CBC_A64 : CC_CBC_X64);
  if (!Ins.empty() && Ins[0].Flags.isSRet() &&
      !MF.getFunction().hasStructRetAttr())
    MF.getInfo<CBCMachineFunctionInfo>()->DemotedSRet = true;
  // The caller's stack-argument pointer is a physical register that is live only on entry. Copy it into a virtual
  // register once, in the entry block: reading the physical register where the argument is used breaks as soon as
  // instruction selection splits the entry block (select diamonds), "Using an undefined physical register".
  SDValue TailVal;
  auto tailBase = [&]() -> SDValue {
    if (!TailVal) {
      Register TailV = MF.getRegInfo().createVirtualRegister(&CBC::GPRRegClass);
      MF.getRegInfo().addLiveIn(TailReg, TailV);
      TailVal = DAG.getCopyFromReg(DAG.getEntryNode(), DL, TailV, MVT::i64);
    }
    return TailVal;
  };
  for (unsigned I = 0; I != ArgLocs.size(); ++I) {
    CCValAssign &VA = ArgLocs[I];
    if (VA.isMemLoc() && Ins[I].Flags.isByVal()) {
      // The parameter is the address of the caller's copy: the incoming stack arguments are the caller's
      // outgoing slots, which the callee may modify (they are dead after the call).
      SDValue Tail = tailBase();
      InVals.push_back(DAG.getNode(ISD::ADD, DL, MVT::i64, Tail,
                                   DAG.getConstant(VA.getLocMemOffset(), DL, MVT::i64)));
      continue;
    }
    if (VA.isMemLoc()) {
      unsigned Off = VA.getLocMemOffset();
      // Stack arguments are read in whole slots; the second `float` of a shared slot is its upper half.
      bool UpperHalf = Off % 8 == 4;
      SDValue Ops[] = {tailBase(), DAG.getTargetConstant(Off & ~7u, DL, MVT::i64), Chain};
      SDNode *Ld =
          DAG.getMachineNode(CBC::LDRAW64, DL, MVT::i64, MVT::Other, Ops);
      SDValue Val = SDValue(Ld, 0);
      if (VA.getValVT() == MVT::i32)
        Val = DAG.getNode(ISD::TRUNCATE, DL, MVT::i32, Val);
      else if (VA.getValVT() == MVT::f64)
        Val = DAG.getNode(ISD::BITCAST, DL, MVT::f64, Val);
      else if (VA.getValVT() == MVT::f32) {
        if (UpperHalf)
          Val = DAG.getNode(ISD::SRL, DL, MVT::i64, Val, DAG.getConstant(32, DL, MVT::i64));
        Val = DAG.getNode(ISD::TRUNCATE, DL, MVT::i32, Val);
        Val = DAG.getNode(ISD::BITCAST, DL, MVT::f32, Val);
      }
      InVals.push_back(Val);
      Chain = SDValue(Ld, 1);
      continue;
    }
    const TargetRegisterClass *RC =
        VA.getLocVT().isFloatingPoint() ? &CBC::FPRRegClass : &CBC::GPRRegClass;
    Register VReg = MF.getRegInfo().createVirtualRegister(RC);
    MF.getRegInfo().addLiveIn(VA.getLocReg(), VReg);
    InVals.push_back(DAG.getCopyFromReg(Chain, DL, VReg, VA.getLocVT()));
  }
  return Chain;
}

MachineBasicBlock *CBCTargetLowering::EmitInstrWithCustomInserter(
    MachineInstr &MI, MachineBasicBlock *MBB) const {
  unsigned Opc = MI.getOpcode();
  const TargetInstrInfo &TII = *MBB->getParent()->getSubtarget().getInstrInfo();
  DebugLoc DL = MI.getDebugLoc();
  MachineFunction *MF = MBB->getParent();
  MachineRegisterInfo &MRI = MF->getRegInfo();

  auto isCmpSwapLoop = [&](unsigned &CasOpc, unsigned &LdOpc,
                           uint64_t &Mask) -> bool {
    switch (Opc) {
    case CBC::ATOMIC_CMP_SWAP_LOOP_8:
      CasOpc = CBC::ATOMIC_CAS_8;
      LdOpc = CBC::ATOMIC_LD_8;
      Mask = 0xff;
      return true;
    case CBC::ATOMIC_CMP_SWAP_LOOP_16:
      CasOpc = CBC::ATOMIC_CAS_16;
      LdOpc = CBC::ATOMIC_LD_16;
      Mask = 0xffff;
      return true;
    case CBC::ATOMIC_CMP_SWAP_LOOP_32:
      CasOpc = CBC::ATOMIC_CAS_32;
      LdOpc = CBC::ATOMIC_LD_32;
      Mask = 0xffffffffu;
      return true;
    case CBC::ATOMIC_CMP_SWAP_LOOP_64:
      CasOpc = CBC::ATOMIC_CAS_64;
      LdOpc = CBC::ATOMIC_LD_64;
      Mask = 0;
      return true;
    default:
      return false;
    }
  };

  unsigned CasOpc = 0, LdOpc = 0;
  uint64_t WidthMask = 0;
  if (isCmpSwapLoop(CasOpc, LdOpc, WidthMask)) {
    // Strong CAS loop: CBC CAS returns only a boolean flag.
    //   loop: flag = CAS; if flag: old=exp, ok=1; done
    //         cur = LD; if (cur&m)==(exp&m): retry; else old=cur, ok=0
    // Use a dedicated LoopBB so the function entry never becomes a loop header
    // (BlockFrequencyInfo asserts on that).
    Register DestOld = MI.getOperand(0).getReg();
    Register DestOk = MI.getOperand(1).getReg();
    Register Ptr = MI.getOperand(2).getReg();
    Register Exp = MI.getOperand(3).getReg();
    Register New = MI.getOperand(4).getReg();

    MachineBasicBlock *LoopBB = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
    MachineBasicBlock *SuccBB = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
    MachineBasicBlock *LoadBB = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
    MachineBasicBlock *FailBB = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
    MachineBasicBlock *DoneBB = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
    MachineFunction::iterator It = ++MBB->getIterator();
    MF->insert(It, LoopBB);
    MF->insert(It, SuccBB);
    MF->insert(It, LoadBB);
    MF->insert(It, FailBB);
    MF->insert(It, DoneBB);
    DoneBB->splice(DoneBB->begin(), MBB, std::next(MI.getIterator()),
                   MBB->end());
    DoneBB->transferSuccessorsAndUpdatePHIs(MBB);

    MBB->addSuccessor(LoopBB);
    LoopBB->addSuccessor(SuccBB);
    LoopBB->addSuccessor(LoadBB);
    SuccBB->addSuccessor(DoneBB);
    LoadBB->addSuccessor(LoopBB);
    LoadBB->addSuccessor(FailBB);
    FailBB->addSuccessor(DoneBB);

    BuildMI(MBB, DL, TII.get(CBC::JMP)).addMBB(LoopBB);

    Register Flag = MRI.createVirtualRegister(&CBC::GPRRegClass);
    Register Zero = MRI.createVirtualRegister(&CBC::GPRRegClass);
    Register One = MRI.createVirtualRegister(&CBC::GPRRegClass);
    BuildMI(LoopBB, DL, TII.get(CBC::MOV64ri), Zero).addImm(0);
    BuildMI(LoopBB, DL, TII.get(CBC::MOV64ri), One).addImm(1);
    BuildMI(LoopBB, DL, TII.get(CasOpc), Flag)
        .addReg(Ptr)
        .addReg(Exp)
        .addReg(New);
    // if flag != 0 → success
    BuildMI(LoopBB, DL, TII.get(CBC::BCC64))
        .addImm(1) // SETNE
        .addReg(Flag)
        .addReg(Zero)
        .addMBB(SuccBB);
    BuildMI(LoopBB, DL, TII.get(CBC::JMP)).addMBB(LoadBB);

    Register OldSucc = MRI.createVirtualRegister(&CBC::GPRRegClass);
    Register OkSucc = MRI.createVirtualRegister(&CBC::GPRRegClass);
    BuildMI(SuccBB, DL, TII.get(CBC::MOV64rr), OldSucc).addReg(Exp);
    BuildMI(SuccBB, DL, TII.get(CBC::MOV64rr), OkSucc).addReg(One);
    BuildMI(SuccBB, DL, TII.get(CBC::JMP)).addMBB(DoneBB);

    Register Cur = MRI.createVirtualRegister(&CBC::GPRRegClass);
    BuildMI(LoadBB, DL, TII.get(LdOpc), Cur).addReg(Ptr);
    Register CmpL = Cur;
    Register CmpR = Exp;
    if (WidthMask) {
      Register MaskReg = MRI.createVirtualRegister(&CBC::GPRRegClass);
      Register MaskedCur = MRI.createVirtualRegister(&CBC::GPRRegClass);
      Register MaskedExp = MRI.createVirtualRegister(&CBC::GPRRegClass);
      BuildMI(LoadBB, DL, TII.get(CBC::MOV64ri), MaskReg).addImm(WidthMask);
      BuildMI(LoadBB, DL, TII.get(CBC::AND64rr), MaskedCur)
          .addReg(Cur)
          .addReg(MaskReg);
      BuildMI(LoadBB, DL, TII.get(CBC::AND64rr), MaskedExp)
          .addReg(Exp)
          .addReg(MaskReg);
      CmpL = MaskedCur;
      CmpR = MaskedExp;
    }
    // if (cur & mask) == (exp & mask) → another thread wrote expected back; retry
    BuildMI(LoadBB, DL, TII.get(CBC::BCC64))
        .addImm(0) // SETEQ
        .addReg(CmpL)
        .addReg(CmpR)
        .addMBB(LoopBB);
    BuildMI(LoadBB, DL, TII.get(CBC::JMP)).addMBB(FailBB);

    Register OldFail = MRI.createVirtualRegister(&CBC::GPRRegClass);
    Register OkFail = MRI.createVirtualRegister(&CBC::GPRRegClass);
    BuildMI(FailBB, DL, TII.get(CBC::MOV64rr), OldFail).addReg(Cur);
    BuildMI(FailBB, DL, TII.get(CBC::MOV64rr), OkFail).addReg(Zero);
    BuildMI(FailBB, DL, TII.get(CBC::JMP)).addMBB(DoneBB);

    BuildMI(*DoneBB, DoneBB->begin(), DL, TII.get(TargetOpcode::PHI), DestOk)
        .addReg(OkSucc)
        .addMBB(SuccBB)
        .addReg(OkFail)
        .addMBB(FailBB);
    BuildMI(*DoneBB, DoneBB->begin(), DL, TII.get(TargetOpcode::PHI), DestOld)
        .addReg(OldSucc)
        .addMBB(SuccBB)
        .addReg(OldFail)
        .addMBB(FailBB);
    MI.eraseFromParent();
    return DoneBB;
  }

  if (Opc != CBC::SELECT_GPR && Opc != CBC::SELECT_FPR &&
      Opc != CBC::SELECT_FPR_I)
    report_fatal_error("CBC custom inserter: unexpected instruction");
  bool ResFloat = Opc != CBC::SELECT_GPR;
  bool CmpFloat = Opc == CBC::SELECT_FPR;
  Register Dest = MI.getOperand(0).getReg();
  MachineBasicBlock *TBB = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
  MachineBasicBlock *FBB = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
  MachineBasicBlock *Join = MF->CreateMachineBasicBlock(MBB->getBasicBlock());
  MachineFunction::iterator It = ++MBB->getIterator();
  MF->insert(It, TBB);
  MF->insert(It, FBB);
  MF->insert(It, Join);
  Join->splice(Join->begin(), MBB, std::next(MI.getIterator()), MBB->end());
  Join->transferSuccessorsAndUpdatePHIs(MBB);
  MBB->addSuccessor(TBB);
  MBB->addSuccessor(FBB);
  TBB->addSuccessor(Join);
  FBB->addSuccessor(Join);
  const TargetRegisterClass *RC =
      ResFloat ? &CBC::FPRRegClass : &CBC::GPRRegClass;
  Register TT = MRI.createVirtualRegister(RC);
  Register FF = MRI.createVirtualRegister(RC);
  unsigned MoveOpc = ResFloat ? CBC::FMOV64rr : CBC::MOV64rr;
  if (CmpFloat) {
    bool F32 = MI.getOperand(6).getImm() != 0;
    BuildMI(MBB, DL, TII.get(CBC::BCCF))
        .addImm(MI.getOperand(1).getImm())
        .addReg(MI.getOperand(2).getReg())
        .addReg(MI.getOperand(3).getReg())
        .addImm(F32 ? 1 : 0)
        .addMBB(TBB);
  } else {
    // SELECT_GPR / SELECT_FPR_I: ops are dest, cc, l, r, t, f, w32
    bool W32 = MI.getOperand(6).getImm() != 0; // SELECT_GPR and SELECT_FPR_I
    BuildMI(MBB, DL, TII.get(W32 ? CBC::BCC32 : CBC::BCC64))
        .addImm(MI.getOperand(1).getImm())
        .addReg(MI.getOperand(2).getReg())
        .addReg(MI.getOperand(3).getReg())
        .addMBB(TBB);
  }
  BuildMI(MBB, DL, TII.get(CBC::JMP)).addMBB(FBB);
  BuildMI(TBB, DL, TII.get(MoveOpc), TT).addReg(MI.getOperand(4).getReg());
  BuildMI(TBB, DL, TII.get(CBC::JMP)).addMBB(Join);
  BuildMI(FBB, DL, TII.get(MoveOpc), FF).addReg(MI.getOperand(5).getReg());
  BuildMI(FBB, DL, TII.get(CBC::JMP)).addMBB(Join);
  BuildMI(*Join, Join->begin(), DL, TII.get(TargetOpcode::PHI), Dest)
      .addReg(TT)
      .addMBB(TBB)
      .addReg(FF)
      .addMBB(FBB);
  MI.eraseFromParent();
  return Join;
}

std::pair<unsigned, const TargetRegisterClass *>
CBCTargetLowering::getRegForInlineAsmConstraint(const TargetRegisterInfo *TRI,
                                                StringRef Constraint,
                                                MVT VT) const {
  if (Constraint == "r") {
    if (VT == MVT::i64 || VT == MVT::i32 || VT == MVT::i16 || VT == MVT::i8 ||
        VT == MVT::i1)
      return std::make_pair(0U, &CBC::GPRRegClass);
  }
  if (Constraint == "f") {
    if (VT == MVT::f64 || VT == MVT::f32)
      return std::make_pair(0U, &CBC::FPRRegClass);
  }
  return TargetLowering::getRegForInlineAsmConstraint(TRI, Constraint, VT);
}

Register CBCTargetLowering::getExceptionPointerRegister(
    ExceptionHandling, const Constant *) const {
  return CBC::IRACC;
}

Register CBCTargetLowering::getExceptionSelectorRegister(
    ExceptionHandling, const Constant *) const {
  return CBC::IR12;
}

EVT CBCTargetLowering::getSetCCResultType(const DataLayout &,
                                          LLVMContext &Context, EVT VT) const {
  if (VT.isVector())
    return EVT::getVectorVT(Context, MVT::i64, VT.getVectorElementCount());
  return MVT::i64;
}

bool CBCTargetLowering::CanLowerReturn(
    CallingConv::ID CallConv, MachineFunction &MF, bool IsVarArg,
    const SmallVectorImpl<ISD::OutputArg> &Outs, LLVMContext &Context,
    const Type *) const {
  SmallVector<CCValAssign, 16> RVLocs;
  CCState CCInfo(CallConv, IsVarArg, MF, RVLocs, Context);
  return CCInfo.CheckReturn(Outs, IsAArch64 ? RetCC_CBC_A64 : RetCC_CBC_X64);
}

static unsigned allocaAlignLog(uint64_t Align) {
  if (Align <= 16)
    return 4;
  if (Align > 4096 || !isPowerOf2_64(Align))
    report_fatal_error("CBC alloca alignment must be a power of two up to 4096");
  return Log2_64(Align);
}

SDValue CBCTargetLowering::LowerOperation(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  switch (Op.getOpcode()) {
  case ISD::DYNAMIC_STACKALLOC: {
    SDValue Size = Op.getOperand(1);
    unsigned Log = allocaAlignLog(
        cast<ConstantSDNode>(Op.getOperand(2))->getZExtValue());
    SDValue AllocOps[] = {Size, DAG.getTargetConstant(Log, DL, MVT::i32),
                          Op.getOperand(0)};
    return SDValue(DAG.getMachineNode(CBC::ALLOCA, DL, MVT::i64, MVT::Other,
                                      AllocOps),
                   0);
  }
  case ISD::STACKSAVE: {
    SDValue SaveOps[] = {Op.getOperand(0)};
    return SDValue(DAG.getMachineNode(CBC::STACKSAVE, DL, MVT::i64, MVT::Other,
                                      SaveOps),
                   0);
  }
  case ISD::STACKRESTORE:
    return SDValue(DAG.getMachineNode(CBC::STACKRESTORE, DL, MVT::Other,
                                      Op.getOperand(1), Op.getOperand(0)),
                   0);
  case ISD::FRAMEADDR:
    return DAG.getConstant(0, DL, MVT::i64);
  case ISD::SHL_PARTS:
  case ISD::SRL_PARTS:
  case ISD::SRA_PARTS: {
    SDValue Lo, Hi;
    expandShiftParts(Op.getNode(), Lo, Hi, DAG);
    return DAG.getMergeValues({Lo, Hi}, SDLoc(Op));
  }
  default:
    break;
  }
  if (Op.getOpcode() != ISD::GlobalAddress)
    return SDValue();
  auto *G = cast<GlobalAddressSDNode>(Op);
  if (G->getOffset() != 0)
    report_fatal_error("CBC function address offsets are not implemented yet");
  const GlobalValue *GV = G->getGlobal();
  // Itanium complete-object destructors are aliases to the base destructor.
  // CBCLowerGlobals only rewrites GlobalVariables, so the alias reaches isel.
  if (const auto *Alias = dyn_cast<GlobalAlias>(GV)) {
    if (const GlobalObject *Obj = Alias->getAliaseeObject())
      if (isa<Function>(Obj))
        GV = Obj;
  }
  if (!isa<Function>(GV))
    report_fatal_error("CBC data addresses must be lowered before instruction selection");
  SDValue TGA = DAG.getTargetGlobalAddress(GV, DL, MVT::i64);
  return SDValue(DAG.getMachineNode(CBC::LD_FNPTR, DL, MVT::i64, TGA), 0);
}
