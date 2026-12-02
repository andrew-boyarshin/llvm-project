//===- CBCGC.h --------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLD_CBC_CBCGC_H
#define LLD_CBC_CBCGC_H

#include "llvm/ADT/StringSet.h"
#include "llvm/TargetParser/Triple.h"
#include <functional>
#include <string>
#include <vector>

namespace llvm {
class Module;
}

namespace lld {
namespace cbc {

/// `--gc-sections` for the CBC composite (agents/36 D3): remove the definitions that no root reaches. Roots are the
/// definitions the product exports (default visibility: the version script has already hidden what it makes local),
/// `main`, the runtime functions that the backend introduces (libcalls, `__cbc*`, EH and emutls helpers), the
/// functions marked "cbc-export", members of `llvm.used` / `llvm.compiler.used`, the constructors and destructors of
/// `llvm.global_ctors` / `llvm.global_dtors` that are not tied to a variable, and \p ExtraRoots (`-u` symbols and the
/// symbols that native inputs reference). A constructor tied to a variable without a comdat
/// (the third field of its entry) is live exactly when the variable is; one tied to a comdat variable is a root, as
/// in a native link. Unused declarations are removed too. \p Removed receives the names of what was removed.
void gcComposite(llvm::Module &M, const llvm::Triple &T,
                 const llvm::StringSet<> &ExtraRoots,
                 const std::function<bool(llvm::StringRef)> &IsRoot,
                 std::vector<std::string> &Removed);

} // namespace cbc
} // namespace lld

#endif
