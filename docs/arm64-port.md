# ARM64 guest port: interface and conventions

How a guest architecture plugs into Berberis, learned from the riscv64 guest
(upstream `a88c2a7a`), and the conventions our ARM64 guest follows. Read this
before touching `src/arm64/`.

## 1. What already exists upstream for ARM64

| Piece | Location | Status |
|---|---|---|
| `CPUState` | `third_party/native_bridge_support/guest_state/include/native_bridge_support/arm64/guest_state/guest_state_cpu_state.h` | complete |
| `ThreadState`, register accessors | `third_party/berberis/guest_state/arm64/` | complete, tests pass |
| Calling convention / guest ABI (host↔guest argument marshalling) | `third_party/berberis/guest_abi/arm64/` | used by signal delivery and thread start; upstream unit tests pass on our runtime (`arm64_guest_abi`) |
| Code-gen helpers for wrappers | `third_party/berberis/code_gen_lib/arm64_to_x86_64/` | built into `bb_code_gen_lib_arm64` |
| Proxy libraries + trampolines | `third_party/native_bridge_support/android_api/*` | sources present |
| Instruction test corpus | `third_party/berberis/tests/inline_asm_tests/main_arm64.cc` | for M4 differential testing |

## 2. What a guest must provide (riscv64 file → ARM64 equivalent)

| Interface | riscv64 implementation | Notes for ARM64 |
|---|---|---|
| `InitInterpreter()`, `InterpretInsn(ThreadState*)` | `interpreter/riscv64/interpreter-main.cc` | Decode one insn at `cpu.insn_addr`, execute, advance or branch. |
| Decoder | `decoder/include/berberis/decoder/riscv64/decoder.h` (template on a consumer) | Ours: `src/arm64/decoder/`, fixed 32-bit insns. |
| `UndefinedInsn(GuestAddr)` | `runtime_primitives/interpret_helpers_riscv64.cc` | Log the encoding, raise `SIGILL`. |
| `IsProgramCounterProperlyAlignedForArch` | `runtime_primitives/checks_riscv64.cc` | `(pc & 3) == 0`. Ours: `runtime_primitives/checks_arm64.cc`. |
| `ScopedVirtualGuestCallFrame` | `runtime_primitives/virtual_guest_call_frame_riscv64.cc` | AAPCS64 frame (`stp x29, x30`). Ours: `runtime_primitives/virtual_guest_call_frame_arm64.cc`. |
| `RunGuestCall`, `InitGuestArch` | `runtime/riscv64/run_guest_call.cc`, `init_guest_arch.cc` | X0-X7/V0-V7 + stack. Ours: `runtime/`. |
| Kernel args (argc/argv/envp/auxv) | `guest_loader/riscv64/guest_loader_arch.cc` `InitKernelArgs` | Same layout on ARM64 (16-byte aligned SP). Add `AT_HWCAP`/`AT_HWCAP2`. |
| Guest paths | `kAppProcessPath`, `kPtInterpPath`, `kVdsoPath` | `/system/bin/arm64/linker64` etc., the `native_bridge_support` layout. |
| Syscalls | `kernel_api/riscv64/*` + generated switch | ARM64 uses the same asm-generic syscall table and `struct stat` as riscv64. Done, see §7. |
| Signals, guest context | `guest_os_primitives/riscv64/*` | Done: arm64 `ucontext` with `fpsimd_context`, `struct sigaction` with `sa_restorer`, see §8. `guest_setjmp` (bionic `jmp_buf` for the proxy libc): done (M5). |
| Translator glue | `runtime/riscv64/translator*.cc` | Interpret-only (`runtime/translator.cc`); lite translator in M6. |
| NativeBridge arch hook | `native_bridge/riscv64/native_bridge.cc` | Done (M5): `src/arm64/native_bridge/native_bridge_arm64.cc`, see [device.md](device.md). |

Upstream's program runner has two modes. On x86 hosts it goes through
`GuestLoader::StartExecutable` (dynamic loading via the guest `linker64`, full
runtime). On an aarch64 host (riscv64 guest) it uses `TinyLoader` plus an
`InterpretInsn` loop. M2 used the second shape; **since M3 our runner uses the
full runtime** (translation cache, dispatcher, guest threads, signal queue; §8)
and starts static executables the way `StartExecutable` does, minus the guest
linker and vDSO. Dynamic executables come with the `GuestLoader` path later.

## 3. Conventions

### Registers

Decoded register operands are `uint8_t` indices: `0..30` = X/W registers,
`kRegZR = 31` (reads 0, writes discarded), `kRegSP = 32` (stack pointer). The
**decoder** resolves the encoding-dependent meaning of register number 31 (SP
vs ZR), so the interpreter never has to know it.

32-bit (W) writes zero the upper 32 bits. That includes writes to SP (`add wsp, …`).

### Flags (NZCV)

`CPUState::flags` is a `uint16_t` using the masks in `CPUState::FlagMask`. On
x86-64 hosts these are the x86 EFLAGS positions (N=bit 15, Z=14, C=8, V=0), so a
JIT can produce them with `lahf` + `seto`.

**Semantics are Arm's:** C is the Arm carry flag, so after `SUBS`/`CMP` C = 1 means
*no borrow*. That is the inverse of x86 CF after `sub`. A JIT must `cmc` (or equivalent)
after x86 subtraction. Upstream doesn't define this; it's our decision. The
interpreter keeps flags in this format at all times.

### Memory

Guest addresses equal host addresses (`ToHostAddr`/`ToGuestAddr`), as in
upstream. Guest loads and stores go through fault-recoverable helpers, so a bad
access becomes a guest `SIGSEGV` at the faulting instruction (§8, "Faults").

### Instruction coverage

The target profile ([requirements.md](requirements.md#arm64-a64)) is
ARMv8.0-A + AES/PMULL/SHA1/SHA2/CRC32 + LSE + LDAPR. Every encoding outside
what's implemented must reach `Undefined()` and become a guest `SIGILL`. Never
guess.

## 4. Our code (`src/arm64/`)

| Module | Target | Status |
|---|---|---|
| `decoder/include/berberis/decoder/arm64/decoder.h`, `decoder_simd.h` | `bb_decoder_arm64` (header-only) | The whole target profile: integer ISA, LSE, LDAPR, FP, Advanced SIMD, AES/PMULL/SHA1/SHA2, CRC32; tests `arm64_decoder` |
| `interpreter/` | `bb_interpreter_arm64` | `InitInterpreter()`, `InterpretInsn()` for everything the decoder accepts: `interpreter_impl.h` (class, integer/system/memory), `interpreter_simd.cc` (integer SIMD, permutes, structure loads/stores), `interpreter_fp.cc` (scalar and vector FP), `interpreter_crypto.cc` (AES, SHA), `fp_arm64.{h,cc}` (software FP core), `guest_memory_x86_64.cc` (fault-recoverable accesses); tests `arm64_interpreter` (incl. `FpArm64.*`) |
| `runtime_primitives/` | `bb_runtime_primitives_arm64` | `UndefinedInsn()` (logs the encoding, raises `SIGILL`/`ILL_ILLOPC`), `RaiseSynchronousGuestSignal()`, PC alignment check, AAPCS64 virtual call frame; plus upstream's exclusive monitor and, linked, the guest-agnostic `libberberis_runtime_primitives` |
| `kernel_api/` | `bb_kernel_api_arm64` | Syscall layer: generated arm64→x86-64 table + upstream shared emulation and runtime bridge (§7); tests `arm64_kernel_api` |
| `guest_os_primitives/` | `bb_guest_os_primitives_arm64` | Upstream threads/signals sources built for ARM64 + ours: signal frame, `sigaction`, signal delivery, host-pthread guest threads (§8) |
| `runtime/`, `intrinsics/init_state.cc` | `bb_runtime_arm64` | `RunGuestCall`, interpret-only translator, `InitGuestArch`; upstream's `libberberis_runtime` and x86-64 host entries (§8) |
| upstream `code_gen_lib` | `bb_code_gen_lib_arm64` | Host wrappers for guest functions (`all_to_x86_64` + `arm64_to_x86_64`), unmodified |
| `program_runner/main.cc` | `bb_program_runner_arm64` → `berberis_program_runner_arm64` | Runs static AArch64 executables |

### Decoder

`Decoder<Consumer>::Decode(uint32_t)` follows the top-level split of DDI 0487
§C4.1 (op0 = bits [28:25]) and calls exactly one consumer method per
instruction. Hand-written for M2; design decision D5 (generate from Arm's XML)
is revisited at M4 when SIMD&FP lands.

Decoded so far (everything else calls `Undefined()`):

| Group | Instructions |
|---|---|
| DP immediate | ADR, ADRP, ADD/ADDS/SUB/SUBS imm, AND/ORR/EOR/ANDS imm, MOVN/MOVZ/MOVK, SBFM/BFM/UBFM, EXTR |
| Branch/system | B.cond, B, BL, CBZ/CBNZ, TBZ/TBNZ, BR/BLR/RET, SVC, BRK, hint space (as NOP), CLREX/DSB/DMB/ISB, MRS/MSR `NZCV`, `FPCR`, `FPSR`, `TPIDR_EL0`; MRS `DCZID_EL0`, `CTR_EL0`, `MIDR_EL1`; `DC ZVA/CVAC/CVAU/CVAP/CVADP/CIVAC`, `IC IVAU` |
| Loads/stores | LDR literal (+LDRSW, PRFM), LDP/STP/LDPSW/LDNP/STNP, LDR*/STR* with unsigned imm, imm9 unscaled/pre/post, unprivileged, register offset; PRFM/PRFUM. The same forms for B/H/S/D/Q registers. LD1-LD4/ST1-ST4 (multiple structures, single lane), LD1R-LD4R, with post-index |
| Ordered / atomic | LDXR/LDAXR/STXR/STLXR (B/H/W/X), LDXP/LDAXP/STXP/STLXP, LDAR/STLR, LDAPR (FEAT_LRCPC), CAS/CASP families and LDADD/LDCLR/LDEOR/LDSET/LDSMAX/LDSMIN/LDUMAX/LDUMIN/SWP with all A/L variants (FEAT_LSE) |
| DP register | logical and add/sub shifted, add/sub extended, ADC/SBC(S), CCMN/CCMP, CSEL/CSINC/CSINV/CSNEG, MADD/MSUB/S/UMADDL/S/UMSUBL/S/UMULH, UDIV/SDIV/LSLV/LSRV/ASRV/RORV, CRC32/CRC32C, RBIT/REV16/REV32/REV/CLZ/CLS |

| Scalar FP (`decoder_simd.h`) | FMOV (general, register, immediate), FABS/FNEG/FSQRT, FADD/FSUB/FMUL/FDIV/FNMUL, FMAX/FMIN/FMAXNM/FMINNM, FMADD/FMSUB/FNMADD/FNMSUB, FCMP/FCMPE (incl. #0.0), FCCMP/FCCMPE, FCSEL, FCVT between H/S/D, FRINTN/P/M/Z/A/X/I, FCVT{N,P,M,Z,A}{S,U} and SCVTF/UCVTF to/from W/X including fixed point |
| Advanced SIMD integer | three same (logical, ADD/SUB/MUL/PMUL/MLA/MLS, compares, SSHL/USHL, SQSHL/UQSHL/SRSHL/URSHL/SQRSHL/UQRSHL, min/max and pairwise, ADDP, ABD/ABA, halving, saturating add/sub, SQDMULH/SQRDMULH), two-reg misc (REV*, ADDLP/ADALP, CLS/CLZ/CNT/NOT/RBIT, compares with 0, ABS/NEG, SUQADD/USQADD, SQABS/SQNEG, XTN/SQXTN/UQXTN/SQXTUN, SHLL), shift by immediate (SSHR..URSRA, SHL/SLI/SRI, SQSHL/UQSHL/SQSHLU, SHRN/RSHRN and the saturating narrows, SSHLL/USHLL), three different (long/wide/narrow-high, ABAL/ABDL, MLAL/MLSL/MULL, SQDMLAL/SQDMLSL/SQDMULL, PMULL 8B and 1D), by element (MUL/MLA/MLS, S/UMULL, S/UMLAL, S/UMLSL, SQDMULH/SQRDMULH, SQDMULL/SQDMLAL/SQDMLSL), across lanes (ADDV, ADDLV, MAXV/MINV), DUP/INS/UMOV/SMOV, ZIP/UZP/TRN/EXT/TBL/TBX, MOVI/MVNI/ORR/BIC immediate; scalar forms where the encoding has them |
| Advanced SIMD FP | three same (FADD/FSUB/FMUL/FDIV/FMULX/FABD, FMLA/FMLS, FMAX/FMIN(NM), FRECPS/FRSQRTS, FCMEQ/FCMGE/FCMGT/FACGE/FACGT, pairwise FADDP/FMAXP/FMINP/FMAXNMP/FMINNMP), two-reg misc (FABS/FNEG/FSQRT, FRINT*, FCVT*S/U, SCVTF/UCVTF, FCVTN/FCVTL/FCVTXN, FRECPE/FRSQRTE/FRECPX, URECPE/URSQRTE, compares with 0), fixed-point SCVTF/UCVTF/FCVTZS/FCVTZU, FMLA/FMLS/FMUL/FMULX by element, FMAXV/FMINV/FMAXNMV/FMINNMV, scalar pairwise and scalar forms, FMOV vector immediate |
| Crypto | AESE/AESD/AESMC/AESIMC, SHA1C/P/M/H/SU0/SU1, SHA256H/H2/SU0/SU1 |

Outside the profile and so `Undefined()` (decoder tests check one encoding
each): FP16 arithmetic, dot product, RDM, FCMA, JSCVT, BF16, FHM,
FRINT32/64, SHA512/SHA3/SM3/SM4, SVE. Also not yet: LOR (`LDLAR`/`STLLR`),
MSR immediate, `TPIDRRO_EL0`, the `ID_AA64*` registers Linux emulates for EL0.

Tests use encodings produced by `aarch64-linux-gnu-as` (binutils as a black-box
encoding oracle). `BitMasksExhaustive` checks every logical-immediate encoding
against the definition and the known count of 5,334 distinct values.

### Interpreter

One `Interpreter` object per instruction, as upstream riscv64 does: it reads
`insn_addr`, decodes, executes, then `FinalizeInsn()` advances by 4 unless a
branch was taken or an exception was raised, and reports how the
instruction ended. The translator's interpret entry (`runtime/translator.cc`)
keeps calling it without going back to the dispatcher while the next
instruction's translation cache entry is the interpret entry (checked after a
branch and when crossing a page; an entry implies an executable page), no
signal is pending, the instruction was not a syscall or an exception, and
fewer than 256 instructions ran. Semantics come from the Arm ARM
pseudocode (`AddWithCarry`, `ConditionHolds`, `ShiftReg`, `ExtendReg`, the
bitfield-move formulas with `wmask`/`tmask`).

Decisions worth knowing:

- `SVC` calls `RunGuestSyscall()` and then advances `insn_addr` (the return
  address). During the syscall `insn_addr` stays on the `svc`: upstream's clone
  emulation advances the child past it. If a guest signal handler that ran
  during the syscall changed the PC through its ucontext, that PC is kept.
- `BRK` raises `SIGTRAP`/`TRAP_BRKPT` and leaves `insn_addr` on the instruction, as `Undefined()` does for `SIGILL`/`ILL_ILLOPC` (§8, "Faults").
- `DMB`/`DSB` are host `seq_cst` fences. `ISB` does nothing in the interpreter; the JIT (M6) must treat it as a code-synchronization point.
- `CLREX` clears `cpu.reservation_address`.
- Exclusives use upstream's `MemoryRegionReservation` (built into
  `bb_runtime_primitives_arm64`): a load-exclusive records a 16-byte granule
  and its value; the store-exclusive succeeds if a compare-exchange of the
  whole granule against that value succeeds. This allows ABA and spurious
  failures, both permitted by the architecture. 64-bit pairs and `CASP` use
  `cmpxchg16b` (`-mcx16`, as upstream).
- `CAS*`, `LD<op>`, `SWP` are host `__atomic` operations, always sequentially
  consistent (x86 locked instructions are full barriers anyway). `STLR` is a
  seq_cst store so that `STLR; LDAR` keeps Arm's RCsc order on x86-TSO;
  `LDAR`/`LDAPR` are plain loads.
- Exclusives, load-acquire/store-release, `CAS*` and `LD<op>`/`SWP` must be
  naturally aligned (pairs: to the pair size), otherwise `SIGBUS`/`BUS_ADRALN`.
  We implement the target profile without FEAT_LSE2.
- `TPIDR_EL0` maps to `ThreadState::tls` through `GetTlsAddr`/`SetTlsAddr`.
- System register values (constants in `interpreter.cc`):

  | Register | Value | Why |
  |---|---|---|
  | `FPCR` | stored in `cpu.cached_fpcr`, writable bits `0x07c00000` (AHP, DN, FZ, RMode) | trap enables are RAZ/WI as on most cores; FZ16 etc. are outside the profile |
  | `FPSR` | stored in `cpu.emulated_fpsr`, writable bits `0x0800009f` (QC, IDC, IXC, UFC, OFC, DZC, IOC) | M4 FP arithmetic must keep these flags up to date |
  | `DCZID_EL0` | `4`: `DC ZVA` zeroes 64 bytes | common Linux value |
  | `CTR_EL0` | `0x8444c004`: 64-byte lines, PIPT I-cache, IDC = DIC = 0 | guests do explicit cache maintenance, which a JIT can hook |
  | `MIDR_EL1` | `0x000f0000`: implementer 0 (reserved for software) | claims no real CPU, so libraries pick generic paths. Linux emulates this read; we don't set `HWCAP_CPUID` yet, so glibc doesn't read it |

- `DC ZVA` zeroes the aligned 64-byte block; the other `DC` ops and `IC IVAU` do nothing in the interpreter (the JIT must invalidate on `IC IVAU`). EL1-only operations are UNDEFINED.
- Ordinary loads and stores allow unaligned addresses, as Arm normal memory does.
  A faulting access leaves no trace: no destination or base register write
  (SIMD structure loads commit all registers at the end), so a handler can fix
  the cause and return to re-execute it. Stores done as several host stores
  (pairs, 16-byte vectors, ST1-ST4) probe their whole range first, so a
  faulting store writes nothing (Arm would allow a partial write). After the
  first fault, an instruction's remaining accesses are skipped: the guest
  sees one signal per faulting instruction.
- Data addresses are untagged first: Linux runs EL0 with `TCR_EL1.TBI0`, so the
  top byte is ignored (tagged pointers). Addresses the x86-64 host can't map
  (2⁴⁷ and up) raise `SIGSEGV`/`SEGV_MAPERR` with the untagged address, as the
  arm64 kernel reports an unmapped address, instead of reaching the host (a
  non-canonical access is a #GP there, reported as `SI_KERNEL` with no address).
- Not modelled: SP alignment checking (Linux sets `SCTLR_EL1.SA0`, so a load or
  store with a misaligned SP base raises `SIGBUS` on hardware). qemu-aarch64
  doesn't check it either.
- Constrained-unpredictable writeback cases (`ldr x1, [x1], #8`, `ldp x1, x2, [x1]!`)
  do the load first and the base writeback last.

### Program runner

`berberis_program_runner_arm64 guest_executable [args...]`:

1. Checks the ELF header (64-bit, `EM_AARCH64`; TinyLoader itself doesn't check the machine).
2. `InitBerberis()` (translation cache, host entries, thread manager, function
   wrappers, translator, crash reporter).
3. `TinyLoader::LoadFromFile` maps the segments through `MmapForGuest`, so
   `GuestMapShadow` knows which pages are executable; only `ET_EXEC` is
   accepted. `SetMainExecutableRealPath` serves `/proc/self/exe`.
4. `GetCurrentGuestThread()` attaches the main thread; its guest stack has the
   host main thread's stack size. A `ScopedVirtualGuestCallFrame` targets the
   entry point, then the Linux entry frame goes on the stack: `argc`, `argv`,
   `envp`, then auxv (`AT_HWCAP`/`AT_HWCAP2`, `AT_PAGESZ`, `AT_CLKTCK`,
   `AT_PHDR`/`AT_PHENT`/`AT_PHNUM`, `AT_BASE`=0, `AT_ENTRY`, ids, `AT_SECURE`,
   `AT_RANDOM`, `AT_EXECFN`). SP is 16-byte aligned. Strings are not copied
   (guest address = host address).
5. `ExecuteGuestCall()` runs until the guest calls `exit_group`. An undefined
   instruction raises `SIGILL`, which kills the process unless the guest
   handles it.

`AT_HWCAP` is the target set, all implemented: `FP`, `ASIMD`, `AES`, `PMULL`,
`SHA1`, `SHA2`, `CRC32`, `ATOMICS` (our `/proc/cpuinfo` lists exactly these).
LRCPC and DCPOP are implemented but not advertised.
`AT_HWCAP2` is 0.

## 5. Static glibc executables

**Done (M2 exit criterion):** [`tests/smoke/hello_glibc.c`](../tests/smoke/hello_glibc.c),
built with `aarch64-linux-gnu-gcc -O2 -static` (Ubuntu glibc), runs under the
runner with output and exit status identical to qemu-aarch64 (ctest
`smoke_arm64_glibc_hello`). It exercises libc startup, stdio, `snprintf`/`printf`
integer formatting and the SIMD string routines.

Threads and signals: see §8. FP: see "SIMD&FP design" in §7.

What the first attempt (integer-only interpreter) was missing, all done now:

| Need | Where | Count in the binary |
|---|---|---|
| ~~ASIMD + FP loads/stores, `DUP`, `CMEQ`, `UMINP`, ...~~ (done) | string/memory routines | widespread |
| ~~Exclusives and LSE~~ (done) | locks, atomics | 53 |
| ~~`MRS` `DCZID_EL0` + `DC ZVA`~~ (done) | `memset` | 4 |
| ~~`MRS` `CTR_EL0`, `MIDR_EL1`~~ (done) | cpu feature init | 3 |
| ~~`MRS`/`MSR` `FPCR`, `FPSR`~~ (done) | fenv, startup | 10 |
| `MRS` `TPIDR2_EL0`, `GCSPR_EL0` | SME / GCS probes, guarded by HWCAP | 7 |
| ~~Syscalls beyond the shim~~ (done, §7) | startup | n/a |

`MRS TPIDR2_EL0`/`GCSPR_EL0` are only reached when `AT_HWCAP2` advertises SME/GCS,
which it doesn't.

## 6. Testing

| Test | What |
|---|---|
| `arm64_decoder` | Field-level checks on encodings produced by `aarch64-linux-gnu-as`; unallocated encodings reach `Undefined()`; every logical immediate checked against the definition |
| `arm64_interpreter` | Instruction semantics on small snippets (flags, widths, addressing modes, branches, syscalls); `SIGILL` and `SIGTRAP` as death tests. `FpArm64.*`: the software FP core against the host FPU and hand-derived Arm cases (§7, "SIMD&FP design") |
| `smoke_arm64_hello` | `guest/hello_nolibc_arm64` under the runner: one output line and exit status 42, same as `qemu-aarch64` |
| `smoke_arm64_glibc_hello` | Static glibc `printf` program: output line and exit status 42, same as qemu-aarch64 |
| `smoke_arm64_insn_selftest` | Differential test: [`tests/smoke/insn_selftest_arm64.c`](../tests/smoke/insn_selftest_arm64.c) runs 510 instruction forms (integer, exclusives, atomics, 346 SIMD forms incl. loads/stores, saturating/rounding/doubling ops with `FPSR.QC`, by-element, PMUL/PMULL, AES and SHA) over 22 edge-case operands × 22 × 4 initial NZCV states (≈990k cases) and prints one FNV-1a hash per form. Integer forms hash result + NZCV; SIMD forms start from vectors built from the operands and hash both halves of the destination. Output must equal [`insn_selftest_arm64.expected`](../tests/smoke/insn_selftest_arm64.expected), produced by `qemu-aarch64` |
| `smoke_arm64_fp_selftest` | Differential FP test: [`tests/smoke/fp_selftest_arm64.c`](../tests/smoke/fp_selftest_arm64.c) runs 245 scalar and vector FP forms over 34 operands chosen for FP (signed zeros, infinities, NaNs with payloads, denormals, conversion and half-precision boundaries; as doubles, single pairs and half quadruples) × 34 × 6 FPCR settings (four rounding modes, FZ, DN+AHP), ≈1.7M cases. Each case hashes the destination, FPSR and NZCV. Output must equal [`fp_selftest_arm64.expected`](../tests/smoke/fp_selftest_arm64.expected), produced by `qemu-aarch64`; with a case name as argument it prints every result of that case |
| `smoke_arm64_insn_selftest_qemu`, `smoke_arm64_fp_selftest_qemu` | Re-check the golden files against `qemu-aarch64` when it is installed |
| `arm64_guest_abi` | Upstream `guest_abi/arm64` unit tests on our runtime: argument marshalling, and host↔guest function wrappers that run small guest functions through `RunGuestCall` and the interpreter (22 tests) |
| `arm64_m3_<name>` | M3 suite, [`tests/m3/`](../tests/m3/): static glibc programs; stdout + `exit=N` must equal `<name>.expected`. `threads`: pthreads, TLS, mutex/condvar contention, atomics, join values. `signals`: handlers, `SA_SIGINFO`/`SA_NODEFER`/`SA_RESETHAND`/`SA_ONSTACK`, masks and pending signals, `pthread_kill`, EINTR, POSIX timers, `siglongjmp`, ucontext registers. `faults`: `SIGSEGV` (`MAPERR`/`ACCERR`, restartable stores, no writeback on a faulting load), `SIGILL`, `BRK`, misaligned exclusives/atomics/PC, non-executable page, stack overflow on an alt stack, unhandled fault in a child. `mmap`: anonymous/file/shared/private mappings, `MAP_FIXED(_NOREPLACE)`, `mremap`, `mprotect`, `madvise`, `brk`, code written then executed and rewritten. `futex`: WAIT/WAKE, timeouts, REQUEUE, bitsets, WAKE_OP, PI and robust mutexes. `fileio`: flags that differ between arm64 and x86-64 (`O_DIRECTORY`, `O_NOFOLLOW`, `O_DIRECT`, `O_LARGEFILE`, `O_TMPFILE`), read/write variants, stat, directories, links, `fcntl` incl. record locks across processes, `dup3`, `pipe2`, `/proc/self`. `process`: fork/wait variants, SIGCHLD, vfork, fork from a thread, execve, `posix_spawn`, prctl names, `exit_group` from a thread |
| `arm64_m3_<name>_qemu` | Re-checks each golden file against qemu-aarch64 |

Golden files follow the kernel. They are produced by qemu-aarch64; where qemu
diverges from the kernel, those sections follow the kernel's documented
behaviour. qemu has a `tests/m3/<name>.qemu-aarch64.args` file for programs
with known divergences: it runs only the sections listed there (test
programs take section names as arguments), and its output must equal ours for
the same sections. Our runner always runs everything and must match the
golden file.

Known qemu divergences:

| Oracle | Section | Behaviour | Kernel |
|---|---|---|---|
| qemu-aarch64 | `overflow` | Stack overflow into the guard page of a thread with an alt-stack handler: `QEMU internal SIGSEGV` | `SIGSEGV` handled on the alt stack |
| qemu-aarch64 | `futex robust` | Robust mutex whose owner thread exited: hangs (no `set_robust_list`) | `EOWNERDEAD` |
| qemu-aarch64 | `fileio proc` | `stat("/proc/self/exe")` is the emulator | the program |
| qemu-aarch64 | `process vfork`, `exec` | `vfork` is a `fork` (child's writes invisible); `posix_spawn` of a missing file reports an error other than `ENOENT` | shared memory; `ENOENT` |

`exec`: an exec'd aarch64 image is started by the kernel through binfmt_misc,
which on the dev machine is qemu-aarch64 for every emulator (on a device, the
native bridge's binfmt entry). The test only checks exit codes.

When the self-test fails, run the guest with any argument to print every case,
under both, and diff:

```bash
G=~/build/serein/guest/insn_selftest_arm64
diff <(qemu-aarch64 $G v) <(~/build/serein/src/arm64/berberis_program_runner_arm64 $G v)
```

Mutation checks: a deliberately broken V flag shows up in 27 hashes, a broken
UZP2 in exactly the two UZP2 forms, so the test discriminates. Speed for
reference (510 forms, optimized build, runs of interpreted instructions):
about 3 s, vs 0.15 s under qemu's JIT.

### Differential fuzzing (M4)

[`tools/fuzz/arm64_fuzz.c`](../tools/fuzz/arm64_fuzz.c) is a freestanding guest
program: per iteration it draws a random register state (X registers as
edge values, pointers into a scratch page between guard pages, tagged
pointers; V registers with FP specials, single/half lanes; NZCV; FPCR with
RMode/FZ/DN/AHP), writes a block of random encodings from one class into an
RWX slot, runs it from a code template that loads and saves the whole state,
and hashes X0-X30, SP, NZCV, FPSR, FPCR, V0-V31, the scratch page and, if
the block faulted, the signal, its code, address and PC (a handler on an
alternate stack records the ucontext and resumes). Classes are fixed-bit
patterns, so the unallocated encodings inside them are exercised too:
`dp_imm`, `dp_reg`, `ldst_gp`, `ldst_simd`, `ldst_atomic`, `ldst_excl`,
`fp_scalar`, `fp_dp`, `fp_conv`, `fp_fixed`, `fp_3src`, `simd_vec`,
`simd_scalar`, `simd_same`, `simd_misc`, `simd_diff`, `simd_indexed`,
`simd_shift`, `simd_permute`, `simd_across`, `crypto`, `crypto_sha`. Branches
and system instructions aren't fuzzed.

[`tools/fuzz/run_fuzz.sh`](../tools/fuzz/run_fuzz.sh)` [-n iterations] [-s seed] [class...]`
runs a class under qemu-aarch64 and our runner and compares the hashes
(per 10,000-iteration chunk); on a mismatch it prints the first differing
iteration's block, disassembled, and both states. qemu runs as `cortex-a72`
(ARMv8.0 + crypto, the target SIMD&FP profile) for everything but loads and
stores, which use `cortex-a76` (LSE, LDAPR) and one instruction per block.
[`tools/fuzz/probe_insns.c`](../tools/fuzz/probe_insns.c) asks an oracle about
single encodings (`qemu-aarch64 ./probe_insns probe_insns 9bdc77b2 ...`).

[`tools/fuzz/campaign.sh`](../tools/fuzz/campaign.sh) runs a class in parallel
seed shards until it has executed a target number of instructions. M4 exit
run (2026-10-09): ≥ 1.0×10⁸ executed instructions in each of the 22 classes,
2.2×10⁹ in total, no unexplained divergence; 35 chunks of ~163,000 (all in
load/store classes) reported `EXPLAINED` (a computed address in the
runtime's code pool).

Bugs it found: the second access of a faulting pair queued a second signal
(fixed: later accesses are skipped); tagged and out-of-range addresses
(fixed: TBI, `SEGV_MAPERR`).

Explained divergences, which `arm64_fuzz.c` normalizes or masks:

| Case | qemu | Us |
|---|---|---|
| Should-be-one/zero fields: SMULH/UMULH `Ra`, CAS/CASP `Rt2`, LDAPR `Rs`, LDAR/STLR `Rs`/`Rt2` (CONSTRAINED UNPREDICTABLE) | UNDEFINED | executes as the canonical form |
| LDLAR/STLLR (FEAT_LOR, ARMv8.1) | executes (`cortex-a76`) | UNDEFINED (outside the profile) |
| STXR/STLXR to a misaligned address without a reservation | store fails, no fault | `SIGBUS` (the pseudocode checks alignment before the monitor) |
| Destination registers of a load that faults (UNKNOWN in the Arm ARM) | those loaded before the fault are written | unchanged |
| Memory of a store that faults (may be partially written) | sometimes the first part | unchanged |
| `si_addr` of a fault beyond the host address space | 0 | the untagged address (as the kernel) |
| Guest access into our runtime's own mappings (shared address space, moved by ASLR), above all upstream's host code pool, mapped `MAP_32BIT` somewhere in [1 GiB, 2 GiB) | fault | succeeds or `SEGV_ACCERR`, varies between runs. The fuzzer keeps load/store base registers out of that range; anything else nondeterministic, `run_fuzz.sh` reruns and reports as `EXPLAINED` |

Feature profile: NEON, AES, PMULL, SHA1, SHA2, CRC32, LSE and LRCPC are
available; SHA512, SHA3, FP16, dot product, RDM, JSCVT, FCMA, BF16, I8MM, SVE
and MTE raise `SIGILL`. `mrs midr_el1` is emulated, as Linux does. Encodings
the Arm ARM makes UNDEFINED (e.g. `ORR` W with `imm6` ≥ 32, CASP with an odd
register) are UNDEFINED.

## 7. Syscalls

`bb_kernel_api_arm64` replaced the first, hand-written M2 shim. Upstream's generator
(`third_party/berberis/kernel_api/tools/gen_kernel_syscalls_translation.py`)
already supports `arm64` as a source arch with the kernel-derived
`kernel_api_arm64.json`; regenerating riscv64 with it reproduces upstream's
checked-in file byte for byte. `tools/build/regen_arm64_syscalls.sh` writes:

| File | Generator |
|---|---|
| `src/arm64/kernel_api/gen_syscall_emulation_arm64_to_x86_64-inl.h` | `gen_kernel_syscalls_translation.py arm64 x86_64` |
| `src/arm64/guest_os_primitives/gen_syscall_numbers_x86_64.cc` | `gen_kernel_syscalls_mapping.py` (guest↔host numbers, used by seccomp filters in prctl) |
| `src/arm64/guest_os_primitives/include/.../gen_syscall_numbers_arch.h` | `gen_kernel_syscalls_numbers.py` (`GUEST_NR_*`) |

The arm64 table is the riscv64 one minus `riscv_hwprobe` and `riscv_flush_icache`.
ABI-compatible syscalls go straight to the host; the rest call `RunGuestSyscall___NR_*`:

| Source | Contents |
|---|---|
| Upstream, guest-independent (unmodified) | `exec_emulation`, `fcntl_emulation`, `main_executable_real_path_emulation`, `open_emulation` (`/proc/self/maps`, `/proc/cpuinfo`), `sys_mman_emulation`, `sys_prctl_emulation`, `sys_ptrace_emulation`, `unistd_emulation`, the inline handlers in `syscall_emulation_common.h`, `guest_os_primitives/guest_map_shadow.cc` |
| Upstream `kernel_api/riscv64/` (unmodified) | `syscall_emulation_arch.cc` (`struct stat` conversion, fcntl/ptrace hooks) and `epoll_emulation.cc`: arm64 shares the asm-generic `struct stat`, `struct flock` and unpacked `struct epoll_event` with riscv64 |
| Ours: `kernel_api/open_emulation_arm64.cc` | open flags: arm64 uses ARM values for `O_DIRECTORY`, `O_NOFOLLOW`, `O_DIRECT`, `O_LARGEFILE` (swapped vs x86-64) |
| Ours: `kernel_api/syscall_emulation.cc` | entry point (X8, X0-X5), `ioctl`, `newfstatat`, `fadvise64`, `execveat`, and the runtime bridge |

Runtime bridge: upstream's `kernel_api/runtime_bridge.cc` (unmodified):
`mmap`/`munmap`/`mprotect`/`mremap` through `*ForGuest` (arm64 and x86-64 share
`MAP_*`/`PROT_*`; we don't advertise BTI/MTE), `rt_sigaction`, `sigaltstack`,
`timer_create` (with `sigevent_emulation.cc`), `clone`, `exit` (ours, §8).
`clone3` and `rseq` are `ENOSYS`, as upstream; glibc falls back to `clone`.
arm64's `clone` takes `tls` before `child_tid`, the order runtime_bridge passes
on; the threads test would fail otherwise. `RunGuestSyscall` disables pending
signals for the duration of the syscall, as upstream, so guest handlers run
immediately and a blocking syscall returns `EINTR` after the handler.
`kGuestCpuinfoPath` is `/system/etc/cpuinfo.arm64.txt`, but stock images lack
it, so `proc_emulation_arm64.cc` intercepts guest `openat` of `/proc/cpuinfo`
(also ART's bind mount over it) and `/proc/self/auxv` and serves generated
guest contents; `uname` reports `aarch64` (M5, [device.md](device.md)).

Build note: `tools/build/bp2cmake.py` used to export every `-D` cflag as a
PUBLIC definition, so `libberberis_base` pushed `NATIVE_BRIDGE_GUEST_ARCH_RISCV64`
into every ARM64 target. Guest-arch defines are now exported only by modules
named for that guest.

### SIMD&FP design

- `decoder_simd.h` decodes every SIMD&FP data-processing instruction into one
  `SimdArgs` (op enum, Q, scalar, element size, registers, immediates),
  validating size/Q constraints there, so unallocated combinations are UNDEFINED
  and the interpreter only implements lane semantics. Loads/stores stay in the
  main decoder (`MemOp::kLoadFp/kStoreFp`, `LoadStorePairArgs::fp`, `SimdStructArgs`).
- `interpreter_simd.cc` works on `CPUState::v` (`__uint128_t`, lane 0 in the low
  bits) with three handlers: same-width lane ops, width-changing ops (long, wide,
  narrow-high, saturating narrows, pairwise-long, across lanes) and the rest
  (copies, permutes, tables, immediates). `Interpreter::Simd` sends FP ops to
  `interpreter_fp.cc` and AES/SHA to `interpreter_crypto.cc` (from the
  pseudocode's `AESShiftRows`/`AESMixColumns`/`SHA256hash`...; the S-box is
  computed from its GF(2⁸) definition). By-element forms set
  `SimdArgs::indexed` and read Vm's lane `imm`.
- 64-bit vector forms and scalar forms zero the rest of the destination; the
  "2" narrowing forms (`XTN2`, `SHRN2`, `ADDHN2`, ...) keep the low half; `INS`
  and single-lane loads keep the other lanes.
- Saturating integer ops set `FPSR.QC` (`cpu.emulated_fpsr`).
- FP arithmetic (M4) goes through a software FP core,
  `interpreter/fp_arm64.{h,cc}`, written from the Arm ARM shared pseudocode
  (`FPUnpack`, `FPRound`, `FPProcessNaNs(3)`, `FPAdd`, `FPMulAdd`, `FPDiv`,
  `FPSqrt`, `FPMax/Min(Num)`, `FPCompare*`, `FPRoundInt`, `FPConvert`,
  `FPToFixed`, `FixedToFP`, the estimates and fused steps). It is the
  interpreter's reference semantics: bit-exact results and FPSR flags for
  every FPCR setting we implement (RMode, FZ, DN, AHP), with Arm's rules where
  they differ from x86 (default NaN `0x7fc00000`, SNaN-before-QNaN operand
  order, tininess detected before rounding, flush-to-zero before rounding,
  invalid for a QNaN addend with inf × 0, saturating FP→int conversions,
  FMIN/FMAX signed-zero order). A real is `sign × mant × 2^exp` with a
  128-bit `mant` and a sticky bit where exact results need more bits.
  Half precision is used only by conversions (FZ16 ignored, AHP honoured);
  FP16 arithmetic is outside the profile. A JIT (M6) will want host-FPU fast
  paths; this core is what they are checked against.
- `fp_arm64_test.cc` checks the core against the host SSE unit where Arm and
  IEEE agree (FZ = DN = 0, non-NaN results): add, sub, mul, div, sqrt, fma,
  `FCVT` S↔D and `FRINT*` in all four rounding modes, 200k operand pairs each
  biased towards specials, ties and the normal/denormal boundary, results and
  IOC/DZC/OFC/IXC identical. UFC isn't compared (x86 detects tininess after
  rounding). Arm-only behaviour has hand-derived cases.

## 8. Runtime, threads and signals

The ARM64 runtime is upstream's, assembled per guest the way upstream's
riscv64 modules are, with a few ARM64 files of ours:

| Piece | Source |
|---|---|
| `ExecuteGuest` loop, `ExecuteGuestCall`, `InitBerberis` | upstream `libberberis_runtime` (guest-agnostic, generated target, linked as is) |
| Host entries (`berberis_RunGeneratedCode`, `berberis_entry_Interpret`, ...) | upstream `runtime/runtime_library_x86_64.cc`, compiled against the ARM64 `ThreadState` (it embeds field offsets) |
| Translator front end | ours, `runtime/translator.cc`: interpret-only. Every PC gets `kEntryInterpret` (or `kEntryNoExec` if `GuestMapShadow` says the page isn't executable). The entry interprets one instruction and dispatches again; pending signals are checked at each dispatch. Defines the stop address for host→guest calls |
| `RunGuestCall` | ours, `runtime/run_guest_call.cc`: AAPCS64 argument registers and stack, inside a `ScopedVirtualGuestCallFrame` |
| Translation cache, signal queue, function wrappers | upstream `libberberis_runtime_primitives` (guest-agnostic, linked as is) |
| Guest threads, signal actions, alt stack, thread map | upstream `guest_os_primitives` common sources compiled for ARM64 |

**Guest threads and processes.** Upstream's `CloneGuestThread` starts the host side of a
guest thread with a raw `clone()` without `CLONE_SETTLS`, so all guest threads
share the parent's host TLS (upstream TODO b/280551726). On a glibc host that
fails at once: glibc still believes the process is single-threaded and its
lock fast path unlocks without a futex wake (we hit a deadlock on the
TranslationCache mutex), and `errno` and the malloc tcache become shared.
`guest_os_primitives/guest_thread_host_pthread.cc` therefore gives each
`CLONE_VM | CLONE_THREAD` guest thread a host pthread of its own, as qemu-user
does, and emulates `CLONE_SETTLS`, `CLONE_PARENT_SETTID`, `CLONE_CHILD_SETTID`
and `CLONE_CHILD_CLEARTID` (zero + `FUTEX_WAKE` once the thread no longer
touches guest memory). The guest `exit` syscall longjmps back to the thread's
start routine, which detaches the `GuestThread` and returns, so glibc reclaims
the pthread normally. Other clone shapes (fork without `CLONE_VM`, vfork) go to
upstream's code, compiled with `CloneGuestThread` renamed; upstream's `exit` is
renamed the same way and still serves the main thread.

`vfork` (`CLONE_VM | CLONE_VFORK`, no `CLONE_THREAD`) is ours as well: glibc's
aarch64 `vfork` passes the current SP as the child stack and the child
returns with `br x30`, but upstream clears LR whenever a stack is given (the
kernel doesn't), so the child jumped to 0. Since the parent is suspended until
the child exits or execs, the parent then destroys the child's `GuestThread`
and removes its entry from the shared thread map.

Fork (no `CLONE_VM`) is upstream's raw `clone`. Limitation, as upstream: if
another guest thread holds a runtime lock (translation cache, thread map, host
malloc) at that instant, the child inherits it locked and deadlocks. Seen in
about 1 of 40 runs of a fork from a secondary thread while the main thread was
running new code. qemu-user avoids this by taking its locks around fork
(`fork_start`); doing the same here means reaching upstream's private mutexes.
Roadmap: M7.

**Signals.** Upstream runs a guest handler as a nested guest call: the host
handler queues the signal; at the next dispatch (or immediately, inside a
syscall) `ProcessGuestSignal` saves the guest state, calls the handler with
`(signo, siginfo*, ucontext*)` and restores the state from the ucontext when
it returns. Upstream builds that ucontext in host memory; ours writes the
frame (siginfo + ucontext) below the guest SP, or on the alternate stack, as
the kernel does, because conservative GCs (Boehm in IL2CPP) scan a suspended
thread's stack for its registers. No `sa_restorer` or `rt_sigreturn` is
involved; `siglongjmp` out of a handler works because
`ExecuteGuestCall` detects the stack switch. Ours:

- `guest_context_arch.h`: the arm64 `ucontext` (4560 bytes; `sigcontext` with
  `fault_address`, X0-X30, SP, PC, PSTATE.NZCV, and an `fpsimd_context` record
  with FPSR, FPCR, V0-V31 followed by the terminator). No `esr_context` yet.
- `guest_signal_arch.h`: arm64 `struct sigaction` (handler, flags,
  `sa_restorer`, mask: 32 bytes). `guest_signal.cc`: `MINSIGSTKSZ` 5120;
  `sa_restorer` is accepted and ignored, since handlers never return through it.
- `guest_signal_handling_arch.cc` (`ProcessGuestSignal`): like upstream's, plus
  kernel behaviour upstream lacks. `SA_RESETHAND` resets the guest action (upstream
  kept reporting the old handler; found by `arm64_m3_signals`). `uc_sigmask`
  holds the pre-delivery mask and is installed when the handler returns, as
  `rt_sigreturn` does.

Known differences from the kernel, kept from upstream: a handler that runs during a
syscall sees the PC of the `svc` (the kernel reports the next instruction) and
X0 still holding the first argument. Guest actions for `SIGABRT` are refused
(upstream reserves it for debugging).

**Faults.** As the kernel reports them, with the ucontext PC on the faulting
instruction:

| Cause | Signal | How |
|---|---|---|
| Load/store to an unmapped or protected address | `SIGSEGV`, `SEGV_MAPERR`/`SEGV_ACCERR`, `si_addr` = data address | Guest accesses go through `interpreter/guest_memory_x86_64.cc`: one asm function per access size with recovery code registered at `InitInterpreter()`, the technique of upstream's `faulty_memory_accesses_x86_64.cc`. The host `SIGSEGV` handler queues the guest signal and resumes at the recovery code; the interpreter drops the instruction; the signal is delivered at the next dispatch |
| Atomic-class access to a bad address | same | Exclusives, acquire/release, CAS and LSE use host atomics, which can't recover, so a read or write probe (`lock orb $0`) takes the fault first. `DC ZVA` probes its block too |
| Misaligned exclusive/atomic/acquire-release, misaligned PC | `SIGBUS`, `BUS_ADRALN`, `si_addr` = address / PC | `RaiseSynchronousGuestSignal`: `rt_tgsigqueueinfo` to ourselves with pending signals disabled, as upstream's `HandleNoExec`, so the guest handler runs at once |
| Undefined instruction, `BRK` | `SIGILL`/`ILL_ILLOPC`, `SIGTRAP`/`TRAP_BRKPT`, `si_addr` = PC | same |
| Executing a non-executable page | `SIGSEGV`/`SEGV_ACCERR`, `si_addr` = PC | upstream: `kEntryNoExec` from `GuestMapShadow`, `HandleNoExec` |

Without a guest handler the host's default action ends the process with the
same signal.

**Shared address space.** Guest addresses are host addresses, so the
runtime's own allocations (translation cache entries for newly executed code,
thread state, host malloc, which the runner sends to mmap) can land in holes the
guest unmapped, and a later guest `MAP_FIXED` there overwrites runtime memory.
The `mmap` test first unmapped a page and mapped it back with `MAP_FIXED`:
under our runner the host had reused the hole and crashed. qemu keeps guest
memory in a separate reserved range; upstream Berberis has the same exposure
as we do. The usual pattern (reserve with `PROT_NONE`, then `MAP_FIXED` inside
the reservation) is safe. Roadmap: steer runtime allocations into a reserved
arena (M5/M7).
