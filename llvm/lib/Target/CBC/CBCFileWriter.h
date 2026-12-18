#ifndef LLVM_LIB_TARGET_CBC_CBCFILEWRITER_H
#define LLVM_LIB_TARGET_CBC_CBCFILEWRITER_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include <string>
#include <vector>

namespace llvm {

struct CBCCompiledMethod {
  std::string Name;
  std::vector<uint8_t> Code;
  /// Byte offsets of state points (the instruction after each call).
  std::vector<uint32_t> StatePoints;
  /// Operands of `call.c` / `ld.fnptr` that name a function: the 5 placeholder bytes at `Offset` of `Code` are
  /// replaced by the string-pool offset of `Name` (as a padded ULEB) when the file is written.
  struct NameReloc {
    uint32_t Offset = 0;
    std::string Name;
  };
  std::vector<NameReloc> NameRelocs;
  bool DefaultVis = false;
  bool AddressTaken = false;
  /// Function attribute "cbc-export": native input code references it.
  bool ForceExport = false;
  bool VarArg = false;
  unsigned UntypedSlots = 0;
  uint32_t UntypedMemSize = 0;
  uint8_t UsesAlloca = 0;
  /// Outgoing untyped slots used as stack arguments (slots 0..N-1).
  unsigned MaxCalleeStackArgs = 0;
  uint8_t IMask = 0;
  uint8_t FMask = 0;
  /// Term ids of TUPLE slots. Only `__cbc_image_init` uses these, for InitString.
  std::vector<uint32_t> TypedSlots;
  /// AsmPrinter sets this so the file writer can prepend the InitString prologue
  /// once the string-pool offsets of the image blobs are known.
  bool NeedsImagePrologue = false;
  struct ExRegion {
    uint32_t Start = 0, End = 0, Target = 0;
  };
  std::vector<ExRegion> Regions;
};

/// One CBC method that gets a host N2C stub (not every method in the image).
/// Candidates: `__cbc_lib_start`, default-visibility externals, address-taken.
/// Index 0 is always `__cbc_lib_start` when wrap is set.
struct CBCExport {
  std::string Name;
  uint32_t Offset = 0; // pool Offset<MethodDefinition>
  bool DefaultVis = false;
  bool AddressTaken = false;
  /// The name the image holds for the method (agents/03): equal to Name unless short names are on and the method is
  /// local. The engine hashes this one; the ELF stub symbol keeps Name.
  std::string ImageName;
};

struct CBCImageInfo {
  uint32_t SizeBytes = 0;
  /// Non-zero image prefix. Empty skips the memcpy.
  std::string Blob;
  /// Little-endian u32 file offsets for IMAGE_ABS64 slots. Empty skips apply.
  std::string Relocs;
  /// The product's native symbols in `ld.native #i` order (agents/30): stored in the header as one
  /// NUL-separated string and a count.
  SmallVector<std::string, 0> Natives;
  /// agents/03 phase A: local methods get a short token as their name in the image. Methods that are
  /// `__cbc_lib_start`, `main`/`__cbc_main`, default-visibility or `cbc-export` keep their names.
  bool ShortNames = false;
  /// agents/24 level 1: methods whose code objects are byte-identical share one object in the image.
  bool FoldIdentical = false;
  /// Width of the padded ULEB placeholders in NameRelocs (1-5). Below 5 the referenced names go first in the pool so
  /// their offsets fit; the AsmPrinter bounds the prefix before it encodes the first method.
  unsigned NameOperandBytes = 5;
  /// agents/07 §5: the pointers of the data image that the loader fixes up by walking a chain through their slots.
  /// Sorted by slot. SlotAndKind is the slot offset (8-aligned) with bit 0 set for a function pointer; Payload is the
  /// signed image offset of the target, or for a function the index into ChainNames. The writer replaces the slot's
  /// word in Blob by `kind | target << 1 | wordsToNext << 33`, the target of a function being its export index.
  struct ChainRec {
    uint32_t SlotAndKind = 0;
    uint32_t Payload = 0;
  };
  std::vector<ChainRec> Chain;
  SmallVector<std::string, 0> ChainNames;
};

struct CBCFileBuildResult {
  std::string Bytes;
  /// Per input method, the name the image holds (empty when no short names were requested).
  SmallVector<std::string, 0> ImageNames;
  /// Methods whose code object was folded into an earlier identical one, and the bytes that saved.
  uint32_t FoldedMethods = 0;
  uint64_t FoldedBytes = 0;
  /// N2C stub candidates only; index 0 == __cbc_lib_start when present.
  SmallVector<CBCExport, 0> Exports;
};

/// Write a whole-program `.cbc` whose entry method is `main`.
/// AotDeps is a ':'-separated list of native library names (without lib/ .so).
/// When RequireLibStart is true, `__cbc_lib_start` must exist and is placed first.
CBCFileBuildResult buildCBCFile(ArrayRef<CBCCompiledMethod> Methods,
                                CBCImageInfo Image = {},
                                StringRef AotDeps = {},
                                bool RequireLibStart = false);

/// What the image consists of, for a link map (agents/24 §5.5.5, `-Map`).
struct CBCImageMap {
  /// Every method: name and the bytes of its code.
  SmallVector<std::pair<std::string, uint32_t>, 0> Methods;
  /// Parallel to Methods when short names are on: the token of each method (empty for a kept name).
  SmallVector<std::string, 0> ImageNames;
  uint32_t FoldedMethods = 0;
  uint64_t FoldedBytes = 0;
  uint64_t FileBytes = 0;      // the whole .cbc image
  uint64_t DataImageBytes = 0; // the data image that the globals were laid out in
  uint32_t Natives = 0;        // entries of the native table
};

class TargetMachine;

/// Store / take the link map data of the image the AsmPrinter built.
void CBCStoreMapOnTargetMachine(TargetMachine &TM, CBCImageMap Map);
CBCImageMap CBCTakeMapFromTargetMachine(TargetMachine &TM);

/// Store / take the export table produced by CBCAsmPrinter on CBCTargetMachine.
void CBCStoreExportsOnTargetMachine(TargetMachine &TM,
                                    SmallVector<CBCExport, 0> Exports);
SmallVector<CBCExport, 0> CBCTakeExportsFromTargetMachine(TargetMachine &TM);

} // namespace llvm

#endif
