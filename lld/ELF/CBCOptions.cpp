//===- CBCOptions.cpp -----------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "CBCOptions.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSwitch.h"

using namespace llvm;
using namespace lld::elf;

namespace {

struct Entry {
  const char *name;
  CBCVerdict verdict;
  const char *reason;
};

constexpr CBCVerdict F = CBCVerdict::Forward, B = CBCVerdict::Both, I = CBCVerdict::Image, N = CBCVerdict::NA,
                     W = CBCVerdict::Warn, X = CBCVerdict::Error;

// agents/24 §5.5. Forward: position-insensitive properties of the output ELF and of the native part.
const Entry table[] = {
    // output file properties
    {"build-id", F, ""}, {"rpath", F, ""}, {"enable-new-dtags", F, ""}, {"disable-new-dtags", F, ""},
    {"hash-style", F, ""}, {"strip-all", F, ""}, {"strip-debug", F, ""}, {"compress-debug-sections", F, ""},
    {"compress-sections", F, ""}, {"pack-dyn-relocs", F, ""}, {"use-android-relr-tags", F, ""},
    {"no-use-android-relr-tags", F, ""}, {"rosegment", F, ""}, {"no-rosegment", F, ""}, {"xosegment", F, ""},
    {"no-xosegment", F, ""}, {"relax", F, ""}, {"no-relax", F, ""}, {"Map", F, ""}, {"print-map", F, ""},
    {"print-icf-sections", F, ""}, {"no-print-icf-sections", F, ""}, {"print-memory-usage", F, ""}, {"trace", F, ""},
    {"trace-symbol", F, ""}, {"cref", F, ""}, {"sysroot", F, ""}, {"eh-frame-hdr", F, ""}, {"no-eh-frame-hdr", F, ""},
    {"gdb-index", F, ""}, {"no-gdb-index", F, ""}, {"gnu-unique", F, ""}, {"no-gnu-unique", F, ""},
    {"apply-dynamic-relocs", F, ""}, {"no-apply-dynamic-relocs", F, ""}, {"branch-to-branch", F, ""},
    {"no-branch-to-branch", F, ""}, {"optimize-bb-jumps", F, ""}, {"no-optimize-bb-jumps", F, ""},
    {"execute-only", F, ""}, {"no-execute-only", F, ""}, {"android-memtag-note", F, ""},
    {"no-android-memtag-note", F, ""}, {"check-sections", F, ""}, {"no-check-sections", F, ""},
    {"check-dynamic-relocations", F, ""}, {"no-check-dynamic-relocations", F, ""}, {"init", F, ""}, {"fini", F, ""},
    {"filter", F, ""}, {"auxiliary", F, ""}, {"pic-veneer", F, ""}, {"icf=none", F, ""},
    {"discard-all", F, ""}, {"discard-locals", F, ""}, {"discard-none", F, ""},
    {"retain-symbols-file", F, ""}, {"rpath-link", F, ""}, {"warn-execstack", F, ""}, {"warn-shared-textrel", F, ""},
    {"ignore-function-address-equality", F, ""},
    {"ignore-data-address-equality", F, ""}, {"keep-unique", F, ""},
    // diagnostics policy of the native link
    {"fatal-warnings", F, ""}, {"no-fatal-warnings", F, ""}, {"no-warnings", F, ""}, {"warn-common", F, ""},
    {"no-warn-common", F, ""}, {"warn-backrefs", F, ""}, {"no-warn-backrefs", F, ""},
    {"warn-backrefs-exclude", F, ""}, {"warn-ifunc-textrel", F, ""}, {"no-warn-ifunc-textrel", F, ""},
    {"noinhibit-exec", F, ""}, {"no-warn-mismatch", F, ""},
    // undefined-symbol checks of the native part (agents/24 §5.5.7)
    {"no-undefined", F, ""}, {"allow-shlib-undefined", F, ""}, {"no-allow-shlib-undefined", F, ""},
    {"unresolved-symbols", F, ""}, {"warn-unresolved-symbols", F, ""}, {"error-unresolved-symbols", F, ""},
    {"undefined-version", F, ""}, {"no-undefined-version", F, ""}, {"allow-multiple-definition", F, ""},
    {"no-allow-multiple-definition", F, ""},
    // symbol binding of the native part (agents/24 §5.5.3)
    {"Bsymbolic", F, ""}, {"Bsymbolic-functions", F, ""}, {"Bsymbolic-non-weak", F, ""},
    {"Bsymbolic-non-weak-functions", F, ""}, {"Bno-symbolic", F, ""},
    // soname and z are filtered by the caller
    {"soname", F, ""}, {"z", F, ""},
    // consumed by the CBC link and forwarded
    {"exclude-libs", B, ""}, {"dynamic-list", B, ""}, {"export-dynamic-symbol", B, ""},
    {"export-dynamic-symbol-list", B, ""}, {"wrap", B, ""}, {"gc-sections", B, ""}, {"no-gc-sections", B, ""}, {"icf=all", B, ""}, {"icf=safe", B, ""},
    {"defsym", B, ""},
    // consumed by the CBC link
    {"undefined", I, ""}, {"export-dynamic", I, ""}, {"no-export-dynamic", I, ""}, {"version-script", I, ""},
    {"dependent-libraries", I, ""}, {"no-dependent-libraries", I, ""}, {"print-gc-sections", I, ""},
    {"no-print-gc-sections", I, ""}, {"shared", I, ""}, {"crt", I, ""}, {"no-native-validation", I, ""},
    {"o", I, ""}, {"L", I, ""}, {"l", I, ""}, {"library", I, ""}, {"library-path", I, ""}, {"whole-archive", I, ""},
    {"no-whole-archive", I, ""}, {"start-group", I, ""}, {"end-group", I, ""},
    // the wrap controls them
    {"as-needed", N, ""}, {"no-as-needed", N, ""}, {"Bdynamic", N, ""}, {"Bstatic", N, ""}, {"push-state", N, ""},
    {"pop-state", N, ""}, {"pie", N, ""}, {"no-pie", N, ""},
    // target specific, other architectures
    {"be8", N, ""}, {"fix-cortex-a53-843419", N, ""}, {"fix-cortex-a8", N, ""}, {"toc-optimize", N, ""},
    {"no-toc-optimize", N, ""}, {"pcrel-optimize", N, ""}, {"no-pcrel-optimize", N, ""}, {"power10-stubs", N, ""},
    {"no-power10-stubs", N, ""}, {"mips-got-size", N, ""}, {"cmse-implib", N, ""}, {"in-implib", N, ""},
    {"out-implib", N, ""}, {"target1-rel", N, ""}, {"target1-abs", N, ""}, {"target2", N, ""}, {"EB", N, ""},
    {"EL", N, ""}, {"m", N, ""}, {"merge-exidx-entries", N, ""}, {"no-merge-exidx-entries", N, ""},
    {"relax-gp", N, ""}, {"no-relax-gp", N, ""}, {"split-stack-adjust-size", N, ""},
    // diagnostics and tooling of the CBC link itself
    {"d", N, ""}, {"g", N, ""}, {"G", N, ""}, {"long-plt", N, ""}, {"secure-plt", N, ""}, {"no-add-needed", N, ""},
    {"no-copy-dt-needed-entries", N, ""}, {"no-ctors-in-init-array", N, ""}, {"no-keep-memory", N, ""},
    {"sort-common", N, ""}, {"stats", N, ""}, {"warn-once", N, ""},
    {"version", N, ""}, {"help", N, ""}, {"v", N, ""}, {"verbose", N, ""}, {"threads", N, ""},
    {"color-diagnostics", N, ""}, {"error-limit", N, ""}, {"error-handling-script", N, ""}, {"reproduce", N, ""},
    {"rsp-quoting", N, ""}, {"vs-diagnostics", N, ""}, {"package-metadata", N, ""}, {"dependency-file", N, ""},
    {"demangle", N, ""}, {"no-demangle", N, ""}, {"mmap-output-file", N, ""}, {"no-mmap-output-file", N, ""},
    {"debug-names", N, ""}, {"no-debug-names", N, ""}, {"load-pass-plugin", N, ""}, {"mllvm", N, ""},
    {"disable-verify", N, ""}, {"save-temps", N, ""}, {"print-archive-stats", N, ""}, {"why-extract", N, ""},
    {"why-live", N, ""}, {"time-trace", N, ""}, {"time-trace-granularity", N, ""}, {"O", N, ""},
    {"call-graph-ordering-file", N, ""}, {"call-graph-profile-sort", N, ""}, {"symbol-ordering-file", N, ""},
    {"warn-symbol-ordering", N, ""}, {"no-warn-symbol-ordering", N, ""}, {"print-symbol-order", N, ""},
    {"remap-inputs", N, ""}, {"remap-inputs-file", N, ""}, {"shuffle-sections", N, ""},
    {"randomize-section-padding", N, ""}, {"irpgo-profile", N, ""}, {"chroot", N, ""}, {"fat-lto-objects", N, ""},
    {"no-fat-lto-objects", N, ""}, {"verbose-bp-section-orderer", N, ""},
    // unsupported
    {"emit-relocs", W, "the CBC image has no relocations to keep"},
    {"orphan-handling", W, "there is no linker script"}, {"section-start", W, "there are no output sections to place"},
    {"Ttext", W, "there is no linker script"}, {"Tdata", W, "there is no linker script"},
    {"Tbss", W, "there is no linker script"}, {"Ttext-segment", W, "there is no linker script"},
    {"image-base", W, "the product is position independent"}, {"script", W, "linker scripts are not supported"},
    {"default-script", W, "linker scripts are not supported"}, {"sort-section", W, "there is no linker script"},
    {"oformat", W, "the output is an ELF shared object or executable"}, {"format", W, "inputs are bitcode and ELF"},
    {"nmagic", W, "the product is dynamic"}, {"omagic", W, "the product is dynamic"},
    {"no-nmagic", W, "the product is dynamic"}, {"no-omagic", W, "the product is dynamic"},
    {"just-symbols", W, "not supported"}, {"unique", W, "there is no linker script"},
    {"enable-non-contiguous-regions", W, "there is no linker script"},
    {"force-group-allocation", W, "not supported"}, {"nostdlib", W, "the toolchain's own libraries are needed"},
    {"entry", W, "the entry of a CBC product is its image start function"},
    {"dynamic-linker", W, "the executable wrap uses the toolchain's dynamic linker"},
    {"no-dynamic-linker", W, "the executable wrap uses the toolchain's dynamic linker"},
    {"undefined-glob", W, "not supported"}, {"start-lib", W, "not supported"}, {"end-lib", W, "not supported"},
    {"relocatable", X, "a CBC link produces a shared object or an executable, not relocatable output"},
};

} // namespace

static const StringMap<Entry> &entries() {
  static const StringMap<Entry> map = [] {
    StringMap<Entry> m;
    for (const Entry &e : table)
      m.try_emplace(e.name, e);
    return m;
  }();
  return map;
}

// The families whose members are many and all alike.
static bool inFamily(StringRef name) {
  return name.starts_with("cbc-") || name.starts_with("no-cbc-") || name == "cbc" || name.starts_with("lto") ||
         name.starts_with("no-lto") || name.starts_with("no-bp-") || name.starts_with("thinlto") ||
         name.starts_with("plugin") || name.starts_with("opt-remarks") || name.starts_with("bp-");
}

bool lld::elf::cbcOptionListed(StringRef name) { return inFamily(name) || entries().contains(name); }

CBCOptionInfo lld::elf::cbcOptionVerdict(StringRef name) {
  if (inFamily(name))
    return {CBCVerdict::NA, ""};
  auto it = entries().find(name);
  if (it == entries().end())
    return {CBCVerdict::Warn, "it has no effect in a CBC link"};
  return {it->second.verdict, it->second.reason};
}
