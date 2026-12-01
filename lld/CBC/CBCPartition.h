//===- CBCPartition.h -------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Level 1 native functions (agents/31): mode list, partition of the composite
// module into a bytecode module C and a host module N, host code generation.
//
//===----------------------------------------------------------------------===//

#ifndef LLD_CBC_CBCPARTITION_H
#define LLD_CBC_CBCPARTITION_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/CBCModeList.h"
#include "llvm/TargetParser/Triple.h"
#include <memory>

namespace lld {
namespace cbc {

/// Apply the mode list to the functions defined in \p M (before it is linked
/// into the composite): sets "cbc-mode"/"cbc-mode-origin".
void applyModeList(llvm::Module &M, const llvm::CBCModeList &List);

struct PartitionOptions {
  bool cloneInternal = true; // --cbc-native-clone=internal
  bool print = false;        // --cbc-print-partition
  bool remarks = false;      // --cbc-native-remarks (-Rcbc-native)
  bool warnHot = true;       // warn about native loops that call bytecode
};

/// Split \p C (the composite, before optimization). When any function is
/// native, \p N receives the host module; C keeps declarations for them and
/// the functions called from N are marked "cbc-export". Returns false after
/// reporting errors.
bool partitionComposite(llvm::Module &C, std::unique_ptr<llvm::Module> &N,
                        const PartitionOptions &Opts);

/// Optimize \p N and generate a host relocatable object.
bool compileNativeModule(llvm::Module &N, const llvm::Triple &Host,
                         llvm::SmallVectorImpl<char> &Obj);

} // namespace cbc
} // namespace lld

#endif
