#include "CBCFileWriter.h"
#include "MCTargetDesc/CBCOpcodes.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/LEB128.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"
#include <cstdint>
#include <utility>

#include "llvm/Support/CommandLine.h"
using namespace llvm;

namespace {
/// Ids 0..20 are the predefined terms (builtin types and the variadic label);
/// pool term `i` has id FirstTermId + i (FIRST_NON_PRIMITIVE_TERM_ID).
constexpr uint32_t FirstTermId = 21;

/// Method definition flags (same file): PUBLIC | FOREIGN | AOT | abiKind C.
constexpr uint16_t DefPublic = 0x0001;
constexpr uint16_t DefAbiKindC = 0x7000;
/// The method is an export of the image: it has a trampoline in the host ELF (cbc-engine MethodFlag::EXPORTED).
constexpr uint16_t DefExported = 0x8000;
} // namespace

static void appendULEB(std::string &O, uint64_t N) {
  while (true) {
    uint8_t B = N & 0x7F;
    N >>= 7;
    if (N)
      O.push_back(static_cast<char>(B | 0x80));
    else {
      O.push_back(static_cast<char>(B));
      return;
    }
  }
}

static void appendU32(std::string &O, uint32_t N) {
  for (int I = 0; I < 4; ++I)
    O.push_back(static_cast<char>((N >> (8 * I)) & 0xFF));
}

static void appendU16(std::string &O, uint16_t N) {
  O.push_back(static_cast<char>(N & 0xFF));
  O.push_back(static_cast<char>((N >> 8) & 0xFF));
}

static std::string ulebStr(uint64_t N) {
  std::string S;
  appendULEB(S, N);
  return S;
}

static std::string cbcString(StringRef S) {
  std::string O = ulebStr(S.size());
  O.append(S.begin(), S.end());
  return O;
}

static uint32_t nameHash(StringRef S) {
  uint32_t H = 0;
  for (unsigned char B : S)
    H = ((H << 5) - H + B) & 0xFFFFFFFFu;
  return H;
}

/// The engine finds a member by hashing its name (Decoder::FindBucketRange: nameHash % (bucketTableSize - 1)) and
/// then scans only that bucket. Layout: u32 bucketTableSize (= buckets + 1), u32 entry count, bucketTableSize u32
/// bucket start indexes, the entries grouped by bucket. Without keys (or for a handful of entries) everything goes
/// into one bucket, which is valid for any key (hash % 1 == 0); an image with 100k methods needs real buckets, or
/// every lookup is a linear scan.
static std::string hashTable(ArrayRef<uint32_t> Entries, ArrayRef<StringRef> Keys = {}) {
  std::string O;
  if (Entries.empty()) {
    appendU32(O, 1);
    appendU32(O, 0);
    appendU32(O, 0);
    return O;
  }
  if (Keys.size() != Entries.size() || Entries.size() < 16) {
    appendU32(O, 2);
    appendU32(O, Entries.size());
    appendU32(O, 0);
    appendU32(O, Entries.size());
    for (uint32_t E : Entries)
      appendU32(O, E);
    return O;
  }
  uint32_t B = static_cast<uint32_t>(Entries.size() / 2) | 1; // about two entries per bucket
  std::vector<std::vector<uint32_t>> Buckets(B);
  for (size_t I = 0; I < Entries.size(); ++I)
    Buckets[nameHash(Keys[I]) % B].push_back(Entries[I]);
  appendU32(O, B + 1);
  appendU32(O, Entries.size());
  uint32_t Start = 0;
  for (uint32_t I = 0; I < B; ++I) {
    appendU32(O, Start);
    Start += Buckets[I].size();
  }
  appendU32(O, Start);
  for (const auto &Bk : Buckets)
    for (uint32_t E : Bk)
      appendU32(O, E);
  return O;
}

/// Offset/ref sequence: uleb(totalBytes) followed by that many bytes of ULEBs.
static std::string writeSequence(ArrayRef<uint32_t> Offs) {
  std::string Payload;
  for (uint32_t O : Offs)
    appendULEB(Payload, O);
  std::string Out;
  appendULEB(Out, Payload.size());
  Out += Payload;
  return Out;
}

static void appendSLEB(std::string &O, int64_t V) {
  uint8_t Buf[16];
  unsigned Len = encodeSLEB128(V, Buf);
  O.append(reinterpret_cast<const char *>(Buf), Len);
}

static void emitInitStr(std::string &O, uint32_t PoolOff, uint16_t Slot) {
  O.push_back(CBCISA::InitString);
  appendULEB(O, PoolOff);
  appendULEB(O, Slot);
}

static void emitLdStackRec(std::string &O, unsigned D, uint16_t Slot) {
  O.push_back(CBCISA::LoadStackRec);
  O.push_back(static_cast<char>(D << 4));
  appendULEB(O, Slot);
}

static void emitLdRaw64(std::string &O, unsigned D, unsigned Base, int64_t Disp) {
  unsigned Lo = static_cast<unsigned>(Disp) & 0xF;
  O.push_back(CBCISA::LoadRawMemory);
  O.push_back(static_cast<char>((D << 4) | (Base & 0xF)));
  O.push_back(static_cast<char>((11 << 4) | Lo));
  appendSLEB(O, Disp >> 4);
}

static void emitAddi(std::string &O, unsigned D, unsigned L, int64_t Imm) {
  unsigned Lo = static_cast<unsigned>(Imm) & 0xF;
  O.push_back(CBCISA::BinaryImm64);
  O.push_back(static_cast<char>(D & 0xF));
  O.push_back(static_cast<char>((L << 4) | Lo));
  appendSLEB(O, Imm >> 4);
}

static void emitMovRR(std::string &O, unsigned D, unsigned S) {
  O.push_back(CBCISA::Mov64);
  O.push_back(static_cast<char>((D << 4) | (S & 0xF)));
}

static void emitMovRI(std::string &O, unsigned D, int64_t Imm) {
  unsigned Lo = static_cast<unsigned>(Imm) & 0xF;
  O.push_back(CBCISA::Mov64i);
  O.push_back(static_cast<char>((D << 4) | Lo));
  appendSLEB(O, Imm >> 4);
}

static void emitLeaImage(std::string &O, unsigned D, unsigned Scratch) {
  O.push_back(CBCISA::LeaStatic);
  O.push_back(static_cast<char>((D << 4) | (Scratch & 0xF)));
  O.push_back(0);
}

/// call.c @name with the arguments already in IR1.. (LLVM's convention; nothing to place).
static void emitCall(std::string &O, uint32_t NameOff, SmallVectorImpl<uint32_t> &Ends) {
  O.push_back(CBCISA::CallC);
  appendULEB(O, NameOff);
  appendULEB(O, 0); // no stack arguments
  Ends.push_back(static_cast<uint32_t>(O.size()));
}

/// Bytes of blob B live at storage+16. The typed-slot address is not live
/// across memcpy. Reloc blob R is applied the same way, then the already
/// selected function-pointer stores run.
/// The call that walks the chain of pointer slots (agents/44 E): __cbc_apply_chain(image, first, tramp, ref, refIdx).
/// tramp is the address of the stub of export 0 (__cbc_lib_start), ref that of export refIdx: the stride of the stubs
/// is their difference over refIdx, so the loader needs no knowledge of the host's stub layout.
struct ChainCall {
  bool Present = false;
  uint32_t First = 0;
  uint32_t ApplyName = 0;
  bool HasFn = false;
  uint32_t BaseName = 0, RefName = 0, RefIdx = 0;
};

static void emitLdFnPtr(std::string &O, unsigned D, uint32_t NameOff) {
  O.push_back(CBCISA::RegSymGroup);
  O.push_back(static_cast<char>((CBCISA::SymLoadFuncPtr << 4) | (D & 0xF)));
  appendULEB(O, NameOff);
}

static std::string imagePrologue(uint32_t BlobOff, StringRef Blob, uint32_t RelocOff,
                                 StringRef Relocs, uint32_t MemcpyName,
                                 uint32_t ApplyName, const ChainCall &Chain, uint32_t TupleId,
                                 SmallVectorImpl<uint32_t> &CallEnds,
                                 SmallVectorImpl<uint32_t> &Slots) {
  std::string O;
  uint16_t Slot = 0;
  if (!Blob.empty()) {
    emitInitStr(O, BlobOff, Slot);
    emitLdStackRec(O, 4, Slot);
    emitLdRaw64(O, 2, 4, 0);
    emitAddi(O, 2, 2, 16);
    emitLeaImage(O, 1, 5);
    emitMovRI(O, 3, static_cast<int64_t>(Blob.size()));
    emitCall(O, MemcpyName, CallEnds);
    Slots.push_back(TupleId);
    ++Slot;
  }
  if (Chain.Present) {
    emitLeaImage(O, 1, 6);
    emitMovRI(O, 2, Chain.First);
    if (Chain.HasFn) {
      emitLdFnPtr(O, 3, Chain.BaseName);
      emitLdFnPtr(O, 4, Chain.RefName);
      emitMovRI(O, 5, Chain.RefIdx);
    } else {
      emitMovRI(O, 3, 0);
      emitMovRI(O, 4, 0);
      emitMovRI(O, 5, 0);
    }
    emitCall(O, Chain.ApplyName, CallEnds);
  }
  if (!Relocs.empty()) {
    if (Relocs.size() % 4)
      report_fatal_error("CBC image reloc blob is not a multiple of 4");
    emitInitStr(O, RelocOff, Slot);
    emitLdStackRec(O, 5, Slot);
    emitLdRaw64(O, 2, 5, 0);
    emitAddi(O, 2, 2, 16);
    emitLeaImage(O, 1, 6);
    emitMovRI(O, 3, static_cast<int64_t>(Relocs.size() / 4));
    emitMovRR(O, 4, 1);
    emitCall(O, ApplyName, CallEnds);
    Slots.push_back(TupleId);
  }
  return O;
}

/// The image name of the local method with the given index (agents/40): `.` and three base-62 digits (four from
/// 62^3 methods on). No front end produces a symbol that begins with `.`, and a real name that does is an error
/// (the caller checks), so a token never equals a name.
static std::string shortToken(size_t Index) {
  static const char Digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  const unsigned N = Index < 62u * 62u * 62u ? 3 : 4;
  if (Index >= 62u * 62u * 62u * 62u)
    report_fatal_error("CBC short names: too many methods");
  std::string T(N + 1, '.');
  for (unsigned I = N; I > 0; --I) {
    T[I] = Digits[Index % 62];
    Index /= 62;
  }
  return T;
}

static std::string codeBlock(const CBCCompiledMethod &M) {
  std::string Live;
  // These records are empty (no registers, no slots, no derived pairs). The engine
  // accepts a zero-length map and, for a method that has no typed slots, treats it as
  // an empty record at every state point (CalculatePositionalGCInfo in
  // isa_rewriter.cpp, agents/42-cbc-safepoint-map-absence.md). It scans always-live
  // typed-slot references only when a record exists, so a method that has typed
  // slots keeps one empty record per point. Every other method omits the map.
  if (!M.TypedSlots.empty()) {
    for (uint32_t Pos : M.StatePoints) {
      appendULEB(Live, Pos);
      appendU16(Live, 0);
      appendULEB(Live, 0);
      appendULEB(Live, 0);
    }
  }
  std::string Ex;
  for (const CBCCompiledMethod::ExRegion &R : M.Regions) {
    appendULEB(Ex, R.Start);
    appendULEB(Ex, R.End);
    appendULEB(Ex, R.Target);
  }
  std::string O;
  appendULEB(O, M.UntypedSlots);
  appendULEB(O, M.TypedSlots.size());
  for (uint32_t Term : M.TypedSlots)
    appendULEB(O, Term);
  appendULEB(O, 0); // ohm slots
  O.push_back(M.IMask);
  O.push_back(M.FMask);
  appendULEB(O, M.MaxCalleeStackArgs);
  O.push_back(M.StatePoints.empty() ? 0 : 1);
  appendULEB(O, M.UntypedMemSize);
  O.push_back(M.UsesAlloca);
  appendULEB(O, M.Code.size());
  appendULEB(O, 0); // literals
  O.append(reinterpret_cast<const char *>(M.Code.data()), M.Code.size());
  appendULEB(O, 0); // source code info
  appendULEB(O, Ex.size());
  O += Ex;
  appendULEB(O, Live.size());
  O += Live;
  appendULEB(O, 0); // stack pointers
  return O;
}

CBCFileBuildResult llvm::buildCBCFile(ArrayRef<CBCCompiledMethod> MethodsIn,
                                      CBCImageInfo Image, StringRef AotDeps,
                                      bool RequireLibStart) {
  // Reorder so __cbc_lib_start is first when present / required.
  SmallVector<CBCCompiledMethod, 8> Ordered(MethodsIn.begin(), MethodsIn.end());
  size_t LibStartIndex = 0; // where __cbc_lib_start was in the caller's list, to undo the swap for per-method results
  {
    size_t LibStart = Ordered.size();
    for (size_t I = 0; I < Ordered.size(); ++I) {
      if (Ordered[I].Name == "__cbc_lib_start") {
        LibStart = I;
        break;
      }
    }
    if (RequireLibStart && LibStart == Ordered.size())
      report_fatal_error("CBC wrap requires a method named __cbc_lib_start");
    if (LibStart != Ordered.size() && LibStart != 0) {
      std::swap(Ordered[0], Ordered[LibStart]);
      LibStartIndex = LibStart;
    }
  }
  ArrayRef<CBCCompiledMethod> Methods = Ordered;

  // The name each method has in the image. Short names (agents/40): a method that nothing outside the image can
  // name is `.` and its index in base 62. Every reader inside the image (the method hash, call.c, ld.fnptr) uses
  // the same string, so the lookups are unchanged. Kept: the entry points, default-visibility definitions (the
  // dynamic symbols of the product) and functions that native code references.
  SmallVector<std::string, 0> PoolNames;
  PoolNames.reserve(Methods.size());
  StringMap<std::string> LocalToken;
  for (size_t I = 0; I < Methods.size(); ++I) {
    const CBCCompiledMethod &M = Methods[I];
    bool Keep = !Image.ShortNames || M.Name == "__cbc_lib_start" || M.Name == "main" || M.Name == "__cbc_main" ||
                M.DefaultVis || M.ForceExport;
    if (Image.ShortNames && !M.Name.empty() && M.Name[0] == '.')
      report_fatal_error("CBC short names: method name begins with '.': " + Twine(M.Name));
    if (Keep) {
      PoolNames.push_back(M.Name);
    } else {
      PoolNames.push_back(shortToken(I));
      LocalToken.try_emplace(M.Name, PoolNames.back());
    }
  }
  // A callee named by `call.c` / `ld.fnptr`, or by the prologue: a local method of the image goes by its token.
  auto poolNameOf = [&](StringRef Name) -> StringRef {
    auto It = LocalToken.find(Name);
    return It == LocalToken.end() ? Name : StringRef(It->second);
  };

  // The entry type is looked up by name across every loaded image, so each image needs its own: two images that
  // both defined `$cbc.ex:Entry` would resolve each other's methods in the first one. The suffix hashes the method
  // names and code, so an identical rebuild keeps its name.
  uint64_t EntryHash = 0xcbf29ce484222325ull;
  for (const CBCCompiledMethod &M : Methods) {
    for (unsigned char C : M.Name)
      EntryHash = (EntryHash ^ C) * 0x100000001b3ull;
    EntryHash = (EntryHash ^ M.Code.size()) * 0x100000001b3ull;
  }
  const std::string EntryNameStorage = "$cbc.ex:Entry." + utohexstr(EntryHash);
  const StringRef EntryName = EntryNameStorage;
  std::string Pool;
  auto add = [&](StringRef Bytes) {
    uint32_t Off = Pool.size();
    Pool.append(Bytes.begin(), Bytes.end());
    return Off;
  };
  // Reuse one pool object for identical string payloads.
  StringMap<uint32_t> InternedStrings;
  auto addString = [&](StringRef S) -> uint32_t {
    auto It = InternedStrings.find(S);
    if (It != InternedStrings.end())
      return It->second;
    uint32_t Off = add(cbcString(S));
    InternedStrings.try_emplace(S, Off);
    return Off;
  };

  bool NeedBlob = false, NeedRelocs = false;
  for (const CBCCompiledMethod &M : Methods) {
    if (!M.NeedsImagePrologue)
      continue;
    if (!Image.SizeBytes)
      report_fatal_error("CBC image prologue without a data image");
    NeedBlob |= !Image.Blob.empty();
    NeedRelocs |= !Image.Relocs.empty();
  }
  // agents/44 E: thread the chain through the pointer slots of the blob. A function's target is its export index,
  // the position among the methods that get a stub (lib_start first), the one the host's stub table is laid out by.
  ChainCall Chain;
  StringRef ChainRefName;
  if (!Image.Chain.empty()) {
    StringMap<uint32_t> ExportIdx;
    uint32_t NExports = 0;
    for (const CBCCompiledMethod &M : Methods)
      if (M.Name == "__cbc_lib_start" || M.DefaultVis || M.AddressTaken || M.ForceExport)
        ExportIdx[M.Name] = NExports++;
    for (size_t I = 0; I < Image.Chain.size(); ++I) {
      const CBCImageInfo::ChainRec &C = Image.Chain[I];
      uint64_t Slot = C.SlotAndKind & ~7u, Next = I + 1 < Image.Chain.size() ? (Image.Chain[I + 1].SlotAndKind & ~7u) : Slot;
      if (Slot + 8 > Image.Blob.size() || (I && Slot <= (Image.Chain[I - 1].SlotAndKind & ~7u)))
        report_fatal_error("CBC image chain: slot outside the data image or out of order");
      bool Fn = C.SlotAndKind & 1;
      uint32_t Target = C.Payload;
      if (Fn) {
        StringRef N = Image.ChainNames[C.Payload];
        auto It = ExportIdx.find(N);
        if (It == ExportIdx.end())
          report_fatal_error("CBC image chain: the function '" + Twine(N) + "' has no stub");
        Target = It->second;
        if (Target && ChainRefName.empty()) {
          ChainRefName = N;
          Chain.RefIdx = Target;
        }
        Chain.HasFn = true;
      }
      uint64_t Word = uint64_t(Fn) | uint64_t(Target) << 1 | uint64_t((Next - Slot) / 8) << 33;
      for (int B = 0; B < 8; ++B)
        Image.Blob[Slot + B] = static_cast<char>((Word >> (8 * B)) & 0xFF);
    }
    if (Chain.HasFn && (!RequireLibStart || ExportIdx.lookup("__cbc_lib_start") != 0 || !ExportIdx.contains("__cbc_lib_start")))
      report_fatal_error("CBC image chain: function pointers need __cbc_lib_start as export 0");
    Chain.Present = true;
    Chain.First = Image.Chain.front().SlotAndKind & ~7u;
  }
  uint32_t MemcpyName = 0, ApplyName = 0;
  if (NeedBlob)
    MemcpyName = addString(poolNameOf("memcpy"));
  if (NeedRelocs)
    ApplyName = addString(poolNameOf("__cbc_apply_image_relocs"));

  if (Chain.Present) {
    Chain.ApplyName = addString(poolNameOf("__cbc_apply_chain"));
    if (Chain.HasFn) {
      Chain.BaseName = addString(poolNameOf("__cbc_lib_start"));
      Chain.RefName = ChainRefName.empty() ? Chain.BaseName : addString(poolNameOf(ChainRefName));
    }
  }
  uint32_t SEntry = addString(EntryName);
  uint32_t SAotDeps = UINT32_MAX;
  if (!AotDeps.empty())
    SAotDeps = addString(AotDeps);
  // The native list: names separated (and ended) by NUL, in index order (agents/34 §3.5).
  uint32_t SNatives = UINT32_MAX;
  if (!Image.Natives.empty()) {
    std::string All;
    for (const std::string &N : Image.Natives) {
      All += N;
      All.push_back('\0');
    }
    SNatives = addString(All);
  }
  SmallVector<uint32_t, 8> NameOffs;
  for (size_t I = 0; I < Methods.size(); ++I)
    NameOffs.push_back(addString(PoolNames[I]));
  // With narrow name operands every referenced name has to sit at the front of the pool, ahead of the data image.
  if (Image.NameOperandBytes < 5)
    for (const CBCCompiledMethod &M : Methods)
      for (const CBCCompiledMethod::NameReloc &R : M.NameRelocs)
        addString(poolNameOf(R.Name));

  // Pool term 0: FUNCTIONAL(0 params, I64). Pool term 1: REF entry.
  uint32_t TSig = add(std::string("\x0C\x00\x0C", 3));
  std::string Ref = std::string("\x01", 1) + ulebStr(SEntry);
  uint32_t TRef = add(Ref);
  SmallVector<uint32_t, 8> TermOffs;
  TermOffs.push_back(TSig);
  TermOffs.push_back(TRef);

  uint32_t DataRefId = 0, FstId = 0, SImageName = 0, SData = 0, FieldDefOff = 0;
  if (Image.SizeBytes) {
    uint32_t NU64 = std::max<uint32_t>(1, (Image.SizeBytes + 7) / 8);
    SData = addString("$cbc.ex:Data." + utohexstr(EntryHash));
    SImageName = addString("image");
    TermOffs.push_back(add(std::string("\x01", 1) + ulebStr(SData)));
    DataRefId = FirstTermId + TermOffs.size() - 1;
    std::string Va;
    Va.push_back(0x04);
    appendULEB(Va, NU64);
    appendULEB(Va, 13); // U64
    TermOffs.push_back(add(Va));
    uint32_t VaId = FirstTermId + TermOffs.size() - 1;
    std::string Fst;
    Fst.push_back(0x14);
    appendULEB(Fst, VaId);
    TermOffs.push_back(add(Fst));
    FstId = FirstTermId + TermOffs.size() - 1;
  }

  uint32_t TupleId = 0, BlobOff = 0, RelocOff = 0;
  if (NeedBlob || NeedRelocs) {
    std::string Tup;
    Tup.push_back(0x12); // TUPLE
    appendULEB(Tup, 2);
    appendULEB(Tup, 13); // U64
    appendULEB(Tup, 13);
    TermOffs.push_back(add(Tup));
    TupleId = FirstTermId + TermOffs.size() - 1;
  }
  // Blobs go in before method code so their pool offsets do not depend on it.
  if (NeedBlob)
    BlobOff = addString(Image.Blob);
  if (NeedRelocs)
    RelocOff = addString(Image.Relocs);

  SmallVector<uint32_t, 8> Codes, MDefs, MethodSigs;
  DenseMap<uint64_t, SmallVector<uint32_t, 1>> CodeByHash;
  uint32_t FoldedMethods = 0;
  uint64_t FoldedBytes = 0;
  for (const CBCCompiledMethod &M : Methods) {
    CBCCompiledMethod Patched = M;
    // Function names that `call.c` / `ld.fnptr` refer to: the 5 placeholder bytes become a padded ULEB of the
    // string-pool offset.
    for (const CBCCompiledMethod::NameReloc &R : Patched.NameRelocs) {
      uint32_t V = addString(poolNameOf(R.Name));
      unsigned W = Image.NameOperandBytes;
      if (W < 5 && (V >> (7 * W)))
        report_fatal_error("CBC: a callee name offset does not fit in the chosen name operand width (" + Twine(W) +
                           " bytes); use -mllvm -cbc-name-operand-bytes=5");
      uint8_t *P = Patched.Code.data() + R.Offset;
      for (unsigned I = 0; I + 1 < W; ++I)
        P[I] = static_cast<uint8_t>(0x80 | ((V >> (7 * I)) & 0x7F));
      P[W - 1] = static_cast<uint8_t>((V >> (7 * (W - 1))) & 0x7F);
    }
    if (M.NeedsImagePrologue && (NeedBlob || NeedRelocs)) {
      SmallVector<uint32_t, 4> CallEnds;
      SmallVector<uint32_t, 2> Slots;
      std::string Pro =
          imagePrologue(BlobOff, NeedBlob ? StringRef(Image.Blob) : StringRef(),
                        RelocOff, NeedRelocs ? StringRef(Image.Relocs) : StringRef(),
                        MemcpyName, ApplyName, Chain, TupleId, CallEnds, Slots);
      if (NeedBlob && Pro.find(static_cast<char>(CBCISA::InitString)) == std::string::npos)
        report_fatal_error("CBC image prologue is missing initstr");
      for (CBCCompiledMethod::ExRegion &R : Patched.Regions) {
        R.Start += Pro.size();
        R.End += Pro.size();
        R.Target += Pro.size();
      }
      std::vector<uint32_t> Points;
      Points.reserve(CallEnds.size() + Patched.StatePoints.size());
      Points.insert(Points.end(), CallEnds.begin(), CallEnds.end());
      for (uint32_t SP : Patched.StatePoints)
        Points.push_back(SP + static_cast<uint32_t>(Pro.size()));
      Patched.StatePoints = std::move(Points);
      Patched.Code.insert(Patched.Code.begin(),
                          reinterpret_cast<const uint8_t *>(Pro.data()),
                          reinterpret_cast<const uint8_t *>(Pro.data()) + Pro.size());
      Patched.TypedSlots.assign(Slots.begin(), Slots.end());
    }
    std::string Block = codeBlock(Patched);
    if (Image.FoldIdentical) {
      // agents/45 level 1: one object for methods whose code objects are byte-identical. Every method keeps its own
      // definition (name, export, stub, handle), so addresses and identities do not change. Hash, then compare
      // the bytes already in the pool.
      uint64_t H = xxh3_64bits(Block);
      auto &Bucket = CodeByHash[H];
      uint32_t Found = UINT32_MAX;
      for (uint32_t Off : Bucket)
        if (Pool.compare(Off, Block.size(), Block) == 0) {
          Found = Off;
          break;
        }
      if (Found == UINT32_MAX) {
        Found = add(Block);
        Bucket.push_back(Found);
      } else {
        ++FoldedMethods;
        FoldedBytes += Block.size();
      }
      Codes.push_back(Found);
    } else {
      Codes.push_back(add(Block));
    }
    MethodSigs.push_back(FirstTermId); // FUNCTIONAL(0 params, I64): the engine does not read C signatures
  }
  SmallVector<CBCExport, 0> Exports;
  for (size_t I = 0; I < Methods.size(); ++I) {
    std::string Def;
    appendU32(Def, NameOffs[I]);
    appendU32(Def, SEntry);
    Def.push_back(0); // region
    appendULEB(Def, MethodSigs[I]);
    // Trampoline candidates only: lib_start (the image's static initialisation), default-vis externals, and
    // address-taken functions. Other methods stay in the method table and are entered via call.2i / FuH.
    const CBCCompiledMethod &M = Methods[I];
    bool IsExport = M.Name == "__cbc_lib_start" || M.DefaultVis || M.AddressTaken ||
                    M.ForceExport;
    appendU16(Def, DefPublic | DefAbiKindC | (IsExport ? DefExported : 0));
    Def.push_back(0x01);
    appendULEB(Def, Codes[I]);
    Def.push_back(0);
    uint32_t Off = add(Def);
    MDefs.push_back(Off);
    if (IsExport)
      Exports.push_back({M.Name, Off, M.DefaultVis, M.AddressTaken, PoolNames[I]});
  }

  std::string Type;
  appendU32(Type, SEntry);
  Type.push_back(0);
  appendU16(Type, 0x0001); // PUBLIC class
  appendULEB(Type, 0);     // no super
  SmallVector<StringRef, 0> MNames;
  for (const std::string &N : PoolNames)
    MNames.push_back(N);
  Type += hashTable(MDefs, MNames);
  appendULEB(Type, 0); // virtual methods
  Type += hashTable({});
  appendULEB(Type, 0); // instance fields
  Type.push_back(0);
  uint32_t TDef = add(Type);
  SmallVector<uint32_t, 4> TypeDefs;
  TypeDefs.push_back(TDef);

  SmallVector<uint32_t, 6> FRefs;
  if (Image.SizeBytes) {
    std::string FDef;
    appendU32(FDef, SImageName);
    FDef.push_back(0);
    appendULEB(FDef, FstId);
    FDef.push_back(0x05); // PUBLIC|STATIC
    FDef.push_back(0);
    FieldDefOff = add(FDef);

    std::string FRef;
    FRef.push_back(0); // SINGLE
    appendU32(FRef, SImageName);
    appendULEB(FRef, DataRefId);
    appendULEB(FRef, FstId);
    FRefs.push_back(add(FRef));

    std::string DType;
    appendU32(DType, SData);
    DType.push_back(0);
    appendU16(DType, 0x0001);
    appendULEB(DType, 0);
    DType += hashTable({});
    appendULEB(DType, 0);
    SmallVector<uint32_t, 1> OneField{FieldDefOff};
    DType += hashTable(OneField);
    appendULEB(DType, 0);
    DType.push_back(0);
    TypeDefs.push_back(add(DType));
  }

  // Atomic overlays: RECORD types with one instance field v at offset 0 so a
  // raw C pointer can be the "object" for opcodes 0x65–0x6D. Append field refs
  // after Data.image so LEA_IMAGE's hardcoded FRef 0 stays valid.
  static const struct {
    const char *Name;
    unsigned Builtin; // I8=5, I16=7, I32=9, I64=12
  } ATypes[] = {{"$cbc:A8", 5},
                {"$cbc:A16", 7},
                {"$cbc:A32", 9},
                {"$cbc:A64", 12}};
  uint32_t SV = addString("v");
  for (const auto &AT : ATypes) {
    uint32_t SName = addString(AT.Name);
    TermOffs.push_back(add(std::string("\x0D", 1) + ulebStr(SName))); // REC
    uint32_t RecId = FirstTermId + TermOffs.size() - 1;

    std::string FDef;
    appendU32(FDef, SV);
    FDef.push_back(0);
    appendULEB(FDef, AT.Builtin);
    FDef.push_back(0x01); // PUBLIC (instance)
    FDef.push_back(0);
    uint32_t FD = add(FDef);

    std::string RType;
    appendU32(RType, SName);
    RType.push_back(0);
    appendU16(RType, 0x041); // PUBLIC|RECORD
    appendULEB(RType, 0);
    RType += hashTable({});
    appendULEB(RType, 0); // empty virtual-method sequence
    RType += hashTable({});
    RType += writeSequence(ArrayRef<uint32_t>(FD));
    RType.push_back(0);
    TypeDefs.push_back(add(RType));

    std::string FRef;
    FRef.push_back(0); // SINGLE
    appendU32(FRef, SV);
    appendULEB(FRef, RecId);
    appendULEB(FRef, AT.Builtin);
    FRefs.push_back(add(FRef));
  }

  // No AOT (Cangjie) references: all direct-call AOT tables are empty.
  SmallVector<uint32_t, 1> AotEntryOffs;

  const uint32_t Base = 65; // the header size (agents/34 §3.5)
  uint32_t TypeIndexAt = Base + Pool.size();
  std::string TypeIndex = hashTable(TypeDefs);
  std::string Direct = hashTable(AotEntryOffs);
  std::string Empty = hashTable({});
  std::string Aot = Direct + Empty + Empty + Empty + Empty;
  uint32_t AotOffs[5];
  AotOffs[0] = TypeIndexAt + TypeIndex.size();
  AotOffs[1] = AotOffs[0] + Direct.size();
  AotOffs[2] = AotOffs[1] + Empty.size();
  AotOffs[3] = AotOffs[2] + Empty.size();
  AotOffs[4] = AotOffs[3] + Empty.size();
  uint32_t AfterAot = AotOffs[4] + Empty.size();
  std::string MRefArr, FRefArr, TermArr;
  for (uint32_t O : FRefs)
    appendU32(FRefArr, O);
  for (uint32_t O : TermOffs)
    appendU32(TermArr, O);
  (void)TSig;
  uint32_t MRefAt = AfterAot;
  uint32_t FRefAt = MRefAt + MRefArr.size();
  uint32_t TermAt = FRefAt + FRefArr.size();
  uint32_t ExtAt = TermAt + TermArr.size();
  std::string Ext = ulebStr(0);
  uint32_t RegionAt = ExtAt + Ext.size();
  while (RegionAt % 4) {
    Ext.push_back(0);
    ++RegionAt;
  }
  std::string Region;
  appendU16(Region, 0);
  appendU32(Region, 0);
  appendULEB(Region, 0); // no method references
  appendU32(Region, MRefAt);
  appendULEB(Region, FRefs.size());
  appendU32(Region, FRefAt);
  appendULEB(Region, TermOffs.size());
  appendU32(Region, TermAt);

  std::string Header(Base, '\0');
  auto putU32 = [&](unsigned At, uint32_t V) {
    for (int I = 0; I < 4; ++I)
      Header[At + I] = static_cast<char>((V >> (8 * I)) & 0xFF);
  };
  Header[0] = 'C';
  Header[1] = 'B';
  Header[2] = 'C';
  Header[3] = 1;
  putU32(4, TypeIndexAt);
  putU32(8, Base);
  for (int I = 0; I < 5; ++I)
    putU32(12 + 4 * I, AotOffs[I]);
  putU32(32, ExtAt);
  putU32(36, RegionAt);
  bool HasMainMethod = false;
  for (const CBCCompiledMethod &Meth : Methods)
    HasMainMethod |= Meth.Name == "main";
  auto putS32 = [&](unsigned At, int32_t V) { putU32(At, static_cast<uint32_t>(V)); };
  putS32(40, HasMainMethod ? static_cast<int32_t>(SEntry) : -1);
  putS32(44, -1);
  putS32(48, -1); // no Cangjie AOT dependencies
  // Libraries of the natives (names without lib / .so) are foreign libraries.
  putS32(52, SAotDeps == UINT32_MAX ? -1 : static_cast<int32_t>(SAotDeps));
  // Byte 56 is the coverage id (ULEB 0); then the native list.
  putS32(57, SNatives == UINT32_MAX ? -1 : static_cast<int32_t>(SNatives));
  putU32(61, Image.Natives.size());

  CBCFileBuildResult Result;
  Result.Bytes =
      Header + Pool + TypeIndex + Aot + MRefArr + FRefArr + TermArr + Ext + Region;
  Result.Exports = std::move(Exports);
  Result.FoldedMethods = FoldedMethods;
  Result.FoldedBytes = FoldedBytes;
  if (Image.ShortNames) {
    // The image name of each method in the order of the caller's list (undo the swap of __cbc_lib_start).
    for (size_t I = 0; I < PoolNames.size(); ++I)
      Result.ImageNames.push_back(PoolNames[I] == Methods[I].Name ? std::string() : PoolNames[I]);
    if (LibStartIndex)
      std::swap(Result.ImageNames[0], Result.ImageNames[LibStartIndex]);
  }
  return Result;
}
