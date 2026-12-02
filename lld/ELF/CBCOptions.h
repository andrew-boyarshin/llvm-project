//===- CBCOptions.h ---------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// What every linker option means in a CBC link (agents/37 §3.1).
//
//===----------------------------------------------------------------------===//

#ifndef LLD_ELF_CBC_OPTIONS_H
#define LLD_ELF_CBC_OPTIONS_H

#include "llvm/ADT/StringRef.h"

namespace lld::elf {

enum class CBCVerdict {
  Forward, // passed unchanged to the deferred native link
  Both,    // consumed by the CBC link and forwarded
  Image,   // consumed by the CBC link
  NA,      // no meaning for a CBC product: silent
  Warn,    // unsupported: warning
  Error,   // unsupported: the product would be wrong
};

struct CBCOptionInfo {
  CBCVerdict verdict;
  const char *reason; // for Warn / Error
};

/// The verdict for the option \p name (the unaliased option's name without prefix and without a trailing '='). Every
/// option that is not in the table is a Warn.
CBCOptionInfo cbcOptionVerdict(llvm::StringRef name);

/// Does the table (or one of its families) give \p name a verdict? A new option of lld without one is found by
/// `--cbc-check-options`, which a lit test runs.
bool cbcOptionListed(llvm::StringRef name);

} // namespace lld::elf

#endif
