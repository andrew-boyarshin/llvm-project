# 12 — Worked Examples

Small C and C++ programs followed through the toolchain as it is today: the optimized IR that reaches code
generation, the instructions the backend selects, and the bytes of the `.cbc` method. Every listing in
this document was produced by the commands of §1 (x86-64 Linux flavour); nothing is quoted from older
documents. The examples show the conventions of the C target (`01 §3`, `01 §3.5`): integer arguments in
`IR1..IR6`, floats in `FR0..FR7`, results in `IR1`/`IR2` and `FR0`/`FR1`, `IR8..IR13` callee-saved, `IRACC` reserved,
all calls (CBC and native) preserve only the callee-saved registers. The document does not specify the ISA, the file
format or the passes; it points to the documents that do.

Related: `02 §4` (encodings), `03 §8` (code block), `06-backend.md` (selection), `07 §4`, `07 §3` (entry, image),
`08 §5` (EH lowering), `13 §4.2`, `13 §4.3` (`ld.fnptr`, `call.c.indirect`), `01 §5` (call instructions).

## 1. Regenerating the listings

### 1.1 Commands

The listings come from a real link, not from `llc -S`: `llc -march=cbc -S` prints only functions without
branches and without `ld.fnptr` (the assembly printer is a debugging aid, `06 §9.1`), and it does not run the
link-time pipeline. With the Cangjie SDK environment sourced (`source <sdk>/cangjie/envsetup.sh`, needed by the
`-fcbc` link) and `B=build-install-release/bin`:

```sh
# C / C++ shared library; the examples mark their API functions visibility("default") so that they survive the link
$B/clang -fcbc -O2 -shared -fPIC -o ex.so ex.c \
    -Wl,-mllvm=-cbc-print-instructions=ex.tsv \
    -Wl,-mllvm=-cbc-save-module=ex.mod.ll \
    -Wl,--cbc-emit=ex.cbc
$B/clang -fcbc -O2 -o ex ex.c <same -Wl options>        # PIE executable (§4, §11): a program with main
$B/clang++ -fcbc -O2 -shared -fPIC -o ex.so ex.cpp <...> # C++ (§10)
$B/clang -fcbc -O2 -shared -fPIC -Wl,-mllvm=-cbc-print-globals=ex.glob ...   # data image layout (§4)
$B/llc -march=cbc -print-after=expand-variadics ex.mod.ll -o /dev/null       # IR after one codegen IR pass (§9, §10);
$B/llc -march=cbc -print-after=cbc-lower-eh     ex.mod.ll -o /dev/null       # prints the whole module: pick the function
```

Each example is the C/C++ source at its head, saved as one file; the functions shown by name carry
`__attribute__((visibility("default")))` (the `-fcbc` compile defaults to hidden visibility and the link internalizes
what is not exported). §2, §3, §5–§8 link as shared libraries; §4 and §11 need `main` and link as a PIE; §10 uses `clang++`;
§9 and §10 print the IR after the pass named in the command above. The `.tsv` and the `.cbc` also contain the runtime
functions the link adds (`__cbc_check_host`, `__cbc_eh_select`, ...); the listings pick the methods of the example by name.

| Artifact | What it holds |
|---|---|
| `ex.mod.ll` | the merged module after the LTO pipeline, before CBC code generation (`-cbc-save-module`, `24-lld-integration.md`); the "IR" of each example (`unnamed` attributes, `!tbaa`, `!guid` and the runtime functions the link adds are dropped from the listings) |
| `ex.tsv` | one `F` line per method, `B` per basic block (with successors), `I` per instruction: encoded size, MIR opcode, operands (`-cbc-print-instructions`, `06-backend.md`). The sizes are those of the final code when every displacement fits `s16` (all examples; the sum is checked against the code block's `codeSize`) |
| `ex.cbc` | the image the writer produced (`--cbc-emit`, `24-lld-integration.md`); a method's code block is located by the script of Appendix A and cut into instructions with the sizes of the `.tsv` |
| `ex.glob` | one line per image global: offset, size, alignment, initialized, constant, linkage, name; `ex.glob.relocs`: pointer slots |

### 1.2 Notation of the listings

* `offset: bytes   assembler`. Offsets are positions in the method's code. The assembler text follows the
  assembly printer (`mov.W64`, `ret.W64`, `ld.raw.mem.32 d, base, disp`, `st.raw.mem.32 s, base, disp`, `lea.s`,
  `lea.frame`, `call.c`, `ld.fnptr`); where the printer has no text (branches print without condition and target)
  the listing writes `bcc64.lt l, r, target`, `jump target`, with the condition of `02 §3` (`eq ne lt ge ult uge`).
  `mov.W64 d, 0` is encoded as a move from `irz` (`-cbc-mov-zero-reg`, default on), 2 bytes instead of 3.
* The opcode bytes are those of `llvm/lib/Target/CBC/MCTargetDesc/CBCOpcodes.h`, which is generated from the engine's
  `src/cbc/isa_opcodes.h` (`13-engine-changes.md`); the numbers in the opcode table of `02 §2` are not authoritative when the two
  differ. Examples: `47` is `RegGroup` (selector `1` = ret, `3` = fret, `a` = `lea.frame`, `e` = `ld.fcb`), `46` is
  `RegSymGroup` (selector `d` = `ld.fnptr`), `b7` is `call.c`, `b6` is `call.c.indirect`, `64`/`65` are the raw loads and
  stores, `80` is `lea.s`, `36`/`38` are `Binary64`/`BinaryImm64`.
* **Names.** `call.c` and `ld.fnptr` carry the callee's name as a string-pool offset in a padded ULEB of fixed width
  (3 bytes in these images, `-cbc-name-operand-bytes`; `03 §8`), then `stackWords` for `call.c`. The listings show the
  bytes; the value of the offset is not meaningful outside its image. Calls inside `__cbc_image_init` use unpadded ULEBs (§11).
* **Code block.** Each method is preceded by `untypedSlotCount, stackAllocSigsCount, ohmSlotCount, usedNonVolIRegMask,
  usedNonVolFRegMask, maxCalleeStackArgsCount, mayHaveNativeCalls, untypedMemSize, usesAlloca, codeSize, 0` and followed by
  `sourceInfo = 0, exTable, liveness, stackPtrs = 0` (`03 §8`). Only the fields that are not 0 are mentioned below.
* **State points.** Every `call.c`/`call.c.indirect` is a state point (`01 §5.1`). The methods of these examples have no
  typed slots, so their liveness map is empty (zero length) and nothing is recorded per call; `mayHaveNativeCalls` is 1 for every method with a call.

## 2. Straight-line integer code

```c
long add3(long a, long b, long c) { return a + b + c; }
```

```llvm
define i64 @add3(i64 %a, i64 %b, i64 %c) {
  %add = add nsw i64 %b, %a
  %add1 = add nsw i64 %add, %c
  ret i64 %add1
}
```

```
add3:                         ; 8 bytes of code, code block header all zero except codeSize = 08
 0: 36 01 21      add.w64 ir1, ir2, ir1     ; Binary64: op add (0) d=1 | l=2 r=1
 3: 36 01 13      add.w64 ir1, ir1, ir3     ; l=1 r=3
 6: 47 11         ret.W64 ir1               ; RegGroup, selector 1 (ret64) | IR1
```

Every integer ALU instruction is emitted in the 3-address `Binary32/64` form (3 bytes), also when `d == l`; the 2-address
short forms of `02 §4.3` are not selected (§12). `ret` always names `IR1`; the value is already there.

## 3. A loop with a load and a back edge

```c
long sum(const int *p, long n) {
  long s = 0;
  for (long i = 0; i < n; ++i) s += p[i];
  return s;
}
```

IR after `-O2` (the loop is rotated; a guard branch precedes it):

```llvm
define i64 @sum(ptr %p, i64 %n) {
entry:
  %cmp4 = icmp sgt i64 %n, 0
  br i1 %cmp4, label %for.body, label %for.cond.cleanup
for.cond.cleanup:
  %s.0.lcssa = phi i64 [ 0, %entry ], [ %add, %for.body ]
  ret i64 %s.0.lcssa
for.body:
  %i.06 = phi i64 [ %inc, %for.body ], [ 0, %entry ]
  %s.05 = phi i64 [ %add, %for.body ], [ 0, %entry ]
  %arrayidx = getelementptr inbounds nuw [4 x i8], ptr %p, i64 %i.06
  %0 = load i32, ptr %arrayidx, align 4
  %conv = sext i32 %0 to i64
  %add = add nsw i64 %s.05, %conv
  %inc = add nuw nsw i64 %i.06, 1
  %exitcond.not = icmp eq i64 %inc, %n
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body
}
```

```
sum:                                          ; IR1 = p, IR2 = n; code size 45
 0: 15 30            mov.W64 ir3, 0                      ; s = 0 (move from irz)
 2: 17 41 00         mov.W64 ir4, 1                      ; Mov64i: [d=4 | lo4=1] sleb(0)
 5: 08 24 20 00      bcc64.lt ir2, ir4, .Lexit           ; Bcc64Lt [l=2 r=4] s16 = 32 (end 9 → 41): n < 1
 9: 15 30            mov.W64 ir3, 0                      ; (redundant)
.Lloop:                                       ; the loop was strength-reduced: IR1 = &p[i], IR2 = remaining count
11: 64 41 20 00      ld.raw.mem.32 ir4, ir1, 0           ; LoadRawMemory [d=4 b=1] [ldk=2 (32) | lo4=0] sleb(0)
15: 38 c4 40 02      lsli.w64 ir4, ir4, 32               ; BinaryImm64 op lsl (12) d=4 | l=4 lo4=0, sleb(2) → 32
19: 38 b4 40 02      asri.w64 ir4, ir4, 32               ; op asr (11): together the sext of the i32
23: 36 03 34         add.w64 ir3, ir3, ir4               ; s += v
26: 38 01 14 00      addi.w64 ir1, ir1, 4                ; p++
30: 38 02 2f 7f      addi.w64 ir2, ir2, -1               ; lo4 = 0xf, sleb(-1) = 7f → −1
34: 06 20 03 00      bcc64.eq ir2, irz, .Lexit           ; Bcc64Eq [l=2 r=0] s16 = 3 (end 38 → 41)
38: 12 e2 ff         jump .Lloop                         ; Jump s16 = −30 (end 41 → 11)
.Lexit:
41: 15 13            mov.W64 ir1, ir3
43: 47 11            ret.W64 ir1
```

Notes:

* **No safepoint.** The loop contains no `gcpoint`: the backend never emits `GcPoint` (`01-cbc-platform-facts.md`), a loop without calls is not
  interruptible by a stop-the-world request of another runtime thread, and no liveness record exists for the loop.
* The loaded `i32` is zero-extended by `ld.raw.mem.32`; the sign extension is the `lsli 32; asri 32` pair (the engine's
  `s32to64` load kind is not used, §12).
* The back edge is a `jump` behind a conditional exit (`bcc64.eq ... .Lexit` + `jump .Lloop`), 3 + 4 bytes. Branches carry
  `s16` displacements and are widened only when a method is large (`06 §9.1`).

## 4. Globals, a native call and the data image

```c
#include <stdio.h>
static int counter;
const char *msg = "hi";
int main(void) { counter++; puts(msg); return counter; }
```

`main` is renamed `__cbc_main` by the entry synthesis (`07 §4`). The data image (`07 §3`) holds every global of the
program, including those of the runtime library the link adds. Initialized globals come first, sorted by alignment
(`-cbc-print-globals`):

| Global | Offset | Size | Initial bytes in the blob `B` |
|---|---|---|---|
| `msg` | 0 | 8 | `2a 01 00 00 00 00 00 00`: a **chain word** (below), not the address |
| `.str.3`, `.str.1` (runtime messages) | 8, 130 | 122, 19 | text |
| `.str` | 149 | 3 | `68 69 00` |
| `counter` | 208 | 4 | zero, not in the blob (`|B|` = 152 = the initialized prefix) |

The pointer `msg → .str` is an `ImageAbs` pointer. It is chained (`07 §5`, `07 §5.1`): the writer replaces the slot by
`(149 << 1) | kind 0 | gap << 33` = `0x12a` with gap 0 (last slot), and `__cbc_apply_chain` (§11) turns it into
`image + 149` at load time. `ex.glob.relocs` lists the slot (`image 0 149`).

```
__cbc_main:                                      ; code block: irmask 01 (IR8), mayHaveNativeCalls 1; code size 30
 0: 80 81 00         lea.s ir8, ir1, @image               ; LeaStatic [d=8 s=1] field ref 0 (the image); ir1 = dead base-ref
 3: 64 18 20 0d      ld.raw.mem.32 ir1, ir8, 208          ; disp 208 = lo4 0 | sleb(13)
 7: 37 01 11 00      addi.w32 ir1, ir1, 1                 ; BinaryImm32
11: 65 18 20 0d      st.raw.mem.32 ir1, ir8, 208
15: 64 18 b0 00      ld.raw.mem.64 ir1, ir8, 0            ; ldk 11 (64 bit): msg
19: b7 eb 83 00 00   call.c puts, 0                        ; name (3 bytes), stackWords 0; state point at 24
24: 64 18 20 0d      ld.raw.mem.32 ir1, ir8, 208          ; counter is reloaded, not kept
28: 47 11            ret.W64 ir1
```

* `lea.s` gives the engine's image base in `ir8`, a callee-saved register, so the image address survives the native call;
  `counter` is reloaded from memory after it. There is one call-preserved mask for every call, native or CBC: all volatile
  registers are clobbered (`06 §3`). The engine saves `IR8` for the method (`usedNonVolIRegMask` = `01`).
* `puts` is not defined by any input, so `call.c` is resolved at run time by the image's resolver, a `dlsym` in the host
  ELF (`01 §5`); the engine calls it through its interpreter-to-native adapter with the arguments in `IR1..`.
* The upper half of `IR1` is undefined after `addi.w32`; `__cbc_entry` (§11) sign-extends the `int` result.

## 5. Two-register return and `sret`

```c
struct P { long x, y; };                       /* INTEGER, INTEGER → IR1, IR2 */
struct P mk(long a) { return (struct P){ a, a + 1 }; }
struct B { long v[4]; };                       /* MEMORY → hidden sret pointer in IR1 */
struct B big(long a) { struct B b = {{a, a, a, a}}; return b; }
```

```llvm
define { i64, i64 } @mk(i64 %a)                         ; clang's SysV coercion of struct P
define void @big(ptr sret(%struct.B) align 8 %agg.result, i64 %a)
```

```
mk:                                  ; IR1 = a
 0: 38 02 11 00   addi.w64 ir2, ir1, 1          ; BinaryImm64 add d=2 | l=1 lo4=1 sleb(0)
 4: 47 11         ret.W64 ir1                   ; IR1 = x = a (untouched), IR2 = y

big:                                 ; IR1 = agg.result, IR2 = a
 0: 65 21 38 01   st.raw.mem.64 ir2, ir1, 24    ; StoreRawMemory [s=2 b=1] [stk=3 (64) | lo4=8] sleb(1)
 4: 65 21 30 01   st.raw.mem.64 ir2, ir1, 16
 8: 65 21 38 00   st.raw.mem.64 ir2, ir1, 8
12: 65 21 30 00   st.raw.mem.64 ir2, ir1, 0
16: 47 11         ret.W64 ir1                   ; the sret pointer is an ordinary first argument
```

The C2 convention returns up to two integer (`IR1`, `IR2`) or two float (`FR0`, `FR1`) registers, for CBC and native
callees alike (`01 §3.5`); aggregates that do not fit are returned through a hidden pointer that is a plain first integer
argument (`06 §6.1`). The stores of `big` appear in descending order because the DAG scheduler orders them so; nothing
depends on it.

## 6. An escaping local in the frame

```c
void use(int *);
int f(void) { int x = 1; use(&x); return x; }
```

```llvm
define i32 @f() {
  %x = alloca i32, align 4
  store i32 1, ptr %x, align 4
  call void @use(ptr noundef nonnull %x)
  %0 = load i32, ptr %x, align 4
  ret i32 %0
}
```

```
f:                                   ; header: irmask 01 (IR8), mayHaveNativeCalls 1, untypedMemSize = 16, usesAlloca = 0
 0: 47 a8 0c 00 00 00   lea.frame ir8, 12            ; RegGroup [sel 10 | d=8] u32 disp: &x
 6: 17 11 00            mov.W64 ir1, 1
 9: 65 18 20 00         st.raw.mem.32 ir1, ir8, 0    ; x = 1
13: 15 18               mov.W64 ir1, ir8             ; &x → first argument
15: b7 dd 83 00 00      call.c use, 0
20: 64 18 20 00         ld.raw.mem.32 ir1, ir8, 0    ; x, reloaded from memory
24: 47 11               ret.W64 ir1
```

`x` lives in the 16-byte untyped memory block of the interpreter frame (`untypedMemSize`, a multiple of 16; the
backend places `x` at displacement 12, the engine zeroes the block). The address is kept in the callee-saved `ir8` across
the call; it stays valid even if the call grows the fiber stack, because a frame does not move (`04 §5.2`, `01 §7`).
There is no prologue and no epilogue: the engine allocates the block and saves `IR8`. A dynamic `alloca` would be the
`alloca` instruction and set `usesAlloca` (`04 §5.3`; `llvm/test/CodeGen/CBC/frame-mem.ll`).

## 7. Floating point

```c
#include <math.h>
double hyp(double a, double b) { return sqrt(a * a + b * b); }
double i2d(int i) { return i; }
```

```llvm
define double @hyp(double %a, double %b) {
  %mul1 = fmul double %b, %b
  %0 = tail call double @llvm.fmuladd.f64(double %a, double %a, double %mul1)
  %sqrt = tail call double @llvm.sqrt.f64(double %0)
  ret double %sqrt
}
```

```
hyp:                                  ; FR0 = a, FR1 = b
 0: 4d 21 11   fmul.w64 fr1, fr1, fr1     ; Float64 [op fmul (2) | d=1] [l=1 r=1]
 3: 4d 20 00   fmul.w64 fr0, fr0, fr0     ; llvm.fmuladd is expanded: the ISA has no fma
 6: 4d 00 01   fadd.w64 fr0, fr0, fr1     ; op fadd (0)
 9: 4d 70 00   fsqrt.w64 fr0, fr0         ; unary: [op fsqrt (7) | d=0] [0 | s=0]
12: 47 30      fret.W64 fr0               ; RegGroup selector 3 (fret64) | FR0

i2d:                                  ; IR1 = i
 0: 39 a4 01   cvt f64, i32, fr0, ir1     ; Cast [to = F64 (0xa) | from = I32 (4)] [d=0 | s=1]
 3: 47 30      fret.W64 fr0
```

Float values are passed and returned in `FR0..`; there is no `frem`, `fma` or `floor` instruction, so those are native
`libm` calls (`06 §4.9`).

## 8. Function pointers

```c
#include <stddef.h>
static int cmp_asc(int a, int b)  { return a - b; }
static int cmp_desc(int a, int b) { return b - a; }

__attribute__((noinline))
static void isort(int *v, size_t n, int (*cmp)(int, int)) {
  for (size_t i = 1; i < n; i++)
    for (size_t j = i; j > 0 && cmp(v[j - 1], v[j]) > 0; j--) {
      int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t;
    }
}
void sort_up(int *v, size_t n)   { isort(v, n, cmp_asc); }
void sort_down(int *v, size_t n) { isort(v, n, cmp_desc); }
```

`isort` has two callers with different comparators, so the call `cmp(...)` stays an indirect call, and `cmp_asc` and
`cmp_desc` are address-taken, so they are kept as methods and exported: `ld.fnptr` can only name a function that has a
trampoline (`13 §4.2`, `01 §5`).

### 8.1 Taking the address

```llvm
define void @sort_up(ptr %v, i64 %n) {
  tail call fastcc void @isort(ptr %v, i64 %n, ptr nonnull @cmp_asc)
  ret void
}
```

```
sort_up:                              ; IR1 = v, IR2 = n
 0: 46 d3 bb 82 00   ld.fnptr ir3, @cmp_asc       ; RegSymGroup [sel 13 (LoadFuncPtr) | d=3], name offset (3 bytes)
 5: b7 c3 82 00 00   call.c isort, 0
10: 47 11            ret.W64 ir1
```

`ld.fnptr` is a rewrite-time constant: the engine puts the address of `cmp_asc`'s **trampoline** (a host-ELF stub
that native code can call) into the method's RT code; it is not a state point and is stable for the life of the
process, so `==`, ordering and the conversion to `uintptr_t` and back work. The method encodings of the comparators
differ only in the operand order (`cmp_asc`: `35 11 12  sub.w32 ir1, ir1, ir2`; `cmp_desc`: `35 11 21`), each followed
by `47 11`. Trampolines: `25-cbc-native-libraries.md`, `04 §7.1`.

### 8.2 Calling through the pointer

```llvm
%0 = getelementptr [4 x i8], ptr %v, i64 %j.031
%arrayidx = getelementptr i8, ptr %0, i64 -4
%1 = load i32, ptr %arrayidx, align 4
%2 = load i32, ptr %0, align 4
%call = tail call i32 %cmp(i32 %1, i32 %2), !callees !100
```

```
isort:                                ; IR1 = v, IR2 = n, IR3 = cmp; header: irmask 3f (IR8..IR13), untypedSlotCount 1; 97 bytes
 0: 15 83            mov.W64 ir8, ir3                ; cmp, kept in a callee-saved register
 2: 15 a1            mov.W64 ir10, ir1               ; ir10 = &v[i-1]
 4: 17 12 00         mov.W64 ir1, 2
 7: 51 23 00         st.frame ir2, 0                 ; StoreUntyped: n spilled to untyped slot 0
10: 0a 21 51 00      bcc64.ult ir2, ir1, .Lret       ; n < 2
14: 17 b1 00         mov.W64 ir11, 1                 ; i = 1
17: 17 9f 7f         mov.W64 ir9, -1                 ; ir9 = -i
20: 12 13 00         jump .Lj
.Li:
23: 38 0a a4 00      addi.w64 ir10, ir10, 4
27: 38 09 9f 7f      addi.w64 ir9, ir9, -1
31: 38 0b b1 00      addi.w64 ir11, ir11, 1          ; i++
35: 50 1b 00         ld.frame ir1, 0                 ; LoadUntyped: n
38: 06 b1 35 00      bcc64.eq ir11, ir1, .Lret       ; i == n
.Lj:
42: 15 da            mov.W64 ir13, ir10              ; ir13 = &v[j-1]
44: 15 c9            mov.W64 ir12, ir9               ; ir12 = j - i, counts up to 0
.Lcmp:
46: 64 2d 24 00      ld.raw.mem.32 ir2, ir13, 4      ; v[j]     (LoadRawMemory, ldk 2 | lo4 4)
50: 64 1d 20 00      ld.raw.mem.32 ir1, ir13, 0      ; v[j-1]
54: b6 80 00         call.c.indirect ir8, 0          ; CallCIndirect [reg 8 | 0] uleb(stackWords); a state point
57: 02 01 03 00      bcc32.lt irz, ir1, .Lswap       ; Bcc32Lt [l=0 r=1]: 0 < result
61: 12 d7 ff         jump .Li
.Lswap:
64: 64 1d 24 00      ld.raw.mem.32 ir1, ir13, 4
68: 64 2d 20 00      ld.raw.mem.32 ir2, ir13, 0
72: 65 2d 24 00      st.raw.mem.32 ir2, ir13, 4
76: 65 1d 20 00      st.raw.mem.32 ir1, ir13, 0
80: 38 0d dc 7f      addi.w64 ir13, ir13, -4         ; the pointer moves, so displacements stay non-negative
84: 38 0c c1 00      addi.w64 ir12, ir12, 1
88: 06 c0 bb ff      bcc64.eq ir12, irz, .Li
92: 12 cf ff         jump .Lcmp
.Lret:
95: 47 11            ret.W64 ir1
```

At run time `call.c.indirect` looks at the value in `ir8` (`13 §4.3`):

* **0** raises `NoneValueException`, which the nearest landing pad (or the entry) reports as a fatal call through a
  null pointer (`08 §5.3`);
* **an address inside a registered trampoline table** (here `cmp_asc`'s trampoline) is an interpreter-to-interpreter
  call: no native frame is created;
* **anything else** is an ordinary native call through the adapter.

All volatile registers are clobbered by the call; `ir8` (`cmp`) and `ir9..ir13` survive because they are callee-saved,
which is why the loop keeps its state there; `n` was spilled to the frame because the loop uses all six. The `!callees` metadata is LTO's devirtualization information; the backend
ignores it.

### 8.3 The same program with `qsort`

```c
#include <stdlib.h>
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
void sort(int *v, size_t n) { qsort(v, n, sizeof *v, cmp); }
```

```
sort:                                 ; IR1 = v, IR2 = n
 0: 17 34 00         mov.W64 ir3, 4                  ; sizeof(int)
 3: 46 d4 b8 82 00   ld.fnptr ir4, @cmp              ; the trampoline of cmp
 8: b7 e4 83 00 00   call.c qsort, 0                 ; qsort is native: resolved by the host resolver
13: 47 11            ret.W64 ir1
```

`qsort` is a libc function, so `call.c` reaches it through the resolver; the comparator it calls back is `cmp`'s
trampoline, a native→CBC call that enters the interpreter (`04 §7.3`, `25-cbc-native-libraries.md`). Nothing is rejected
at compile or link time. The cost of each callback is that of a native-to-interpreter transition; a CBC sort routine
like `isort` above avoids it.

## 9. Variadic calls

```c
#include <stdio.h>
#include <stdarg.h>
void report(int i, double d) { printf("%d %f\n", i, d); }
static int sum(int n, ...) {              /* noinline in the example */
  va_list ap; va_start(ap, n);
  int s = 0;
  while (n--) s += va_arg(ap, int);
  va_end(ap);
  return s;
}
int use(void) { return sum(3, 10, 20, 30); }
```

### 9.1 A native variadic call with a `double` argument

`printf` is native. No IR pass touches the call; it is lowered as an ordinary native call with the host convention
(`ExpandVariadics` ignores declarations and indirect calls, `07 §2.3`):

```
report:                                  ; IR1 = i, FR0 = d
 0: 15 21            mov.W64 ir2, ir1                 ; i → second integer argument
 2: 80 13 00         lea.s ir1, ir3, @image           ; the image base...
 5: 38 01 1d 08      addi.w64 ir1, ir1, 141           ; ...plus the offset of the format string → first argument
 9: b7 e9 83 00 00   call.c printf, 0                 ; d stays in FR0
14: 47 11            ret.W64 ir1
```

The engine's native-call adapter copies `IR1..IR6` to the host argument registers and `FR0..FR7` to `xmm0..xmm7`, sets
`al = 8` for a variadic callee (E7, `13 §4.4`; without it `printf` could skip spilling `xmm0..xmm7`), and calls `printf`.
`printf("%Lf", x)` is rejected at compile time (`09 §2`).

### 9.2 A CBC-defined variadic function

`ExpandVariadics` (CBC `VariadicABIInfo`, `05 §5`, `07 §2.3`) gives `sum` the signature `sum(i32 %n, ptr %varargs)`,
where `%varargs` points to a complete host `va_list` (x86-64 SysV: `{i32 gp_offset, i32 fp_offset, ptr overflow_arg_area,
ptr reg_save_area}`), and the call site builds it. Call site after the pass:

```llvm
define i32 @use() {
  %vararg_buffer = alloca i8, i64 176, align 16                 ; the register save area: 6 × 8 + 8 × 16 bytes
  %va_argument = alloca [1 x { i32, i32, ptr, ptr }], align 8
  store i32 10, ptr %vararg_buffer                              ; the three int arguments at gp slots 0, 8, 16
  ... store i32 20 at +8, store i32 30 at +16 ...                ; (abridged)
  store i32 0,  ptr %va_argument                                ; gp_offset = 0
  ... store i32 48 at +4 (fp_offset), ptr %vararg_buffer + 176 at +8 (overflow area), ptr %vararg_buffer at +16 (reg_save_area) ...
  %call = call i32 @sum(i32 poison, ptr %va_argument)
  ret i32 %call
}
```

```
use:                                       ; header: untypedMemSize = 208 (va_list at frame +8, buffer at +32); 71 bytes
 0: 17 18 00         mov.W64 ir1, 8
 3: 47 a3 20 00 00 00  lea.frame ir3, 32                  ; ir3 = buffer
 9: 36 41 31         or.w64 ir1, ir3, ir1                 ; ir1 = buffer + 8
12: 17 24 01         mov.W64 ir2, 20
15: 65 21 20 00      st.raw.mem.32 ir2, ir1, 0            ; buffer[8] = 20
19: 17 1e 01         mov.W64 ir1, 30
22: 65 13 20 01      st.raw.mem.32 ir1, ir3, 16
26: 17 1a 00         mov.W64 ir1, 10
29: 65 13 20 00      st.raw.mem.32 ir1, ir3, 0
33: 47 a2 08 00 00 00  lea.frame ir2, 8                   ; ir2 = &va_list
39: 65 32 30 01      st.raw.mem.64 ir3, ir2, 16           ; reg_save_area = buffer
43: 38 01 30 0b      addi.w64 ir1, ir3, 176
47: 65 12 38 00      st.raw.mem.64 ir1, ir2, 8            ; overflow_arg_area = buffer + 176
51: 17 10 80 80 80 80 30  mov.W64 ir1, 0x3000000000       ; gp_offset 0 | fp_offset 48 << 32
58: 65 12 30 00      st.raw.mem.64 ir1, ir2, 0
62: 15 10            mov.W64 ir1, 0                       ; n: poison
64: b7 bd 82 00 00   call.c sum, 0                        ; IR1 = n, IR2 = va_list*
69: 47 11            ret.W64 ir1
```

`sum` copies the 24-byte `va_list` into its own frame (the `%ap` alloca; `va_start` is that copy) and then runs clang's
host-ABI `va_arg` code: it reads from `reg_save_area + gp_offset` while `gp_offset < 48` and from the overflow area
afterwards. A `va_list` created this way can be handed to a native `v*printf` unchanged, and `va_copy` is a struct copy.
(`sum` is `noinline` so that LTO does not fold it; otherwise the whole example reduces to `mov ir1, 60`.) Only
**defined** variadic functions are rewritten; a call through a pointer to a variadic function keeps the host convention
(`07 §2.3`).

## 10. C++ exceptions

```cpp
__attribute__((noinline)) int g(int x) { if (x < 0) throw x; return x * 3; }
int h(int x) {
  try { return g(x); }
  catch (int e) { return e; }
}
```

After the LTO pipeline `h` is (landing pad as clang emits it):

```llvm
define i32 @_Z1hi(i32 %x) personality ptr @__gxx_personality_v0 {
entry:
  %call = invoke fastcc i32 @_Z1gi(i32 %x) to label %return unwind label %lpad
lpad:
  %0 = landingpad { ptr, i32 } catch ptr @_ZTIi
  %1 = extractvalue { ptr, i32 } %0, 1
  %2 = tail call i32 @llvm.eh.typeid.for.p0(ptr @_ZTIi)
  %matches = icmp eq i32 %1, %2
  br i1 %matches, label %catch, label %eh.resume
catch:
  %3 = extractvalue { ptr, i32 } %0, 0
  %4 = tail call ptr @__cxa_begin_catch(ptr %3)
  %5 = load i32, ptr %4
  tail call void @__cxa_end_catch()
  br label %return
return:
  %retval.0 = phi i32 [ %5, %catch ], [ %call, %entry ]
  ret i32 %retval.0
eh.resume:
  resume { ptr, i32 } %0
}
```

After `CBCLowerEH` (`08 §5.2`; `-print-after=cbc-lower-eh`):

```llvm
lpad:
  %0 = landingpad { ptr, i32 } catch ptr @_ZTIi                       ; its results are dead now
  %cbc.exn = call ptr @__cbc_eh_landing()                             ; marks the pad entered; aborts on engine-originated exceptions
  %cbc.sel = call i32 @__cbc_eh_select(ptr %cbc.exn, ptr @cbc.lpad.clauses)   ; clause table {count 1, {catch, id 1, @_ZTIi}}
  %matches = icmp eq i32 %cbc.sel, 1                                  ; llvm.eh.typeid.for(@_ZTIi) = 1
  br i1 %matches, label %catch, label %eh.resume
catch:
  %3 = tail call ptr @__cxa_begin_catch(ptr %cbc.exn)
  ...
eh.resume:
  call void @__cbc_eh_resume(ptr %cbc.exn)
  unreachable
```

Machine code of `h` (61 bytes; header: irmask 03 = IR8, IR9) and the exception table:

```
_Z1hi:                                 ; IR1 = x
 0: 80 92 00         lea.s ir9, ir2, @image            ; image base, for the clause table
 3: b7 d8 83 00 00  call.c _Z1gi, 0                    ; region [3, 8): the call; its state point is at 8
 8: 47 11            ret.W64 ir1                       ; IR1 = g(x)
.Lpad:                                 ; region target = 10
10: b7 c9 82 00 00  call.c __cbc_eh_landing, 0
15: 15 81            mov.W64 ir8, ir1                  ; the exception pointer, kept across the next calls
17: 38 02 90 98 07   addi.w64 ir2, ir9, 14720          ; &@cbc.lpad.clauses
22: b7 8a 83 00 00  call.c __cbc_eh_select, 0          ; (exn in IR1, table in IR2) → selector in IR1
27: 17 21 00         mov.W64 ir2, 1
30: 01 12 14 00     bcc32.ne ir1, ir2, .Lresume        ; Bcc32Ne [l=1 r=2] s16 = 20 (end 34 → 54)
34: 15 18            mov.W64 ir1, ir8
36: b7 b3 c1 02 00  call.c __cxa_begin_catch, 0
41: 64 81 20 00     ld.raw.mem.32 ir8, ir1, 0          ; e
45: b7 d3 c3 02 00  call.c __cxa_end_catch, 0
50: 15 18            mov.W64 ir1, ir8
52: 47 11            ret.W64 ir1
.Lresume:
54: 15 18            mov.W64 ir1, ir8
56: b7 9a 83 00 00  call.c __cbc_eh_resume, 0          ; does not return
```

The code block ends with the exception table `exTableBytes = 3: {start 3, end 8, target 10}` (`03 03 08 0a`, `03 §8`).
There is no `catch` instruction: the engine's exception object is not needed, because the clause table and the
runtime hold the C++ state (`08 §5`).

`g` throws with `__cxa_allocate_exception`, a store of the `int`, and `call.c __cxa_throw` with the `_ZTIi` address
(`addi.w64 ir2, ir8, 16160` from the image base in `ir8`) and a null destructor:

```
_Z1gi (excerpt):
23: 17 24 00         mov.W64 ir2, 4                     ; sizeof(int)
26: 15 91            mov.W64 ir9, ir1                   ; x
28: 15 12            mov.W64 ir1, ir2
30: b7 9a c1 02 00  call.c __cxa_allocate_exception, 0
35: 65 91 20 00     st.raw.mem.32 ir9, ir1, 0          ; the thrown object
39: 38 02 80 f2 07  addi.w64 ir2, ir8, 16160           ; &_ZTIi (image + 16160)
44: 15 30            mov.W64 ir3, 0                     ; no destructor
46: b7 af c3 02 00  call.c __cxa_throw, 0              ; → _Unwind_RaiseException → __cbc_raise
```

`__cbc_raise` executes `nullcheck irz`, which makes the engine raise a `NoneValueException`. The engine unwinds `__cbc_raise`,
`_Unwind_RaiseException`, `__cxa_throw` and `g`, finds the region in `h` whose range contains the throwing call, stores
the exception in `IR_ACC` and continues at `.Lpad`. Frames with `usesAlloca = 1` have their shadow cursor restored as
they are popped (`04 §5.4`); `h` has nothing to restore. Runtime: `08 §5.3`.

## 11. The entry method and image initialization

A PIE product has two methods that start the program (`07 §4`, `10 §4`): `__cbc_lib_start` (export 0, run by the wrap's
loader before anything else) and a slim `__cbc_entry` (run by the host `main` through `libcbc-main`). The listings are those
of the program of §4.

```
__cbc_lib_start:                       ; 16 bytes
 0: 47 e1            ld.fcb ir1                         ; RegGroup selector 14 | IR1: probes and initializes the fiber control block
 2: b7 ab 83 00 00  call.c __cbc_check_host, 0          ; host flavour guard (crt)
 7: b7 9a 83 00 00  call.c __cbc_image_init, 0
12: 15 10            mov.W64 ir1, 0
14: 47 11            ret.W64 ir1                         ; (llvm.global_ctors entries would be called before the return)

__cbc_entry:                           ; 22 bytes
 0: b7 b3 82 00 00  call.c __cbc_main, 0
 5: 38 c1 10 02      lsli.w64 ir1, ir1, 32              ; the int status is sign-extended to 64 bits
 9: 38 b8 10 02      asri.w64 ir8, ir1, 32
13: b7 ec 80 00 00  call.c __cbc_exit_handlers, 0       ; __cxa_finalize, fflush(NULL)
18: 15 18            mov.W64 ir1, ir8
20: 47 11            ret.W64 ir1
```

`__cbc_image_init` has one line of IR (`ret i64 0`); the file writer prepends the **image prologue**
(`imagePrologue` in `llvm/lib/Target/CBC/CBCFileWriter.cpp`, `07 §5.1`, `07 §5`). For the image of §4:

```
__cbc_image_init:                      ; header: stackAllocSigsCount 1 (one TUPLE(U64, U64) slot), mayHaveNativeCalls 1; 46 bytes
 0: 49 b5 05 00      initstr t0, @B                     ; InitString uleb(pool offset of the blob) uleb(typed slot 0)
 4: 4e 40 00         ld.stack.rec ir4, t0               ; LoadStackRec: &t0
 7: 64 24 b0 00      ld.raw.mem.64 ir2, ir4, 0          ; the string storage
11: 38 02 20 01      addi.w64 ir2, ir2, 16              ; the blob bytes follow a 16-byte header
15: 80 15 00         lea.s ir1, ir5, @image             ; destination
18: 17 38 09         mov.W64 ir3, 152                   ; |B|
21: b7 00 00         call.c memcpy, 0                   ; unpadded ULEB name offset (0) and stackWords: memcpy is the first pool string
24: 80 16 00         lea.s ir1, ir6, @image             ; ---- the chain of pointer slots (§4)
27: 17 20 00         mov.W64 ir2, 0                     ; offset of the first chained slot (msg)
30: 17 30 00         mov.W64 ir3, 0                     ; tramp, ref, refIdx: no function pointers in the chain
33: 17 40 00         mov.W64 ir4, 0
36: 17 50 00         mov.W64 ir5, 0
39: b7 07 00         call.c __cbc_apply_chain, 0
42: 15 10            mov.W64 ir1, 0                     ; the body of the IR method
44: 47 11            ret.W64 ir1
```

Liveness map of this method (the only one with typed slots): one empty record per call, `{24, 0, 0, 0}` and `{42, 0, 0, 0}`
(`0a 18 00 00 00 00 2a 00 00 00 00` after the code), because the engine scans always-live typed-slot references only for
positions that have a record (`03 §8`). `__cbc_apply_chain` (CBC code of `crt-cbc.c`, `07 §5.1`) walks the chain, which
here consists of the single word `0x12a` of `msg`, and stores `image + 149`. Pointers the chain cannot express (some
function pointers without a wrap, native data addresses) are stored by ordinary code in the IR body; with function pointers
in the chain the prologue passes `ld.fnptr` of `__cbc_lib_start` and of one function as `tramp`/`ref` (`07 §5.1`,
`07 §5.3`). When many pointer stores remain they are split over `__cbc_image_init.N` methods (`03 §8`).

## 12. Open items and potential improvements

Observations from the listings above; none is a correctness problem.

* **Two-address short forms are not emitted.** `add d, d, r` and the like are 3-byte `Binary` instructions (§2, §3);
  the engine has 2-byte `Add64`.. `LSL64` forms for `d == l`. The same holds for the compare-with-immediate branch and the
  narrow immediate forms (`39-cjmp-engine-size.md` §7.8 estimates the gain).
* **Sign-extending `i32` loads cost three instructions** (`ld` + `lsli 32` + `asri 32`, 12 bytes, §3). The load kind
  `s32to64` exists (`02 §3` marks it as supported by the interpreter; not re-verified against the rewriter); one 4-byte
  instruction would save 8 bytes per occurrence.
* **Redundant `mov ir3, 0` in the loop of §3** (the second one, after the guard): the zero is still in the register. A
  small machine peephole or a better placement of the phi copy would remove it (2 bytes).
* **A native comparator callback costs a transition** (§8.3): sort routines compiled into the program avoid it.

## Appendix A — Cutting a method's bytes out of the image

`cbcbytes.py x.tsv x.cbc function...` prints each instruction of a method with its encoded bytes. It finds the code block by
the field layout of `03 §8` (`untypedSlotCount`, two zero counts, the register masks, `maxCalleeStackArgsCount`,
`mayHaveNativeCalls`, `untypedMemSize`, `usesAlloca`, then `codeSize` and `0`), keeps the candidates whose first byte
matches the first instruction of the `.tsv` and whose code ends in a `ret`, and picks among identical twins by their order in
the `.tsv` (methods are written in that order). It is a reading aid for this document, not part of the toolchain; check an
output by decoding it (the block is found by its size, the sum of the `.tsv` sizes).

```python
#!/usr/bin/env python3
import re, sys
tsv, cbc, *want = sys.argv[1:]
data = open(cbc, 'rb').read()
funcs, cur = {}, None
for line in open(tsv):
    p = line.rstrip('\n').split('\t')
    if p[0] == 'F': cur = funcs.setdefault(p[1], [])
    elif p[0] == 'I': cur.append((int(p[1]), p[2:]))
uleb = lambda n: bytes([(n >> s & 0x7f) | (0x80 if n >> s + 7 else 0) for s in range(0, n.bit_length() or 1, 7)])
first = {'CALL': {0xb7}, 'CALL_INDIRECT': {0xb6}, 'LD_FNPTR': {0x46}, 'LEA_IMAGE': {0x80}, 'MOV64rr': {0x15},
         'MOV64ri': {0x15, 0x17}, 'ADD64rr': {0x36}, 'ADD64ri': {0x38}, 'ADD32ri': {0x37}, 'SUB32rr': {0x35},
         'LDRAW32': {0x64}, 'STRAW32': {0x65}, 'STRAW64': {0x65}, 'FBIN64': {0x4d}, 'CVT_IF': {0x39},
         'LEA_FRAME': {0x47}, 'LD_FCB': {0x47}, 'OR64rr': {0x36}, 'STU64': {0x51}}
for f in want:
    ins, size = funcs[f], sum(n for n, _ in funcs[f])
    pat = re.compile(rb'[\x00-\x7f]\x00\x00[\x00-\x3f]..[\x00\x01](?:[\x80-\xff][\x00-\x7f]|[\x00-\x7f])[\x00\x01]'
                     + re.escape(uleb(size) + b'\x00'), re.S)
    ok = lambda m, ret: (data[m.end() + size] == 0 and data[m.end()] in first.get(ins[0][1][0], {data[m.end()]})
                         and (not ret or data[m.end() + size - 2] == 0x47))
    hits = [m.end() for m in pat.finditer(data) if ok(m, True)] or [m.end() for m in pat.finditer(data) if ok(m, False)]
    twins = [g for g in funcs if sum(n for n, _ in funcs[g]) == size and funcs[g][0][1][0] == ins[0][1][0]]
    q, off = hits[min(twins.index(f), len(hits) - 1)], 0
    print(f'{f}: {size} bytes')
    for n, ops in ins:
        print(f'{off:4d}: {data[q+off:q+off+n].hex(" "):<22} {" ".join(ops)}')
        off += n
```
