#include "CBC.h"
#include "CBCFileWriter.h"
#include "CBCSubtarget.h"
#include "CBCTargetMachine.h"
#include "MCTargetDesc/CBCEncoding.h"
#include "MCTargetDesc/CBCOpcodes.h"
#include "TargetInfo/CBCTargetInfo.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetLoweringObjectFile.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/Support/FileSystem.h"
#include <mutex>
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Metadata.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"

using namespace llvm;

static cl::opt<std::string> PrintOpcodeStats(
    "cbc-print-opcode-stats",
    cl::desc("Write the count and encoded bytes of every CBC opcode (before "
             "branch widening) and a histogram of encoded instruction sizes to this file"),
    cl::init(""), cl::Hidden);

static cl::opt<std::string> PrintInstructions(
    "cbc-print-instructions",
    cl::desc("Write every encoded CBC instruction to this file: per method an `F` line, per basic block a `B` line "
             "with the successors, per instruction an `I` line with the encoded size, the opcode and the operands"),
    cl::init(""), cl::Hidden);

namespace llvm {
cl::opt<unsigned> CBCNameOperandBytes(
    "cbc-name-operand-bytes", cl::Hidden, cl::init(0),
    cl::desc("Width of the padded ULEB that call.c / ld.fnptr use for the callee's name (3, 4 or 5; offsets below "
             "2 MiB, 256 MiB, 32 GiB). 0 chooses the narrowest width that fits the image"));
}

namespace {
/// Opcode statistics for -cbc-print-opcode-stats, dumped when the process exits.
struct OpcodeStats {
  std::mutex Lock;
  StringMap<std::pair<uint64_t, uint64_t>> PerOpcode;
  uint64_t BySize[64] = {};
  StringMap<uint64_t> NameRefs; // call.c / ld.fnptr operands: how often each name is referenced
  void addName(StringRef Name) {
    std::lock_guard<std::mutex> G(Lock);
    ++NameRefs[Name];
  }
  void add(StringRef Name, uint64_t Bytes) {
    std::lock_guard<std::mutex> G(Lock);
    auto &E = PerOpcode[Name];
    ++E.first;
    E.second += Bytes;
    ++BySize[std::min<uint64_t>(Bytes, 63)];
  }
  void dump() {
    if (PrintOpcodeStats.empty() || PerOpcode.empty())
      return;
    std::error_code EC;
    raw_fd_ostream OS(PrintOpcodeStats, EC, sys::fs::OF_Text);
    if (EC)
      return;
    for (auto &KV : PerOpcode)
      OS << "op\t" << KV.getKey() << '\t' << KV.getValue().first << '\t' << KV.getValue().second << '\n';
    for (auto &KV : NameRefs)
      OS << "ref\t" << KV.getKey() << '\t' << KV.getValue() << '\n';
    for (unsigned I = 0; I < 64; ++I)
      if (BySize[I])
        OS << "size\t" << I << '\t' << BySize[I] << '\n';
  }
};
OpcodeStats &opcodeStats() {
  static OpcodeStats S;
  return S;
}
} // namespace

namespace {
class CBCAsmPrinter : public AsmPrinter {
  std::vector<CBCCompiledMethod> Methods;
  /// Width of the padded ULEB of a callee name (call.c / ld.fnptr); chosen once, before the first method is encoded.
  unsigned NameBytes = 0;

  /// An upper bound of the string pool up to and including the last name that `call.c` / `ld.fnptr` refer to: the
  /// writer (CBCFileWriter) puts every method name, every referenced name and the header strings first, ahead of
  /// the data image and the code. The bound adds the length of every function name that can be in that prefix (a
  /// local method of a short-names image counts as its token), a length prefix and a margin per string, the
  /// native list and a fixed amount for the strings that only the lowering knows (runtime helpers, entry type).
  static uint64_t poolPrefixBound(const Module &M) {
    const bool Short = M.getModuleFlag("cbc-short-names") != nullptr;
    auto Str = [](uint64_t Len) { return Len + 8; };
    uint64_t B = 1 << 16;
    for (const Function &F : M) {
      if (F.isIntrinsic())
        continue;
      if (F.isDeclaration()) {
        if (!F.use_empty())
          B += Str(F.getName().size());
        continue;
      }
      bool Keep = !Short || F.getName() == "__cbc_lib_start" || F.getName() == "main" ||
                  F.getName() == "__cbc_main" ||
                  (!F.hasLocalLinkage() && F.getVisibility() == GlobalValue::DefaultVisibility) ||
                  F.hasFnAttribute("cbc-export");
      B += Str(Keep ? F.getName().size() : 8);
    }
    for (const GlobalAlias &A : M.aliases())
      B += Str(A.getName().size());
    for (const GlobalIFunc &I : M.ifuncs())
      B += Str(I.getName().size());
    for (StringRef Name : {"cbc.natives", "cbc.aotDeps"})
      if (NamedMDNode *MD = M.getNamedMetadata(Name))
        for (MDNode *Node : MD->operands())
          for (const MDOperand &Op : Node->operands())
            if (auto *S = dyn_cast<MDString>(Op))
              B += Str(S->getString().size());
    return B;
  }

  /// The width of the callee-name operand: the option when it is given, else the narrowest ULEB that holds every
  /// offset below the bound (7 bits per byte).
  unsigned nameBytes(const Module &M) {
    if (NameBytes)
      return NameBytes;
    if (CBCNameOperandBytes) {
      NameBytes = std::min(std::max<unsigned>(CBCNameOperandBytes, 1u), 5u);
      return NameBytes;
    }
    uint64_t B = poolPrefixBound(M);
    NameBytes = B < (1ull << 21) ? 3 : B < (1ull << 28) ? 4 : 5;
    return NameBytes;
  }
  void appendULEB(SmallVectorImpl<char> &Buf, uint64_t N) {
    while (true) {
      uint8_t B = N & 0x7F;
      N >>= 7;
      if (N)
        Buf.push_back(static_cast<char>(B | 0x80));
      else {
        Buf.push_back(static_cast<char>(B));
        return;
      }
    }
  }

  /// True when cbc.image MD has a non-zero SizeBytes (same predicate as
  /// CBCFileWriter). Data.image occupies FRef 0 when present.
  /// Do not use AsmPrinter::MF here: CBC runOnMachineFunction shadows that
  /// member and never installs it on the non-text path.
  static bool moduleHasImage(const Module *M) {
    if (!M)
      return false;
    NamedMDNode *MD = M->getNamedMetadata("cbc.image");
    if (!MD || !MD->getNumOperands())
      return false;
    MDNode *Node = MD->getOperand(0);
    if (!Node->getNumOperands())
      return false;
    auto *CAM = dyn_cast<ConstantAsMetadata>(Node->getOperand(0));
    if (!CAM)
      return false;
    return cast<ConstantInt>(CAM->getValue())->getZExtValue() != 0;
  }

  /// Field-ref index of $cbc:A{8,16,32,64}.v (after Data.image when present).
  static unsigned atomicFieldRef(const Module *M, unsigned WidthBits) {
    unsigned Base = moduleHasImage(M) ? 1 : 0;
    switch (WidthBits) {
    case 8:
      return Base + 0;
    case 16:
      return Base + 1;
    case 32:
      return Base + 2;
    case 64:
      return Base + 3;
    default:
      report_fatal_error("CBC atomic width must be 8/16/32/64");
    }
  }

  bool encodeAtomic(const MachineInstr &MI, SmallVectorImpl<char> &Buf) {
    unsigned Opc = MI.getOpcode();
    unsigned IsaOpc = 0;
    unsigned Width = 0;
    bool IsStore = false;
    bool IsCas = false;
    bool IsFetch = false;
    auto match = [&](unsigned W, unsigned LD, unsigned ST, unsigned CAS,
                     unsigned XCHG, unsigned FADD, unsigned FSUB, unsigned FAND,
                     unsigned FOR, unsigned FXOR) {
      if (Opc == LD) {
        IsaOpc = CBCISA::AtomicLoad;
        Width = W;
        return true;
      }
      if (Opc == ST) {
        IsaOpc = CBCISA::AtomicStore;
        Width = W;
        IsStore = true;
        return true;
      }
      if (Opc == CAS) {
        IsaOpc = CBCISA::CAS;
        Width = W;
        IsCas = true;
        return true;
      }
      if (Opc == XCHG) {
        IsaOpc = CBCISA::Swap;
        Width = W;
        IsFetch = true;
        return true;
      }
      if (Opc == FADD) {
        IsaOpc = CBCISA::AtomicFetchAdd;
        Width = W;
        IsFetch = true;
        return true;
      }
      if (Opc == FSUB) {
        IsaOpc = CBCISA::AtomicFetchSub;
        Width = W;
        IsFetch = true;
        return true;
      }
      if (Opc == FAND) {
        IsaOpc = CBCISA::AtomicFetchAnd;
        Width = W;
        IsFetch = true;
        return true;
      }
      if (Opc == FOR) {
        IsaOpc = CBCISA::AtomicFetchOr;
        Width = W;
        IsFetch = true;
        return true;
      }
      if (Opc == FXOR) {
        IsaOpc = CBCISA::AtomicFetchXor;
        Width = W;
        IsFetch = true;
        return true;
      }
      return false;
    };
    if (!match(8, CBC::ATOMIC_LD_8, CBC::ATOMIC_ST_8, CBC::ATOMIC_CAS_8,
               CBC::ATOMIC_XCHG_8, CBC::ATOMIC_FADD_8, CBC::ATOMIC_FSUB_8,
               CBC::ATOMIC_FAND_8, CBC::ATOMIC_FOR_8, CBC::ATOMIC_FXOR_8) &&
        !match(16, CBC::ATOMIC_LD_16, CBC::ATOMIC_ST_16, CBC::ATOMIC_CAS_16,
               CBC::ATOMIC_XCHG_16, CBC::ATOMIC_FADD_16, CBC::ATOMIC_FSUB_16,
               CBC::ATOMIC_FAND_16, CBC::ATOMIC_FOR_16, CBC::ATOMIC_FXOR_16) &&
        !match(32, CBC::ATOMIC_LD_32, CBC::ATOMIC_ST_32, CBC::ATOMIC_CAS_32,
               CBC::ATOMIC_XCHG_32, CBC::ATOMIC_FADD_32, CBC::ATOMIC_FSUB_32,
               CBC::ATOMIC_FAND_32, CBC::ATOMIC_FOR_32, CBC::ATOMIC_FXOR_32) &&
        !match(64, CBC::ATOMIC_LD_64, CBC::ATOMIC_ST_64, CBC::ATOMIC_CAS_64,
               CBC::ATOMIC_XCHG_64, CBC::ATOMIC_FADD_64, CBC::ATOMIC_FSUB_64,
               CBC::ATOMIC_FAND_64, CBC::ATOMIC_FOR_64, CBC::ATOMIC_FXOR_64))
      return false;

    const MachineFunction *MFunc = MI.getMF();
    const Module *Mod =
        MFunc ? MFunc->getFunction().getParent() : nullptr;
    unsigned FRef = atomicFieldRef(Mod, Width);
    Buf.push_back(static_cast<char>(IsaOpc));
    if (IsStore) {
      // 66 [s:p] uleb(f)
      unsigned S = cbcEncodeReg(MI.getOperand(0).getReg());
      unsigned P = cbcEncodeReg(MI.getOperand(1).getReg());
      Buf.push_back(static_cast<char>((S << 4) | (P & 0xF)));
    } else if (IsCas) {
      // 67 [d:p] [exp:new] uleb(f)
      unsigned D = cbcEncodeReg(MI.getOperand(0).getReg());
      unsigned P = cbcEncodeReg(MI.getOperand(1).getReg());
      unsigned Exp = cbcEncodeReg(MI.getOperand(2).getReg());
      unsigned New = cbcEncodeReg(MI.getOperand(3).getReg());
      Buf.push_back(static_cast<char>((D << 4) | (P & 0xF)));
      Buf.push_back(static_cast<char>((Exp << 4) | (New & 0xF)));
    } else if (IsFetch) {
      // 68..6D [d:p] [s:0] uleb(f)
      unsigned D = cbcEncodeReg(MI.getOperand(0).getReg());
      unsigned P = cbcEncodeReg(MI.getOperand(1).getReg());
      unsigned S = cbcEncodeReg(MI.getOperand(2).getReg());
      Buf.push_back(static_cast<char>((D << 4) | (P & 0xF)));
      Buf.push_back(static_cast<char>((S << 4) | 0));
    } else {
      // 65 [d:p] uleb(f)
      unsigned D = cbcEncodeReg(MI.getOperand(0).getReg());
      unsigned P = cbcEncodeReg(MI.getOperand(1).getReg());
      Buf.push_back(static_cast<char>((D << 4) | (P & 0xF)));
    }
    appendULEB(Buf, FRef);
    return true;
  }

  /// A name that the file writer resolves to a string-pool offset: the operand of `call.c` / `ld.fnptr` is a ULEB
  /// that is written as a placeholder of NameBytes bytes here and patched in place (a ULEB may be padded), so the
  /// code size does not depend on the pool layout.
  struct NameReloc {
    uint32_t Offset; // of the placeholder bytes, relative to the start of the encoded instruction
    std::string Name;
  };
  std::optional<NameReloc> PendingReloc;

  void appendNamePlaceholder(SmallVectorImpl<char> &Buf, StringRef Name) {
    PendingReloc = NameReloc{static_cast<uint32_t>(Buf.size()), Name.str()};
    for (unsigned I = 1; I < NameBytes; ++I)
      Buf.push_back(static_cast<char>(0x80));
    Buf.push_back(0);
  }

  void encodeFnPtr(const MachineInstr &MI, SmallVectorImpl<char> &Buf) {
    const GlobalValue *GV = nullptr;
    Register Dest;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isGlobal())
        GV = MO.getGlobal();
      else if (MO.isReg() && !MO.isImplicit() && MO.isDef())
        Dest = MO.getReg();
    }
    if (!GV || !Dest)
      report_fatal_error("CBC ld.fnptr is missing its operand");
    // `ld.native dst, #i`: a symbol of the product's native part, by number (agents/30).
    if (const auto *F = dyn_cast<Function>(GV))
      if (F->hasFnAttribute("cbc-native-idx")) {
        unsigned Idx = 0;
        if (F->getFnAttribute("cbc-native-idx").getValueAsString().getAsInteger(10, Idx))
          report_fatal_error("CBC: bad cbc-native-idx on " + F->getName());
        Buf.push_back(CBCISA::RegSymGroup);
        Buf.push_back(static_cast<char>((CBCISA::SymLoadNative << 4) |
                                        (cbcEncodeReg(Dest) & 0xF)));
        appendULEB(Buf, Idx);
        return;
      }
    Buf.push_back(CBCISA::RegSymGroup);
    Buf.push_back(static_cast<char>((CBCISA::SymLoadFuncPtr << 4) |
                                    (cbcEncodeReg(Dest) & 0xF)));
    appendNamePlaceholder(Buf, GV->getName());
  }

  /// `call.c.indirect target`: arguments and the stack slots are already where the callee expects them.
  void encodeIndirect(const MachineInstr &MI, SmallVectorImpl<char> &Buf) {
    Register Tgt;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && !MO.isImplicit() && !MO.isDef()) {
        Tgt = MO.getReg();
        break;
      }
    }
    if (!Tgt)
      report_fatal_error("CBC call.c.indirect is missing its target");
    Buf.push_back(CBCISA::CallCIndirect);
    Buf.push_back(static_cast<char>((cbcEncodeReg(Tgt) & 0xF) << 4));
    appendULEB(Buf, callStackWords(MI));
  }

  /// The outgoing stack words of a call: the immediate that follows the register list (see LowerCall).
  static unsigned callStackWords(const MachineInstr &MI) {
    unsigned N = MI.getOperand(1).getImm();
    return MI.getOperand(2 + N).getImm();
  }

  /// `call.c @name`: the callee is found by linkage name when the image is loaded.
  void encodeCall(const MachineInstr &MI, SmallVectorImpl<char> &Buf) {
    StringRef Name;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isGlobal())
        Name = MO.getGlobal()->getName();
      else if (MO.isSymbol())
        Name = MO.getSymbolName();
    }
    if (Name.empty())
      report_fatal_error("CBC call is missing its callee");
    Buf.push_back(CBCISA::CallC);
    appendNamePlaceholder(Buf, Name);
    appendULEB(Buf, callStackWords(MI));
  }

  std::vector<uint32_t> StatePoints;

  void encodeMI(const MachineInstr &MI, SmallVectorImpl<char> &Buf) {
    if (MI.getOpcode() == CBC::CALL) {
      encodeCall(MI, Buf);
      return;
    }
    if (MI.getOpcode() == CBC::CALL_INDIRECT) {
      encodeIndirect(MI, Buf);
      return;
    }
    if (MI.getOpcode() == CBC::LD_FNPTR) {
      encodeFnPtr(MI, Buf);
      return;
    }
    if (encodeAtomic(MI, Buf))
      return;
    MCInst Inst;
    Inst.setOpcode(MI.getOpcode());
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg()) {
        if (!MO.isImplicit())
          Inst.addOperand(MCOperand::createReg(MO.getReg()));
      } else if (MO.isImm())
        Inst.addOperand(MCOperand::createImm(MO.getImm()));
      else if (!MO.isMBB()) {
        std::string Msg;
        raw_string_ostream OS(Msg);
        OS << "CBC operand lowering is not implemented yet: ";
        MI.print(OS);
        report_fatal_error(StringRef(Msg));
      }
    }
    encodeCBCInst(Inst, Buf);
  }

  std::unique_ptr<raw_fd_ostream> InstDump;

  struct Encoded {
    SmallVector<char, 16> Bytes;
    const MachineInstr *MI = nullptr;
    const MachineBasicBlock *MBB = nullptr;
    const MachineBasicBlock *Target = nullptr;
    int DispOff = -1;
    bool IsCall = false;
    std::optional<NameReloc> Reloc;
    /// Generic Bcc: low 4 bits of the displacement sit in the low nibble of
    /// the byte before DispOff, and the high part is the s16/s32 at DispOff.
    bool SplitDisp = false;
    /// WidePrefix (0x13): displacement is s32 instead of s16.
    bool Wide = false;
  };

  void dumpInstructions(const MachineFunction &MF, ArrayRef<Encoded> Pieces);

  static void widenBranch(Encoded &E) {
    SmallVector<char, 16> W;
    W.push_back(0x13);
    W.append(E.Bytes.begin(), E.Bytes.begin() + E.DispOff);
    W.append(4, 0);
    E.DispOff = E.DispOff + 1;
    E.Bytes = std::move(W);
    E.Wide = true;
  }

  static void patchDisp(Encoded &E, int32_t Delta) {
    if (E.SplitDisp) {
      unsigned Lo = static_cast<unsigned>(Delta) & 0xF;
      int32_t Hi = Delta >> 4;
      E.Bytes[E.DispOff - 1] =
          static_cast<char>((E.Bytes[E.DispOff - 1] & 0xF0) | Lo);
      unsigned N = E.Wide ? 4 : 2;
      for (unsigned I = 0; I < N; ++I)
        E.Bytes[E.DispOff + I] = static_cast<char>((Hi >> (8 * I)) & 0xFF);
      return;
    }
    unsigned N = E.Wide ? 4 : 2;
    for (unsigned I = 0; I < N; ++I)
      E.Bytes[E.DispOff + I] = static_cast<char>((Delta >> (8 * I)) & 0xFF);
  }

  static bool dispFits(const Encoded &E, int32_t Delta) {
    if (E.Wide)
      return true;
    if (E.SplitDisp)
      return Delta >= -(1 << 19) && Delta < (1 << 19);
    return Delta >= -32768 && Delta <= 32767;
  }

  Encoded encodePiece(const MachineInstr &MI, const MachineBasicBlock &MBB) {
    Encoded E;
    E.MI = &MI;
    E.MBB = &MBB;
    SmallVector<char, 16> Tmp;
    PendingReloc.reset();
    encodeMI(MI, Tmp);
    E.Bytes.assign(Tmp.begin(), Tmp.end());
    if (!PrintOpcodeStats.empty())
      opcodeStats().add(MI.getMF()->getSubtarget().getInstrInfo()->getName(MI.getOpcode()), E.Bytes.size());
    E.Reloc = std::move(PendingReloc);
    PendingReloc.reset();
    if (E.Reloc && !PrintOpcodeStats.empty())
      opcodeStats().addName(E.Reloc->Name);
    E.IsCall = MI.getOpcode() == CBC::CALL ||
               MI.getOpcode() == CBC::CALL_INDIRECT;
    if (MI.getOpcode() == CBC::JMP || MI.getOpcode() == CBC::BCC32 ||
        MI.getOpcode() == CBC::BCC64 || MI.getOpcode() == CBC::BCCF) {
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isMBB()) {
          E.Target = MO.getMBB();
          E.DispOff = E.Bytes.size() - 2;
          E.SplitDisp = MI.getOpcode() == CBC::BCCF;
          break;
        }
      }
    }
    return E;
  }

public:
  CBCAsmPrinter(TargetMachine &TM, std::unique_ptr<MCStreamer> Streamer)
      : AsmPrinter(TM, std::move(Streamer)) {}
  StringRef getPassName() const override { return "CBC Assembly Printer"; }

  void emitFunctionBodyStart() override {
    if (!OutStreamer->hasRawTextSupport())
      return;
    unsigned Uses = 0;
    unsigned IMask = 0;
    for (const MachineBasicBlock &B : *MF) {
      for (const MachineInstr &MI : B) {
        unsigned Opc = MI.getOpcode();
        if (Opc == CBC::ALLOCA || Opc == CBC::STACKSAVE ||
            Opc == CBC::STACKRESTORE)
          Uses = 1;
        for (const MachineOperand &MO : MI.operands())
          if (MO.isReg() && MO.getReg() == CBC::IR13)
            IMask |= 1u << 5;
      }
    }
    OutStreamer->emitRawComment("CBC method " + MF->getName());
    OutStreamer->emitRawComment(
        "cbc-frame untypedmem=" + Twine(MF->getFrameInfo().getStackSize()) +
        " usesalloca=" + Twine(Uses) + " irmask=" + Twine(IMask));
  }

  void emitInstruction(const MachineInstr *MI) override {
    if (MI->getOpcode() == CBC::CALL) {
      StringRef Name;
      for (const MachineOperand &MO : MI->operands()) {
        if (MO.isGlobal())
          Name = MO.getGlobal()->getName();
        else if (MO.isSymbol())
          Name = MO.getSymbolName();
      }
      OutStreamer->emitRawComment("call.c " + Name);
      return;
    }
    MCInst Inst;
    Inst.setOpcode(MI->getOpcode());
    for (const MachineOperand &MO : MI->operands()) {
      if (MO.isReg()) {
        if (!MO.isImplicit())
          Inst.addOperand(MCOperand::createReg(MO.getReg()));
      } else if (MO.isImm())
        Inst.addOperand(MCOperand::createImm(MO.getImm()));
      else
        report_fatal_error("CBC operand lowering is not implemented yet");
    }
    EmitToStreamer(*OutStreamer, Inst);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (OutStreamer->hasRawTextSupport()) {
      AsmPrinter::runOnMachineFunction(MF);
      return false;
    }
    nameBytes(*MF.getFunction().getParent());
    CBCCompiledMethod M;
    StringRef FnName = MF.getName();
    M.Name = FnName == "__cbc_entry" ? std::string("main") : FnName.str();
    auto *Info = MF.getInfo<CBCMachineFunctionInfo>();
    M.MaxCalleeStackArgs = Info->MaxOutgoingSlots;
    M.UntypedSlots = Info->MaxOutgoingSlots;
    uint64_t Mem = MF.getFrameInfo().getStackSize();
    if (Mem % 16 != 0)
      report_fatal_error("CBC untyped memory size is not a multiple of 16");
    M.UntypedMemSize = static_cast<uint32_t>(Mem);
    for (const MachineBasicBlock &B : MF) {
      for (const MachineInstr &MI : B) {
        unsigned Opc = MI.getOpcode();
        if (Opc == CBC::ALLOCA || Opc == CBC::STACKSAVE ||
            Opc == CBC::STACKRESTORE)
          M.UsesAlloca = 1;
        if ((Opc == CBC::STU64 || Opc == CBC::STUF64 || Opc == CBC::LDU64 ||
             Opc == CBC::LDUF64) &&
            MI.getOperand(MI.getOperand(0).isReg() ? 1 : 0).isImm()) {
          unsigned SlotOp = MI.getOperand(0).isReg() ? 1 : 0;
          M.UntypedSlots = std::max(
              M.UntypedSlots,
              static_cast<unsigned>(MI.getOperand(SlotOp).getImm()) + 1);
        }
      }
    }
    const bool IsAArch64 = MF.getSubtarget<CBCSubtarget>().isAArch64();
    for (const MachineBasicBlock &B : MF) {
      for (const MachineInstr &MI : B) {
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg())
            continue;
          Register R = MO.getReg();
          // AArch64 flavour: IR8..IR10 are volatile (argument and tail
          // registers), only IR11..IR13 are callee-saved (engine IR_VOLATILES).
          if (R == CBC::IR8 && !IsAArch64)
            M.IMask |= 1 << 0;
          else if (R == CBC::IR9 && !IsAArch64)
            M.IMask |= 1 << 1;
          else if (R == CBC::IR10 && !IsAArch64)
            M.IMask |= 1 << 2;
          else if (R == CBC::IR11)
            M.IMask |= 1 << 3;
          else if (R == CBC::IR12)
            M.IMask |= 1 << 4;
          else if (R == CBC::IR13)
            M.IMask |= 1 << 5;
          else if (R == CBC::FR8)
            M.FMask |= 1 << 0;
          else if (R == CBC::FR9)
            M.FMask |= 1 << 1;
          else if (R == CBC::FR10)
            M.FMask |= 1 << 2;
          else if (R == CBC::FR11)
            M.FMask |= 1 << 3;
          else if (R == CBC::FR12)
            M.FMask |= 1 << 4;
          else if (R == CBC::FR13)
            M.FMask |= 1 << 5;
          else if (R == CBC::FR14)
            M.FMask |= 1 << 6;
          else if (R == CBC::FR15)
            M.FMask |= 1 << 7;
        }
      }
    }
    StatePoints.clear();
    SmallVector<Encoded, 64> Pieces;
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &MI : MBB) {
        if (MI.isMetaInstruction() || MI.isTransient())
          continue;
        Pieces.push_back(encodePiece(MI, MBB));
      }
    }
    DenseMap<const MachineBasicBlock *, uint32_t> Start;
    // Every block gets an offset, including one without instructions (only `unreachable`, or nothing left after the
    // branches were removed): it starts where the next block does. At the end of the method there is no next block,
    // so such a block is the last instruction, which keeps a branch to it inside the method.
    auto layout = [&]() {
      Start.clear();
      uint32_t PC = 0, LastPC = 0;
      size_t I = 0;
      for (const MachineBasicBlock &MBB : MF) {
        Start[&MBB] = PC;
        for (; I != Pieces.size() && Pieces[I].MBB == &MBB; ++I) {
          LastPC = PC;
          PC += Pieces[I].Bytes.size();
        }
      }
      for (auto &[MBB, Offset] : Start)
        if (Offset == PC)
          Offset = LastPC;
    };
    // Narrow branches are s16 (specialized) or ±2^19 (generic). Anything
    // farther is re-encoded with WidePrefix and an s32 displacement.
    for (unsigned Pass = 0; Pass < 8; ++Pass) {
      layout();
      bool Grew = false;
      uint32_t PC = 0;
      for (Encoded &E : Pieces) {
        uint32_t End = PC + E.Bytes.size();
        if (E.Target && E.DispOff >= 0 && !E.Wide) {
          int32_t Delta = int32_t(Start.lookup(E.Target)) - int32_t(End);
          if (!dispFits(E, Delta)) {
            widenBranch(E);
            Grew = true;
          }
        }
        PC = End;
      }
      if (!Grew)
        break;
    }
    layout();
    if (!PrintInstructions.empty())
      dumpInstructions(MF, Pieces);
    struct CallSite {
      uint32_t Begin = 0;
      uint32_t End = 0;
      const MachineBasicBlock *MBB = nullptr;
    };
    SmallVector<CallSite, 8> Calls;
    SmallVector<char, 64> Buf;
    uint32_t PC = 0;
    for (Encoded &E : Pieces) {
      uint32_t End = PC + E.Bytes.size();
      if (E.Target && E.DispOff >= 0) {
        int32_t Delta = int32_t(Start.lookup(E.Target)) - int32_t(End);
        if (!E.Wide && !dispFits(E, Delta))
          report_fatal_error("CBC branch is out of range");
        patchDisp(E, Delta);
      }
      if (E.Reloc)
        M.NameRelocs.push_back({PC + E.Reloc->Offset, E.Reloc->Name});
      Buf.append(E.Bytes.begin(), E.Bytes.end());
      if (E.IsCall) {
        StatePoints.push_back(End);
        Calls.push_back({PC, End, E.MBB});
      }
      PC = End;
    }
    // One region per invoke, covering just that call. The engine takes the
    // first match and rejects overlapping ranges, so a single region over the
    // whole function would send every throw to the last pad (often terminate).
    DenseMap<const MachineBasicBlock *, const MachineBasicBlock *> Unwind;
    for (const MachineBasicBlock &B : MF)
      for (const MachineBasicBlock *S : B.successors())
        if (S->isEHPad()) {
          Unwind[&B] = S;
          break;
        }
    DenseMap<const MachineBasicBlock *, unsigned> LastCall;
    for (unsigned I = 0, N = Calls.size(); I != N; ++I)
      LastCall[Calls[I].MBB] = I;
    for (const auto &LC : LastCall) {
      const MachineBasicBlock *Pad = Unwind.lookup(LC.first);
      if (!Pad || !Start.contains(Pad))
        continue;
      const CallSite &S = Calls[LC.second];
      M.Regions.push_back({S.Begin, S.End, Start.lookup(Pad)});
    }
    M.Code.assign(reinterpret_cast<const uint8_t *>(Buf.begin()),
                  reinterpret_cast<const uint8_t *>(Buf.end()));
    const Function &Fn = MF.getFunction();
    // Default-visibility *external* defs are N2C-stub candidates; local
    // linkage still uses VisibilityTypes::DefaultVisibility in LLVM IR.
    M.DefaultVis = !Fn.hasLocalLinkage() &&
                   Fn.getVisibility() == GlobalValue::DefaultVisibility;
    M.AddressTaken =
        Fn.hasAddressTaken() || Fn.hasFnAttribute("cbc-addr-taken");
    M.ForceExport = Fn.hasFnAttribute("cbc-export");
    M.VarArg = Fn.isVarArg();
    M.StatePoints = std::move(StatePoints);
    Methods.push_back(std::move(M));
    return false;
  }

  void emitEndOfAsmFile(Module &M) override {
    if (OutStreamer->hasRawTextSupport() || Methods.empty())
      return;
    bool HasMain = false;
    for (const CBCCompiledMethod &Meth : Methods)
      HasMain |= Meth.Name == "main";
    bool Wrap = M.getModuleFlag("cbc-wrap") != nullptr;
    if (!HasMain && !Wrap)
      report_fatal_error("CBC object emission requires a function named main");
    CBCImageInfo Image;
    std::string AotDeps;
    if (NamedMDNode *MD = M.getNamedMetadata("cbc.image")) {
      if (MD->getNumOperands()) {
        MDNode *Node = MD->getOperand(0);
        if (Node->getNumOperands() >= 1)
          if (auto *CAM = dyn_cast<ConstantAsMetadata>(Node->getOperand(0)))
            Image.SizeBytes = cast<ConstantInt>(CAM->getValue())->getZExtValue();
        if (Node->getNumOperands() >= 2)
          if (auto *S = dyn_cast<MDString>(Node->getOperand(1)))
            Image.Blob = S->getString().str();
        if (Node->getNumOperands() >= 3)
          if (auto *S = dyn_cast<MDString>(Node->getOperand(2)))
            Image.Relocs = S->getString().str();
      }
    }
    if (NamedMDNode *Ch = M.getNamedMetadata("cbc.image.chain"))
      if (Ch->getNumOperands()) {
        MDNode *Node = Ch->getOperand(0);
        auto *Recs = dyn_cast<MDString>(Node->getOperand(0));
        auto *Names = dyn_cast<MDString>(Node->getOperand(1));
        if (!Recs || !Names || Recs->getString().size() % 8)
          report_fatal_error("CBC: malformed cbc.image.chain");
        StringRef R = Recs->getString();
        auto U32 = [&](size_t At) {
          return uint32_t(uint8_t(R[At])) | uint32_t(uint8_t(R[At + 1])) << 8 | uint32_t(uint8_t(R[At + 2])) << 16 |
                 uint32_t(uint8_t(R[At + 3])) << 24;
        };
        for (size_t At = 0; At < R.size(); At += 8)
          Image.Chain.push_back({U32(At), U32(At + 4)});
        SmallVector<StringRef, 0> Parts;
        Names->getString().split(Parts, '\0');
        Parts.pop_back(); // the text ends with the separator
        for (StringRef P : Parts)
          Image.ChainNames.push_back(P.str());
      }
    for (CBCCompiledMethod &Meth : Methods)
      if (Meth.Name == "__cbc_image_init" &&
          (!Image.Blob.empty() || !Image.Relocs.empty()))
        Meth.NeedsImagePrologue = true;
    if (NamedMDNode *Nat = M.getNamedMetadata("cbc.natives"))
      for (MDNode *Node : Nat->operands())
        if (Node->getNumOperands())
          if (auto *S = dyn_cast<MDString>(Node->getOperand(0)))
            Image.Natives.push_back(S->getString().str());
    if (NamedMDNode *Deps = M.getNamedMetadata("cbc.aotDeps")) {
      if (Deps->getNumOperands()) {
        MDNode *Node = Deps->getOperand(0);
        if (Node->getNumOperands())
          if (auto *S = dyn_cast<MDString>(Node->getOperand(0)))
            AotDeps = S->getString().str();
      }
    }
    // Set by the CBC link (--cbc-short-names, --icf=all|safe): agents/03, agents/24.
    Image.ShortNames = M.getModuleFlag("cbc-short-names") != nullptr;
    Image.FoldIdentical = M.getModuleFlag("cbc-icf") != nullptr;
    Image.NameOperandBytes = nameBytes(M);
    CBCFileBuildResult Built =
        buildCBCFile(Methods, Image, AotDeps, Wrap);
    CBCImageMap Map;
    Map.ImageNames = std::move(Built.ImageNames);
    Map.FoldedMethods = Built.FoldedMethods;
    Map.FoldedBytes = Built.FoldedBytes;
    for (const CBCCompiledMethod &Meth : Methods)
      Map.Methods.emplace_back(Meth.Name, static_cast<uint32_t>(Meth.Code.size()));
    Map.FileBytes = Built.Bytes.size();
    Map.DataImageBytes = Image.SizeBytes;
    Map.Natives = Image.Natives.size();
    CBCStoreMapOnTargetMachine(TM, std::move(Map));
    CBCStoreExportsOnTargetMachine(TM, std::move(Built.Exports));
    OutStreamer->switchSection(getObjFileLowering().getTextSection());
    OutStreamer->emitBytes(Built.Bytes);
    opcodeStats().dump();
  }
};
} // namespace

void CBCAsmPrinter::dumpInstructions(const MachineFunction &MF, ArrayRef<Encoded> Pieces) {
  if (!InstDump) {
    std::error_code EC;
    InstDump = std::make_unique<raw_fd_ostream>(PrintInstructions, EC, sys::fs::OF_Text);
    if (EC)
      report_fatal_error("CBC: cannot open " + Twine(PrintInstructions));
  }
  raw_fd_ostream &OS = *InstDump;
  const TargetInstrInfo &TII = *MF.getSubtarget().getInstrInfo();
  const TargetRegisterInfo &TRI = *MF.getSubtarget().getRegisterInfo();
  OS << "F\t" << MF.getName() << '\n';
  size_t I = 0;
  for (const MachineBasicBlock &MBB : MF) {
    OS << "B\t" << MBB.getNumber() << '\t';
    for (const MachineBasicBlock *S : MBB.successors())
      OS << S->getNumber() << ',';
    OS << '\n';
    for (; I != Pieces.size() && Pieces[I].MBB == &MBB; ++I) {
      const MachineInstr &MI = *Pieces[I].MI;
      OS << "I\t" << Pieces[I].Bytes.size() << '\t' << TII.getName(MI.getOpcode());
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && !MO.isImplicit())
          OS << '\t' << TRI.getName(MO.getReg());
        else if (MO.isImm())
          OS << '\t' << MO.getImm();
        else if (MO.isMBB())
          OS << "\tbb" << MO.getMBB()->getNumber();
        else if (MO.isGlobal())
          OS << "\t@" << MO.getGlobal()->getName();
        else if (MO.isSymbol())
          OS << "\t@" << MO.getSymbolName();
      }
      OS << '\n';
    }
  }
  OS.flush();
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeCBCAsmPrinter() {
  RegisterAsmPrinter<CBCAsmPrinter> X(getTheCBCTarget());
}
