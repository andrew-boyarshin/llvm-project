; REQUIRES: x86
;; Every linker option has a verdict in a CBC link (agents/37): forwarded to the deferred native link, consumed by the CBC
;; link, irrelevant (silent), or reported. The deferred link needs the engine libraries, so the lit test looks at its
;; command line (--cbc-print-deferred-link) and at the CBC link's own diagnostics.
; RUN: rm -rf %t && split-file %s %t && cd %t
; RUN: llvm-as a.ll -o a.bc

;; Forwarded: the output file properties reach the deferred command line, in order, before what the wrap needs.
; RUN: ld.lld --cbc a.bc -shared -soname=libx.so.1 -rpath=/opt/x --build-id -z now -z relro --hash-style=sysv -s \
; RUN:   -Bsymbolic --exclude-libs=ALL --dynamic-list=dl.list --wrap=foo --gc-sections --cbc-print-deferred-link -o x.so > fwd.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=FWD < fwd.log
; FWD: cbc-deferred-link: ld.lld -shared -o x.so {{.*}} --soname libx.so.1 --rpath /opt/x --build-id=sha1 -z now -z relro --hash-style sysv --strip-all -Bsymbolic --exclude-libs ALL --dynamic-list dl.list --wrap foo --gc-sections {{.*}}-z nodelete --no-as-needed -lcbcengine

;; Not forwarded: what the CBC link consumes or the wrap controls.
; RUN: FileCheck %s --check-prefix=NOFWD --implicit-check-not=--cbc --implicit-check-not=--version-script < fwd.log
; NOFWD: cbc-deferred-link: ld.lld

;; No warning for any of them; irrelevant options are silent.
; RUN: FileCheck %s --check-prefix=QUIET --implicit-check-not="is not supported" --implicit-check-not="is ignored" < fwd.log
; QUIET: cbc-deferred-link

;; Silent: options of other targets, LTO and tooling.
; RUN: ld.lld --cbc a.bc -shared --fix-cortex-a53-843419 --lto-O2 --thinlto-jobs=2 --plugin-opt=O2 --threads=1 --color-diagnostics -O1 \
; RUN:   -o n.so > n.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=NA --implicit-check-not="warning: --cbc" --implicit-check-not="error: --cbc" --allow-empty < n.log
; NA-NOT: --cbc:

;; Unsupported: warned, with the reason; --fatal-warnings makes it an error.
; RUN: ld.lld --cbc a.bc -shared --emit-relocs -Ttext=0x1000 -o w.so > w.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=WARN < w.log
; WARN: warning: --cbc: --emit-relocs is not supported (the CBC image has no relocations to keep)
; WARN: warning: --cbc: -Ttext=0x1000 is not supported (there is no linker script)
; RUN: not ld.lld --cbc a.bc -shared --emit-relocs --fatal-warnings -o w2.so 2>&1 | FileCheck %s --check-prefix=FATAL
; FATAL: error: --cbc: --emit-relocs is not supported

;; Every option of lld has a verdict in the table (a new option without one is found here).
; RUN: ld.lld --cbc-check-options 2>&1 | FileCheck %s --check-prefix=TABLE --allow-empty --implicit-check-not=cbc-option-unlisted
; TABLE-NOT: cbc-option-unlisted

;; --no-undefined cannot be checked without the host libraries: said, not silently skipped.
; RUN: ld.lld --cbc a.bc -shared --no-undefined -o u.so > u.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=NOUNDEF < u.log
; NOUNDEF: warning: --cbc: --no-undefined cannot be checked for the CBC code: libc or libcbcengine was not found

;; An option that would make the product wrong is an error.
; RUN: not ld.lld --cbc a.bc -r -o r.o 2>&1 | FileCheck %s --check-prefix=ERR
; ERR: error: --cbc: -r cannot be used

;; -soname is meaningless for an executable; -z delete would unload the host.
; RUN: ld.lld --cbc a.bc -soname=x -z delete --cbc-print-deferred-link -o e > e.log 2>&1 || true
; RUN: FileCheck %s --check-prefix=EXE < e.log
; EXE: warning: --cbc: -soname=x has no meaning for an executable
; EXE: warning: --cbc: -z delete is not forwarded

#--- dl.list
{ foo; };
#--- a.ll
target triple = "x86_64-unknown-linux-gnu"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i32 @main() { ret i32 0 }
!llvm.module.flags = !{!0}
!0 = !{i32 1, !"CBC", i32 1}
