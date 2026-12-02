add_lld_library(lldCBC
  CBCGC.cpp
  CBCLink.cpp
  CBCNative.cpp
  CBCPartition.cpp
  CBCWrap.cpp

  LINK_COMPONENTS
  ${LLVM_TARGETS_TO_BUILD}
  Analysis
  BitReader
  CodeGen
  Core
  Demangle
  IPO
  IRReader
  Linker
  MC
  Object
  Passes
  ScalarOpts
  Support
  Target
  TargetParser
  TransformUtils

  LINK_LIBS
  lldCommon

  DEPENDS
  intrinsics_gen
)

# CBCTargetMachine (codegen export table) lives under llvm/lib/Target/CBC.
target_include_directories(lldCBC PRIVATE
  ${LLVM_MAIN_SRC_DIR}/lib/Target/CBC)
