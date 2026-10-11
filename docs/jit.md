# ARM64 lite translator (M6, extended in M8)

The first JIT tier for ARM64 guests: translate guest regions to x86-64 one
instruction template at a time, with no IR and no register allocation across
instructions. Anything not translated runs in the interpreter, so coverage
can grow instruction by instruction without ever breaking a program.
Semantics come from the Arm ARM; structure follows upstream Berberis's riscv64
lite translator.

## Why, and the target

Baseline ([roadmap.md](roadmap.md#m5-summary-2026-10-09)): the interpreter is
~115× slower than native x86-64 on `tests/bench/cpu_bench.c`. Profile (`perf`,
interpreter, `cpu_bench`): software FP ~30%, decoding ~20% (every execution
decodes again), dispatch ~15% (`HandleInterpret`, `InterpretInsn`, pending
signal checks); executing the semantics is the small part. Exit criterion:
within 4× of native x86-64 on `cpu_bench`, all tests unchanged with the
translator on.

## Pieces (all upstream unless marked "ours")

| Piece | Source |
|---|---|
| x86-64 assembler, `MachineCode`, labels, recovery points | `assembler/`, `MacroAssembler` |
| Region exits: direct dispatch (chaining via the translation cache), indirect dispatch, exit to the runtime, syscalls, pending-signal checks | `code_gen_lib/all_to_x86_64/code_gen_lib.cc` |
| Code pool, `InstallTranslated` | `runtime_primitives/code_pool.cc`, runtime |
| Fault recovery: host fault at a recovery point → recovery code stores the guest PC and leaves generated code | `runtime_primitives/recovery_code.cc` + `HandleHostSignal` |
| Decoder | ours: `Decoder<Listener>` from M2–M4; the translator is a second listener next to `Interpreter` |
| `LiteTranslator` (one method per decoder callback, emitting x86-64) | ours: `src/arm64/lite_translator/` |
| Region driver, translation-mode switch | ours: `src/arm64/lite_translator/lite_translate_region.cc`, `src/arm64/runtime/translator.cc` |

## Conventions in generated code

- `rbp` = `ThreadState*` (upstream convention; `code_gen_lib` relies on it).
- Guest state lives in memory: every instruction loads its operands from
  `ThreadState::cpu` into scratch registers and stores its result back. So
  the state is precise at every instruction boundary, and a fault or exit
  anywhere needs only `insn_addr`. Caching guest registers in host registers
  within a region is a later step (upstream's `register_maintainer`).
- Scratch registers: caller-saved ones (`rax rcx rdx rsi rdi r8–r11`).
- XZR/WZR reads as 0 and writes are dropped; SP (register 31 where the
  encoding means SP) is `cpu.sp`.
- `insn_addr` is written only when leaving generated code (exits, recovery,
  syscalls, helper calls that may look at it).

### NZCV

`CPUState::flags` already uses x86's layout on x86-64 hosts (N = bit 15,
Z = 14, C = 8, V = 0): exactly what `lahf; seto al` produce in `ax`. So
`ADDS`/`ADCS` store flags with two instructions after the x86 add. For
`SUBS`/`CMP`/`SBCS` Arm's C is NOT borrow, the inverse of x86's CF: `cmc`
first. Flag-setting logical ops (`ANDS`/`TST`/`BICS`) clear C and V, as x86's
`and`/`test` do.

To test a condition: `mov ax, [flags]; add al, 0x7f` (sets OF iff V) then
`sahf` (SF, ZF, CF from N, Z, C), then x86 `jcc`/`setcc`. Arm EQ/NE/MI/PL/
VS/VC/GE/LT/GT/LE map to E/NE/S/NS/O/NO/GE/L/G/LE; CS/CC map to B/AE (CF
holds Arm's C, not a borrow). HI (C ∧ ¬Z) and LS (¬C ∨ Z) have no x86
equivalent and take two branches. AL/NV are always true.

### Memory

- Guest addresses are host addresses (shared address space). Top Byte
  Ignore: the effective address has bits 63:56 cleared (EL0, TTBR0 half), as
  the interpreter does (`shl 8; shr 8`). Android 11 tags heap pointers, so
  this is needed on every access through a register that may hold one.
- Each access is a recovery point. A host fault there runs recovery code
  that writes the instruction's PC to `insn_addr` and leaves generated code;
  the guest signal is then delivered with the state of that instruction.
  Known difference from the interpreter: `si_addr`/`si_code` come from the
  host fault (identical for ordinary unmapped/protected canonical addresses;
  a non-canonical address gives the host's `SI_KERNEL`, the interpreter's
  `SEGV_MAPERR`).
- Alignment-checked accesses (exclusives, atomics, LSE) stay in the
  interpreter at first.

### Regions

- A region starts at the requested PC and extends over straight-line code
  until a branch (translated, then the region ends), an untranslatable
  instruction (the region ends before it), the end of the executable range
  or page, or a length cap.
- Untranslatable first instruction: the PC stays `kEntryInterpret`, and the
  interpreter runs it (and following interpret-only instructions) as today.
- Exits: direct branches use `EmitDirectDispatch` (pending-signal check
  included), so translated regions chain through the translation cache;
  register branches (`BR`, `BLR`, `RET`) use `EmitIndirectDispatch`; `SVC`
  uses `EmitSyscall`.
- Self-modifying code: guest code is invalidated in the translation cache on
  `munmap`/`mprotect` (upstream does this for every guest) and on `IC IVAU`
  (ours; JITs such as Mono and LuaJIT run it after writing code).

### Translation mode

`BERBERIS_TRANSLATION_MODE` (host) or the property
`debug.berberis.translation_mode` (device): `lite` (the default since
2026-10-09: lite translator, interpreter fallback) or `interpret-only`.

## Order of work

1. Skeleton: region driver, mode switch, exits; integer data processing
   (add/sub/logical/move-wide/bitfield/extract/conditional select and
   compare/PC-relative), all branches, integer loads/stores (immediate,
   register offset, pair, literal). Validation: every host test, the M3
   suite, `insn_selftest` and the M4 fuzzer's integer classes with
   `BERBERIS_TRANSLATION_MODE=lite`, identical to the interpreter.
2. Helper calls instead of region ends for instructions without a template
   (pre-decoded arguments baked into the region, the interpreter's semantic
   function called directly): removes decode and dispatch cost everywhere.
3. FP/SIMD templates with a host-FP fast path (default FPCR, no NaN
   operands), falling back to `fp_arm64` otherwise; `fp_selftest` and the
   fuzzer's FP classes must stay identical to qemu.
4. Guest register caching within a region; profiling counters for the later
   optimizing tier (M8).

## Status

**Step 1 done (2026-10-09)** behind `BERBERIS_TRANSLATION_MODE=lite`
(`src/arm64/lite_translator/`): templates for integer data processing
(add/sub all forms incl. carry, logical, move-wide, bitfield, extract,
conditional select/compare, multiply incl. long/high, divide, variable
shifts, CLZ, REV), all branches, integer and SIMD&FP register loads/stores
(immediate, register offset, literal, pairs), `TPIDR_EL0`, DMB/DSB/ISB.
Still interpreted (the region ends before them): SIMD&FP data processing,
exclusives/atomics/acquire-release, SVC/BRK, cache maintenance (`IC IVAU`
now invalidates translations), other system registers, RBIT/REV16/REV32/CLS,
CRC32.

- Validation with the translator on: all 27 host tests (M3 suite with
  faults and signals, `insn_selftest`, `fp_selftest`, the RWX
  self-modifying-code case in `tests/m3/mmap.c`), and every fuzzer class
  (3×10⁵ iterations each) identical to qemu except one `ldst_atomic` fault
  inside the runtime's code pool (the known shared-address-space case,
  [arm64-port.md](arm64-port.md#differential-fuzzing-m4)).
- Fault address details: a Q-register STP is one 32-byte AVX store (nothing
  written on a fault, fault address = first faulting byte); addresses at or
  above 2^47 take a slow path that runs the instruction in the interpreter,
  which raises `SEGV_MAPERR` as Linux does.
- `cpu_bench`: lz+crc 0.83 → 0.040 s, sort 1.14 → 0.061 s (~20×); fp 2.66 →
  3.0 s (still interpreted, and each FP instruction now ends a region).

**Host-FP fast path (2026-10-09)**, in the FP core (`fp_arm64.cc`), so the
interpreter and later translator helpers both use it: binary32/binary64
Add/Sub/Mul/Div/Sqrt/MulAdd run on SSE/FMA3 with a clean MXCSR when FPCR has
its defaults (round to nearest, FZ = 0) and the thread's MXCSR is the
default; x86's inexact flag becomes FPSR.IXC. NaN operands, infinite/NaN
results and results in the lowest normal binade or below (other than exact
zeros) go to the software path, which covers Arm's default NaN, tininess
and DN/FZ/AHP rules. `fp_selftest` (6 FPCR settings) and every FP/SIMD
fuzzer class (5×10⁵ iterations) stay identical to qemu. `cpu_bench` fp:
2.6 → 1.3 s.

**Step 2 done (2026-10-09): interpreter calls instead of region ends.**
Instructions without a template (SIMD&FP data processing, SIMD structure
loads/stores, exclusives, LSE atomics, acquire/release, CRC32, RBIT/REV16/
REV32/CLS, CLREX, system registers other than TPIDR_EL0) no longer end the
region: the region calls `ExecuteDecoded(state, args)` (interpreter
library) with the decoded arguments baked in, so there is no decode or
dispatch per instruction. `insn_addr` is stored first and residence is
"outside generated code" during the call, as for syscalls. If the call
raised an exception, the region exits with `insn_addr` as it is then:
`RaiseSynchronousGuestSignal` runs the guest handler at once, and the
handler may have moved the PC (exiting with the instruction's own PC made a
SIGBUS handler loop forever). Still ending regions: SVC, BRK, cache
maintenance, undefined encodings.

- Translation must fit in a 16 KiB host stack
  (`GetStackSizeForTranslation`): a vfork child translates on its
  GuestThread's stack. The translator's per-region lists are on the heap; a
  stack overflow there killed the child mid-translation and left the
  region "being translated" forever (the parent then spun in the
  dispatcher).
- Decoded arguments are heap copies that live as long as the process
  (a few bytes per translated instruction; not freed on invalidation yet).
- Validation as for step 1: 27/27 host tests in both modes, fuzzer classes
  identical to qemu except the known code-pool case, JNI test APK 7/7 on
  the AVD in lite mode.
- `cpu_bench` (lite): lz+crc 0.03 s, sort 0.05 s, fp 0.95 s, total 1.03 s
  (interpreter: 4.6 s; native x86-64: 0.040 s).
- FGO (data already downloaded) reaches its title screen in ~9 min with
  step 1 (translator + interpreted FP).

**FGO with step 2: title screen 83 s after launch** (data already
downloaded; step 1: ~9 min; interpreter: tens of minutes). Lite translation
is now the default; `interpret-only` stays available for comparison and
debugging.

**Step 3 (first part) done (2026-10-09): SIMD&FP templates**
(`lite_translator_simd.cc`).
- Bit-exact, unguarded: vector AND/ORR/EOR/BIC, integer ADD/SUB (all
  sizes; scalar D), MOVI (vector), FMOV (register, immediate, to/from
  general), FABS/FNEG, UMOV, INS (general, element), DUP (general S/D,
  element), LD1/ST1 (multiple, one register per element; stores only when
  one host store covers them: 8/16 bytes, or two Q registers with AVX).
- FP arithmetic on SSE/FMA3: FADD/FSUB/FMUL/FDIV (scalar, vector), FMLA/FMLS
  (vector, by element) and FMUL by element, FMADD/FMSUB/FNMADD/FNMSUB.
  Guards at run time: FPCR == 0, FPSR.IXC already set, host MXCSR default;
  after computing, any lane infinite/NaN/tiny/zero sends the instruction to
  an out-of-line interpreter call from the unmodified registers. So the
  first inexact operation of a program, special values and non-default
  FPCR all take the exact path; ordinary arithmetic stays in SSE.
- FP core fast path (interpreter calls): also skips its MXCSR round trip
  once IXC is set (`fp::Env::ixc_set`).
- Tests: `fp_selftest` now runs every case twice, FPSR clear and IXC
  preset (golden output regenerated with qemu; identical in both modes),
  and the fuzzer starts half its blocks with IXC set. All FP/SIMD classes
  identical to qemu; `ldst_simd` differs only for an address inside the
  runtime's code pool (the known shared-address-space case).
- `cpu_bench`: fp 0.95 → 0.20 s, total 0.28 s (7× native; interpreter
  4.6 s).

**SIMD structure loads/stores (2026-10-09):** LD2/LD3/LD4 and ST2/ST3/ST4
(one register group) via pshufb with masks built at translation time
(loads: all chunks first, then de-interleave; stores: interleave, then one
host store of at most 16 bytes, or 32 with AVX), single-lane LD1-LD4 (all
elements into GPRs before any lane is written) and ST1, and LD1R. Larger
stores (and LDnR with n > 1) stay in the interpreter. `ldst_simd` fuzzing:
seeds 1-5 (1.25×10⁶ iterations) identical to qemu apart from the known
code-pool address case.

**M6 exit criterion (speed) met:** `cpu_bench` 0.138 s vs native x86-64
0.040 s (3.5×; lz+crc 0.028, sort 0.044, fp 0.065). Interpreter: 4.6 s.

**M6 done (2026-10-09).** Device re-check with all templates (translator on
by default): JNI test APK 7/7; FGO title screen ~64 s after launch (83 s
before the SIMD&FP templates). Left for M8 (optimizer): guest registers in
host registers across instructions, region-level FP guards instead of
per-instruction ones, templates for the remaining FP/SIMD forms (FCVT*,
SCVTF, FCMP, permutes, widening/narrowing), SVC/cache maintenance inside
regions.

## M8: making translated code faster

Plan and baseline profile: [roadmap.md](roadmap.md#m8-plan-started-2026-10-09).

### Profiling

- **Where time goes:** `simpleperf record -p <pid> -f 2000 --duration 40 -o
  /data/local/tmp/x.data` on the AVD, then `simpleperf report --sort dso`
  (translated code shows as `unknown`, the runtime as
  `libndk_translation.so`) and `--dsos <lib> --sort symbol`.
- **Which guest instructions leave translated code**
  (`runtime_primitives/profile.cc`): with `debug.berberis.profile=<s>`
  (device) or `BERBERIS_PROFILE=<s>` (host), translated code counts every
  interpreter call (`call`) and template slow path (`slow`), and the
  interpret entry counts every instruction it runs (`interp`). Every `<s>`
  seconds, and at guest `exit_group`, the 25 busiest sites since the last
  report go to the log with PC and encoding.
  `tools/profile/decode_profile.py <log> [--by-mnemonic]` sums the reports
  and disassembles them. Off by default (no code is emitted for it).

**FGO start-up, first profile (2026-10-09):** 2–7 M interpreter calls/s,
0.3–2.4 M slow paths/s, 0.1–1.3 M interpreted instructions/s. Busiest:
`ldar` (66 M in 90 s), `dc zva` (33 M, interpreted: memset), LSE atomics
(`ldset` 28 M, `swpab` 9 M, `ldaddal` 8 M, `ldadd` 4 M), `stlr` 7 M,
halfword exclusives (~18 M), then SIMD forms (`dup`, `rbit`, `ext`, `xtn`,
`uxtl`, `fmax`/`fmin`, `fcvtzs`, `smin`/`smax`, `tbl`) and FP slow paths.

### Interpret entry

`berberis_HandleInterpret` used to keep interpreting until a branch led to
translatable code. After an interpret-only instruction it therefore ran the
straight-line code behind it too: the memset loop after `DC ZVA` never went
back to translated code. It now returns to the dispatcher whenever the next
instruction's entry is not "interpret", so that code gets translated.

### Atomics, acquire/release, DC ZVA (`lite_translator_atomic.cc`)

Same semantics as the interpreter (sequentially consistent host atomics),
inline:

- `LDAR`/`LDAPR`: a plain load (x86 loads are acquire loads). `STLR`:
  `XCHG`, a sequentially consistent store, so a later `LDAR` can't pass it.
- `CAS` (not `CASP`): `LOCK CMPXCHG`, which writes even when the
  comparison fails, so it faults as `CAS` does.
- LSE: `SWP` = `XCHG`, `LDADD` = `LOCK XADD`, `LDCLR`/`LDEOR`/`LDSET` and
  the min/max forms = a load and a `LOCK CMPXCHG` loop.
- `DC ZVA`: four 16-byte zero stores of the 64-byte block (one page, so
  the first store faults or none does). `DC CVAU`/`CIVAC`/... emit nothing.
  `IC IVAU` still ends the region (it can invalidate the region itself).
- Misaligned addresses (and addresses ≥ 2^47) run the instruction in the
  interpreter, which raises the alignment `SIGBUS` (or `SIGSEGV`).
- Still interpreter calls: exclusives (`LDXR`/`STXR` families, which use
  upstream's reservation), pairs (`CASP`, `LDXP`/`STXP`).
- Validation: 27/27 host tests; fuzzer classes `ldst_atomic`, `ldst_excl`,
  `memory` (seeds 1–3, 2×10⁵ iterations) identical to qemu apart from the
  known code-pool case.

### FP result check (2026-10-09)

The FP templates' slow path also caught tiny and zero results, which games
produce all the time (`0 * x`, `x - x`): 1–4.6 M slow paths/s in FGO. By
Arm's rules (FPSR.UFC only for a tiny *and inexact* result):
- FADD/FSUB: tiny and zero sums are exact, so only infinite/NaN results
  take the slow path.
- FMUL: a tiny or zero product is exact when an operand lane is zero (then
  it's ±0 with the XOR of the signs on both architectures); otherwise it
  may have underflowed and takes the slow path.
- FDIV and fused forms: unchanged.
FGO slow paths fell ~15× (to 0.02–0.26 M/s). `fp_selftest` (zeros,
denormals and tiny operands, IXC clear and preset) and the FP fuzzer
classes stay identical to qemu.

**FMA on the AVD:** the emulator's default virtual CPU hides FMA (and AVX2,
BMI), so `FMLA`/`FMADD` were interpreter calls there (11.7 M in 90 s of
FGO). Start the emulator with `-qemu -cpu android64,+fma,+avx2,+bmi1,+bmi2`
([dev-environment.md](dev-environment.md)).

### Integer templates (2026-10-09)

- GPR `RBIT` (swap bits, pairs, nibbles, then BSWAP), `REV16`, `REV32`,
  `CLS` (`CLZ((x ^ (x << 1)) | 1)`).
- Byte permutations (`lite_translator_simd_int.cc`): `ZIP1/2`, `UZP1/2`,
  `TRN1/2`, `EXT`, `REV16/32/64`, `XTN/XTN2`, `DUP` (element, all sizes).
  At translation time a byte map says which byte of Vn, Vm or Vd feeds each
  result byte; the template is one `PSHUFB` per source and `POR`.
- Lane ops: `SMAX/SMIN/UMAX/UMIN`, `CMEQ/CMGT/CMGE/CMHI/CMHS/CMTST` and the
  compares with zero (unsigned via flipped sign bits), `USHR/SSHR/SHL`
  (not bytes, not 64-bit `SSHR`), `MUL` (H, S), `NOT`, `ORN`,
  `BSL/BIT/BIF`, `ABS` (`max(x, -x)`), `NEG`, `ADDP` (H, S, D).
- Widening: `USHLL/SSHLL` (`UXTL/SXTL`), `U/SMULL`, `U/SMLAL`, `U/SMLSL`
  (not signed S→D, which needs `PMULDQ`), `U/SADDL`, `U/SSUBL`, `U/SADDW`,
  `U/SSUBW`; not by element.
- Validation: 27/27 host tests; fuzzer classes `simd_permute`, `simd_misc`,
  `simd_shift`, `simd_diff`, `simd_same`, `simd_vec`, `simd_scalar`,
  `dp_reg` (seeds 1–2, 1.5×10⁵ iterations each) identical to qemu.

### Exclusives, SVC, FP compare/select/convert (2026-10-09)

- **Exclusive monitor** (single registers): the load records its address
  and the value seen in `CPUState::reservation_address/value`; the store
  succeeds iff the address matches and memory still holds that value (one
  `LOCK CMPXCHG`), and clears the reservation either way. Interpreter and
  templates use the same protocol; a failing store still faults on an
  unwritable address (the template does a `LOCK XADD` of 0 there, as the
  interpreter probes). Like qemu's, it can't see an A→B→A change between
  the two (Arm would fail the store; real code tolerates both). Pairs
  (`LDXP`/`STXP`, `CASP`) keep upstream's `MemoryRegionReservation`.
  `CLREX` clears the reservation inline. New test `tests/m3/atomics.c`
  (8 threads: exclusives of every size, CAS, LSE, an `LDAXR`/`STLR`
  spinlock; exact totals, identical to qemu, also interpret-only).
- **SVC** in translated code: calls `RunGuestSyscall` with `insn_addr` on
  the svc (as the interpreter does), then chains to the next instruction,
  or dispatches to wherever the syscall moved the PC (`rt_sigreturn`, a
  handler's ucontext).
- **FP** (`lite_translator_fp.cc`): `FMAX/FMIN/FMAXNM/FMINNM` (fast when no
  NaN and both operand orders give the same bits, which excludes ±0 ties),
  `FCMP/FCMPE` (`UCOMIS`, NZCV from CF/ZF; unordered → slow path), `FCSEL`
  (`CMOV` on the bits), `FCVT{Z,N,M,P}S` to W/X (`ROUNDS` + `CVT`; x86's
  integer-indefinite result → slow path), vector `FCVTZS` on singles.
  Fused multiply-adds keep the fast path when a multiplicand is zero (the
  result is exactly the addend). `DUP` from a W register for bytes and
  halfwords.
- Validation: 29/29 host tests; fuzzer FP classes (`fp_scalar`, `fp_conv`,
  `fp_fixed`, `fp_3src`, `fp_dp`, `simd_same`, `simd_misc`,
  `simd_indexed`) and `ldst_excl`/`ldst_atomic` identical to qemu.

### Code quality: register cache, superblocks, host flags, FP guards (2026-10-09)

Found with `BERBERIS_PERF_MAP=<dir>` (host): it names each region in
`/tmp/perf-<pid>.map` and writes its code to `<dir>/<guest pc>.bin`. The
code pool is a memfd, so `perf report` shows offsets in `memfd:exec`;
resolve `perf script -F ip` against the map instead. The hot loops showed
4-instruction regions (one per branch), NZCV stored and reloaded through
memory for every compare-and-branch, and full FP guards (including an
`STMXCSR`) on every FP instruction.

- **Register cache.** Up to five guest X registers (or SP) live in
  callee-saved host registers (rbx, r12–r15; saved by
  `berberis_RunGeneratedCode`, preserved by helper calls) within a region,
  first come first served. `LoadReg` loads a register into its slot once,
  `StoreReg` writes the slot and marks it dirty. Dirty slots are written
  back at every region exit and before every helper call (which also
  empties the cache). Out-of-line paths record the cache at their branch
  point: recovery points and interpret paths write that snapshot back
  before leaving; template slow paths write it back, call the interpreter,
  then reload the cache as it is at their resume point. Templates load
  their operands before any internal branch so every path maps the same
  registers.
- **Superblocks.** Conditional branches (`B.cond`, `CBZ/CBNZ`, `TBZ/TBNZ`)
  no longer end a region: the taken path is an out-of-line exit (with the
  cache written back as it was at the branch), and translation continues
  on the fall-through path. A branch back to the region's first
  instruction (conditional or not) jumps there directly after a
  pending-signal check, so simple loops stay in one region.
- **Flags in host EFLAGS.** `StoreFlags` no longer masks the `LAHF`/`SETO`
  word (masking with `AND` clobbered EFLAGS; every reader tests single
  bits), so after a flag-setting instruction the host flags still hold
  NZCV. The next instruction's `LoadFlagsForCond` then uses them directly
  instead of reloading the word and rebuilding the flags with `SAHF`.
  Consumers keep EFLAGS intact until they use them (`MOV 0` for XZR,
  `LEA` for CSINC, `SETcc` before CSNEG's `NEG`).
- **FP guards once per region.** The FPCR/FPSR.IXC/MXCSR check runs at the
  first FP instruction of a region and again after any interpreter call
  (which may write FPCR or FPSR). If it fails, that instruction runs in the
  interpreter and execution leaves the region after it (the next region
  checks again), so no later instruction runs unchecked. Result-check slow
  paths (inf/NaN/tiny) still resume in the region.

- **SP-based accesses skip TBI** (immediate and pair forms): the stack
  pointer is never tagged. A non-canonical SP would still fault, with the
  host's `SI_KERNEL` instead of `SEGV_MAPERR`.

`cpu_bench`: 0.138 → 0.108 s (lz+crc 0.027, sort 0.035, fp 0.046), 2.7×
native x86-64. Validation: 29/29 host tests; every fuzzer class (seeds 1–2,
10⁵ iterations) identical to qemu.

### V registers in XMM registers (2026-10-09)

The register cache also holds up to seven guest V registers in xmm9–xmm15
(xmm8 stays a scratch register for the structure loads/stores). XMM
registers are caller-saved, but the cache is already written back and
emptied before every helper call. Templates reach a V register's memory
only through `VMem`, which first writes back and forgets any cached copy,
so partial-lane and memory-operand accesses stay correct without
special-casing. The whole-register paths go through the cache: `LoadV` and
`StoreV`, used by the FP arithmetic, integer SIMD, permute, compare and
convert templates and by the FP/SIMD register loads and stores (scalar
`LDR`/`STR`, pairs, `LDR`/`STR q`). `cpu_bench` fp 0.046 → 0.033 s, total
0.095 s (2.4× native x86-64).

### Direct use of cached registers, more slots, register-only V moves (2026-10-09)

- **Templates use cached registers in place.** `GetRegForRead` returns a
  guest register's cache slot (or a scratch register loaded with it),
  `GetRegForWrite` the slot to compute a result in, `FinishWrite` completes
  the write (zero-extending 32-bit results, marking the slot dirty). ADR/ADRP,
  ADD/SUB (immediate, shifted, extended), the logical operations (with MOV
  aliases special-cased), MOVZ/MOVN/MOVK, UBFM/SBFM and loads/stores no
  longer copy operands through scratch registers. Addresses are formed with
  `LEA` (scaled index for `[Xn, Xm, LSL #s]`), and loads go straight into the
  destination's slot (a faulting load writes nothing). A load into its own
  base register with writeback takes the writeback from a copy of the old
  base, as the interpreter and qemu do (found by the `ldst_gp` fuzzer).
- **Seven GPR slots**: rbx, r12–r15 and the caller-saved rsi, rdi (every
  helper call writes the cache back first and reloads or forgets it after).
- **Bitfield aliases** (LSL/LSR/ASR, UBFX/SBFX, UBFIZ/SBFIZ, UXT*/SXT*) are a
  left shift and a right shift on the register width (`a = ds-1-imms`;
  `b = a + immr` for extracts, `immr-1-imms` for inserts), instead of the
  generic rotate-and-mask sequence.
- **V moves without memory**: scalar `DUP` (lane to scalar), `UMOV`, `FMOV`
  (register, immediate, to/from general registers) and the structure
  loads/stores use `LoadV`/`StoreV`, so they no longer evict cached V
  registers to ThreadState.

`cpu_bench`: 0.094 → 0.080 s (lz+crc 0.024, sort 0.031, fp 0.024): **2.0×
native x86-64**, the M8 exit target for `cpu_bench`.

### Loops that keep their registers (2026-10-10)

A loop whose body is one region used to leave through the dispatcher every
iteration: dirty cached registers were written back and every register was
reloaded at the next entry (about 11 memory operations per iteration in the
`cpu_bench` sort loop). Now regions that branch back to their own start are
translated twice:

1. The first translation records the register cache (mapping and dirty
   slots, GPRs and V registers) at each such back-edge (`LoopPlan`).
2. The second translation starts by loading exactly those registers into
   those slots, binds a loop head after the loads, and treats the slots as
   dirty from the start. A back-edge whose cache has the same mapping (and
   no dirty slot the plan lacks; checked at translation time, otherwise it
   is an ordinary exit) jumps to the loop head with every register in
   place, unless a signal is pending, in which case it writes the cache
   back and leaves to the dispatcher.

Only regions with a back-edge pay for the second translation. Because the
loop no longer goes through the translation cache, a thread looping in a
region keeps running that translation until it leaves the loop or a signal
arrives, even if the region was invalidated meanwhile (code rewritten while
another thread loops in it; no app seen doing this). `noloop` in
`debug.berberis.lite_opts` turns loops off.

(An earlier version of in-region loops, which reloaded the cache at every
iteration, gained nothing and was removed while chasing the FGO crash it
turned out not to cause; see device.md.)

New test `tests/m3/loops.c`: loops with more live values than slots,
`B.cond`/`CBZ`/`TBZ` back-edges, SIMD accumulators, and a loop that only ends
when a timer signal handler sets a flag; identical to qemu.

`cpu_bench` 0.074–0.079 s against native x86-64's 0.038 s on the same host
(sort 0.034 → 0.027 s): **~2.0× native**.

### Remaining fallbacks from FGO (2026-10-10)

From a fresh FGO profile (~0.4 M interpreter calls/s left): new templates
for
- `MRS` of the constant registers (DCZID_EL0, which bionic's memset reads on
  every call, CTR_EL0, MIDR_EL1) and FPCR/FPSR reads (shared constants now in
  `hwcap.h`);
- `FRECPS` (`2 - a*b` fused, from a constant 2.0; Arm's `0 * inf = 2` case is
  a NaN on x86 and takes the slow path);
- `FRECPE` (single precision, vector and scalar): Arm's integer estimate
  vectorised (`b = floor(2^19 / (2a + 1))` with `DIVPS` + truncation, which
  is exact since the quotient is never within an ulp of an integer); zero,
  denormal, infinite, NaN inputs and denormal results take the slow path.
  Checked against qemu over every mantissa at eleven exponents (92 M
  estimates, translated and interpreted);
- `FCMEQ/FCMGE/FCMGT`, the compare-with-zero forms and `FACGE/FACGT`
  (`CMPPS`/`CMPPD`; NaN operands take the slow path, Arm's IOC rules
  differ by compare);
- `FADDP` (`HADDPS/HADDPD`), scalar `FCVT` S↔D, vector `SCVTF` on 32-bit
  lanes and `SCVTF`/`UCVTF` from W/X (not unsigned 64-bit);
- `TBL/TBX` with 1–4 table registers: per table, `index - 16k` saturating-
  added to 0x70 gives `PSHUFB` an in-range index or bit 7 (zero); `TBX` keeps
  Vd's bytes where the index is out of range;
- `FDIV`: a zero dividend makes a zero or tiny quotient exact, so only other
  tiny results take the slow path.

All fuzzer classes identical to qemu; 31/31 host tests.

Second pass on the same profile:
- `FMAX/FMIN/FMAXNM/FMINNM` no longer leave on signed zeros (equal lanes take
  `a & b` for max, `a | b` for min) or on quiet NaNs in single precision
  (Arm's propagation as a select: FMAX/FMIN return the first NaN operand,
  the NM forms the number). Signalling NaNs (IOC) and double NaNs stay slow.
  FGO's clamps hit this ~0.26 M times/s.
- Scalar and vector `FRINTN/P/M/Z/I` (`ROUNDPS/SS` with the precision
  exception suppressed; FRINTX and FRINTA stay calls), scalar `FSQRT` (the
  assembler has no packed SQRT), scalar `SCVTF Sd/Dd`.
- Special-value tests against qemu, now host tests `arm64_m3_fp_minmax`,
  `fp_recip` (every FRECPE mantissa step at eleven exponents) and `fp_round`
  (hashes of results and FPSR), agree, translated and interpreted.

### Top Byte Ignore without a range check (2026-10-10)

Every guest data address goes through `ApplyTbi`: clear bits 63:56
(`shl 8; shr 8`). It used to also check for addresses at or above 2^47
(`mov; shr 47; jne` to an interpreter call), since those are non-canonical
on an x86-64 host and the access raises a #GP, which Linux reports as
SIGSEGV with `SI_KERNEL` and no address, where Linux on Arm reports
`SEGV_MAPERR` with the address.

Now the access just happens, and the #GP is handled after the fact:
- `src/arm64/guest_os_primitives/guest_signal_handling.cc` (a copy of the
  upstream file, with this one change): a SIGSEGV with `SI_KERNEL` in
  generated code at one of its recovery points doesn't become a guest signal.
  The handler sends execution to the recovery code with a request to
  interpret the instruction.
- The recovery stubs now share a tail calling `LeaveAtRecovery`. On request,
  it interprets the instruction, and the interpreter raises the fault Linux
  on Arm would (`PrepareDataAccess`). Otherwise it leaves with the guest
  signal pending as before.
- The request is the sentinel `~0` in `cpu.insn_addr`
  (`interpret_at_recovery.h`). `ThreadState::instrument_data` looked free but
  isn't: generated code (ours and upstream's `code_gen_lib`) stores 8 bytes
  to the 1-byte `residence` field, which clobbers it. `thread_local` isn't
  signal-safe in a dlopen()ed library.

This saves three instructions per memory access and no longer clobbers host
flags on the address path. `cpu_bench` 0.071 → 0.068–0.070 s; sort 0.025 →
0.023 s. Test: `faults` section `noncanonical` (load, store, SIMD load at
2^50, a 0xb4-tagged address and 2^55+8; not in the qemu oracle list).

Then the strip itself became one instruction: `BZHI dst, src, r10`, with
r10 pinned to 56 (set at region entry and after every helper call that
returns into region code). That replaces `mov; shl 8; shr 8`, or `shl; shr`
after a `LEA`. Without BMI2 the shifts remain. The LD4 single-structure
template used r10 as its fourth scratch and now uses r11. `cpu_bench`
0.065–0.067 s (native 0.038–0.040 s, about 1.7x); sort 0.021 s.

### Lazy flags (2026-10-10)

A flag-setting instruction stored NZCV (`cmc; lahf; seto; mov`) even when
the next instruction read it straight from the host flags and nothing
read it afterwards: about a quarter of the sort loop's time.

`StoreFlags` now skips the store (keeping only the `cmc` that the host-flag
reader needs) when:
- the next instruction is translated in the same region and reads the host
  flags (`B.cond`, the `CSEL` family, `CCMP`/`CCMN`; never with AL/NV); and
- NZCV is dead after it, on every path: for `B.cond` both the fall-through
  and the target (`CCMP` writes all four flags itself).

`FlagsDeadAt` (`flags_liveness.cc`) scans guest code with a small decoder
consumer, within a budget of 32 instructions over all paths:
- a full write (`ADDS`/`SUBS`/`ANDS`/`BICS`, `FCMP`, `MSR NZCV`) ends a path
  as dead;
- `BL`, `BLR`, `RET` end it as dead too: AAPCS64 neither passes nor
  preserves NZCV across calls;
- `B` is followed, and `CBZ`/`TBZ` scan both successors;
- any reader, `BR`, `SVC`/`BRK`, undefined or unmapped code, or an exhausted
  budget counts as live.

`CCMP` with a real condition keeps storing (`keep_flags_stored_`): it has a
path that stores a constant, so its reader takes NZCV from memory.

Semantics: NZCV in ThreadState may be stale where it's dead. A signal
delivered in between sees that stale value in the ucontext, but the
interrupted code writes NZCV before reading it, so only a handler that
inspects `pstate` itself could notice. Code jumped to with live flags
against AAPCS (a callee reading NZCV on entry) would also see stale flags.
The scan reads guest code outside the translated region, and changes to that
code don't invalidate the translation (as with in-region loops).
`debug.berberis.lite_opts=nolf` turns this off.

`cpu_bench` 0.065 → 0.059 s (native 0.038–0.040 s, about 1.5x); sort 0.021
→ 0.016 s. Test `arm64_m3_flags` (flags live on one path or another, across
a faulting load, dead at a call) agrees with qemu with and without `nolf`.

Two follow-ups:
- `CMP` (`SUBS` into XZR, all three forms) is a host `CMP`, with no copy
  into a scratch register.
- When the store is skipped after a subtraction, the `CMC` is skipped as
  well: the reader's conditions are mapped for CF = borrow
  (`host_carry_is_borrow_`). Arm HS/LO/HI/LS become x86 AE/B/A/BE, so HI/LS
  need no `CMC` either.

Small on `cpu_bench` (0.058–0.059 s), but two instructions fewer per
compare.

