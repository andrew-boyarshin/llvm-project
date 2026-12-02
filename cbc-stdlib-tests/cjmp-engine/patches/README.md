# Patches to the CJMP-Engine tree (`foundation/`, `build/`) made for the CBC port

Apply in the engine checkout with `git apply <patch>` (base: `main` at 61f4b1389c). Rationale and status of each: `agents/35-cjmp-engine-port.md` §4 (E1–E3).

| Patch | Needed for | Kind |
|---|---|---|
| `0001-dimension-raw-literal-operators.patch` | the CBC port: `long double` literal operators make every initializer that uses `10.0_vp` native code | port-specific, harmless for the native build |
| `0002-optional-get-to-value.patch` | NDK r28 (and the CBC toolchain's libc++): `std::optional::__get()` does not exist | portability fix, upstreamable |
| `0003-aosp-ndk-clang-version.patch` | native build with NDK r28: the clang resource directory was hard-coded to `18` | build fix, upstreamable |
