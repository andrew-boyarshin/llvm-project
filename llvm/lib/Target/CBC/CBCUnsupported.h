//===- CBCUnsupported.h - What CBC bytecode cannot represent ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The single predicate behind Level 2 (agents/32): "must this function be
// compiled to host code?". Used by the classifier (clang -c and lld), by the
// fallback=error diagnostics and by CBCRejectUnsupportedIR.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_CBC_CBCUNSUPPORTED_H
#define LLVM_LIB_TARGET_CBC_CBCUNSUPPORTED_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/Compiler.h"
#include <string>
#include <utility>

namespace llvm {
class Function;
class FunctionType;
class Instruction;
class Module;

enum class CBCUnsupportedKind {
  InlineAsm,
  TargetIntrinsic,
  FPType,          // x86_fp80 / fp128 / ppc_fp128 value
  HalfType,        // half / bfloat value
  VectorSignature, // vector in the function type (own or callee's)
  FPSignature,     // fp80/fp128/half in the function type
};

struct CBCUnsupportedReason {
  CBCUnsupportedKind Kind = CBCUnsupportedKind::InlineAsm;
  const Instruction *I = nullptr; // first offending instruction, if any
  std::string Detail;

  /// "inline assembly", "target intrinsic 'llvm.x86...'", ...
  LLVM_ABI std::string str() const;
};

/// Can a call with this type cross the bytecode/native boundary? False for
/// vector, fp80, fp128, half and bfloat parameters/returns (also nested in
/// aggregates).
LLVM_ABI bool cbcSignatureLowerable(const FunctionType *FT);

/// Does \p F contain something CBC cannot represent? \p IgnoreSignature
/// skips the signature checks (used for always_inline functions that never
/// survive as a call target). Fills \p Why with the first reason.
LLVM_ABI bool cbcFunctionNeedsNative(const Function &F,
                                     CBCUnsupportedReason *Why = nullptr,
                                     bool IgnoreSignature = false);

/// Level 2 classifier: sets "cbc-mode"="native" and "cbc-auto" on functions
/// that need host code and have no explicit mode, and propagates through
/// always_inline callers. Returns true if anything changed.
LLVM_ABI bool cbcClassifyModule(Module &M);

/// New-PM wrapper registered at the pipeline start of the CBC target.
class CBCNativeClassifyPass : public RequiredPassInfoMixin<CBCNativeClassifyPass> {
public:
  LLVM_ABI PreservedAnalyses run(Module &M, ModuleAnalysisManager &);
};

} // namespace llvm

#endif
