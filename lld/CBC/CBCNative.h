//===- CBCNative.h ----------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLD_CBC_CBCNATIVE_H
#define LLD_CBC_CBCNATIVE_H

#include "lld/CBC/CBCLink.h"

#include "llvm/ADT/StringSet.h"

namespace llvm {
class Module;
}

namespace lld {
namespace cbc {

/// Scan native inputs, apply rules R1-R8 of agents/30 §4 against \p Composite
/// (before O2), fill \p Out.nativeForward / nativeSymbols and mark CBC
/// functions called from native code with the "cbc-export" attribute.
bool analyzeNativeInputs(llvm::Module &Composite,
                         llvm::ArrayRef<CBCNativeInput> Inputs,
                         const llvm::Triple &T, CBCLinkResult &Out,
                         const llvm::StringSet<> &Wrap);

/// The names that native inputs reference (the undefined symbols of the objects and of the archive members that the
/// link would extract). They are roots of the dead-code elimination (agents/24 §7): native code may call any CBC
/// definition of that name.
/// \p Defs, if given, receives the names that the same members define.
bool collectNativeUndefs(const llvm::Module &Composite,
                         llvm::ArrayRef<CBCNativeInput> Inputs,
                         const llvm::StringSet<> &Wrap, llvm::StringSet<> &Out,
                         llvm::StringSet<> *Defs = nullptr);

} // namespace cbc
} // namespace lld

#endif
