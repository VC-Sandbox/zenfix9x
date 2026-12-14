# Investigation: Windows 9x crashes on AMD Zen 2 hosts

This document records how the crash was found, what was measured, what is proven, and what is still a model.
The fix itself is described in [HOW-IT-WORKS.md](HOW-IT-WORKS.md).

The hunt started while working on KernelEx-NG (an API extension for Windows 98). The problem has nothing to do with
that project: it happens on a Windows 98 SE without KernelEx-NG (the guest only has the patcher9x VMM patch that
modern CPUs need). Unpatched Windows 95 OSR2.5 crashes the same way, and the same
patch removes it there (section 6).

**Scope warning.** Every measurement here was made on one host CPU only: an AMD Ryzen 9 3900XT (Zen 2, family 17h,
model 71h, CPUID 00870F10). The guests ran in QEMU/KVM *nested* (KVM inside a KVM virtual machine). Nothing was
measured on other Zen 2 parts, on other Zen generations, on bare-metal KVM, VMware, VirtualBox or Hyper-V. It needs
testing on other Zen 2 CPUs (for example Ryzen 5 3600, Ryzen 7 3700X, Ryzen 9 3950X, Ryzen 4000-series APUs, EPYC
Rome), on other Zen generations (Zen/Zen+, Zen 3, Zen 4, Zen 5), and on non-nested KVM, VMware, VirtualBox and
Hyper-V. See section 7.

Contents

1. [Symptoms and environment](#1-symptoms-and-environment)
2. [How it was reproduced](#2-how-it-was-reproduced)
3. [Root cause evidence](#3-root-cause-evidence)
4. [Why it happens: the current model](#4-why-it-happens-the-current-model)
5. [What was tried](#5-what-was-tried)
6. [The fix and its results](#6-the-fix-and-its-results)
7. [Open questions and what testers should report](#7-open-questions-and-what-testers-should-report)

Addresses are virtual addresses as loaded. KERNEL32.DLL, USER32.DLL, GDI32.DLL and COMCTL32.DLL are Windows 98 SE
system files. Windows 95 addresses are marked as such.

---

## 1. Symptoms and environment

### What users see

Windows 98 SE running as a virtual machine guest on a Zen 2 host crashes at random (Windows 95 OSR2.5 too, see section 6):

- **Explorer crashes** after a few folder clicks, while the taskbar repaints, or when programs open and close
  windows. Explorer restarts or the desktop stops responding.
- **Fault dialogs at impossible places.** Typical addresses:
  - COMCTL32 `BFE92752` (`push dword [esi+38h]`) with a correct ESI,
  - KERNEL32 `BFF92C0E` / `BFF92B9E` (`push dword [esp+14h]` inside ResetEvent / SetEvent),
  - EIP `00000000`, EIP `00000001`, EIP `00000019`,
  - EIP on the thread's own stack (`005FF96C`, `005FF9C4`), i.e. a return into stack data,
  - EIPs *inside* an instruction (KERNEL32 `BFF72323`/`BFF72324` in the 4-byte instruction at `BFF72321`,
    `BFF9AF52` inside the 5-byte call at `BFF9AF50`).
- **Blue screens** "A fatal exception 0E has occurred at 0167:BFF92C0E". The "0E" is misleading: KERNEL32's
  unhandled-exception path maps an access violation (C0000005) to that text. The hardware fault was a #GP(0)
  (vector 0Dh, see 3.2).
- **Hangs**: the test window freezes with an hourglass, or the shell disappears.

Inside a crashing program, the dialog typically says "c0000005 info 0/ffffffff": that is a #GP handed to KERNEL32,
not a page fault.

The same Explorer crashes are reported by other users of Windows 9x in the patcher9x issue tracker: on Zen 2
(Ryzen 5 Pro 4650G #18, Ryzen 7 4800H #19, Ryzen 5 4600G #38), on **Zen 4** (Ryzen 5 7600 with Windows 95, only with
SMT on, #26) and on a Zen+ 2400G under VMware (#21). One commenter (#38) saw no problem on Zen/Zen+ (2200G, 2400G) and
Zen 3 (5600G, 5700G). These reports are not verified here.

### Test environment

| Item | Value |
|---|---|
| Host CPU | AMD Ryzen 9 3900XT (Zen 2), 12 cores |
| Host microcode | 0x08701034, later 0x08701035 (after a BIOS update) |
| Virtualisation | Linux KVM host (L0) -> Linux KVM guest (L1) -> Windows 9x guest (L2), i.e. nested KVM |
| Guest VMM | QEMU 10.0 with KVM, `-cpu max` minus AVX/AVX2/FMA/F16C, 1 vCPU, 1.5 GB RAM |
| Guests | Windows 98 SE (with the patcher9x VMM patch needed on modern CPUs, DMA disk driver on), Windows 95 OSR2.5 |
| Software emulation control | QEMU TCG (no KVM) |

The same kind of Explorer crashes was reported in VMware Workstation and in plain (non-nested) KVM on the same host.
These were not measured with the reproducer or probed. All measurements and all fix results in this document are from
nested KVM only.

Host settings that made **no** difference:

- Precision Boost Overdrive off, XMP off (JEDEC RAM timings), 8 runs: 7 BSOD + 1 fault dialog.
- Newer BIOS (microcode 0x08701035), 8 runs: 7 BSOD + 1 hang. It was not confirmed whether the BIOS reset turned
  SMT, PBO or XMP back on.
- SMT off in the BIOS (single trial): THUNKTST `cb` blue screen within 10 s.

So overclocking, memory timings and firmware age are excluded.

---

## 2. How it was reproduced

### The reproducer: THUNKTST

THUNKTST (in `test/` of this repository) is a plain Win32 program. It calls USER32 and GDI32 functions in a loop from
worker threads. On Windows 9x most of these calls go down to 16-bit USER.EXE / GDI.EXE through KERNEL32's 32->16
thunks. Every call goes through a checker that loads known values into EBX/ESI/EDI, a real frame into EBP, records
ESP, and compares all of them after the call. A wrong value is logged as `BAD` and the thread is restored.

Command line: `THUNKTST <seconds per phase> [cb|idle] [function mask hex] [threads] [tool]`

The standard reproducer used for every round below is:

```
THUNKTST 45 cb 28
```

- `45`: 45 seconds per phase. Phases A (1 worker), B (4 workers), C (4 workers + a memory churn thread), D (1 worker +
  memory churn).
- `cb`: each worker owns a "marker" window and calls ShowWindow/MoveWindow/SendMessage on it, so 16-bit USER calls the
  window procedure back while the thunk is in progress.
- `28`: function mask, bits 3 and 5 = `ShowWindow(SW_SHOWNOACTIVATE)` and `ShowWindow(SW_HIDE)`. The marker windows
  have taskbar buttons, so every toggle makes Explorer add/remove and repaint a taskbar button.

Two more ingredients turned out to be required:

- **Explorer must run.** With the shell terminated, 4/4 runs were clean (with Explorer about 7/8 failed). Which part
  of Explorer's activity matters is unknown; a stand-in shell that repaints taskbar-like buttons with the same APIs did
  not reproduce the effect. The victims include Explorer, THUNKTST, other test programs and KERNEL32's own Win16 task.
- **Window enumeration.** The test harness polled the guest every few seconds and enumerated every window
  (EnumWindows + GetClassName/GetWindowText/GetWindowRect for every window and child). Without that polling, THUNKTST
  alone passed 2/2 runs of 60 s. A separate program doing the same enumeration in a loop brought crashes back (1/2
  BSOD).

With these, an unmodified Windows 98 SE crashed in 7-8 of 8 runs within 10-46 s on the early test days. Later the
unpatched pass rate in the same setup was about 25-33 % per run (see section 5).

### Trials and verdicts

Each trial boots a fresh copy-on-write overlay of the same guest image, starts the reproducer, and classifies the
result after the run:

| Verdict | Meaning |
|---|---|
| OK | Reproducer finished, no fault, the taskbar window (`Shell_TrayWnd`) still exists at the end |
| BSOD | Windows blue screen |
| FAULTDLG | A "this program has performed an illegal operation" dialog (any process) |
| HUNG / HUNG_END | Guest stopped responding, or the reproducer did not finish / the shell was gone at the end |

Rounds ran either one VM at a time or four VMs in parallel. Arms (patched images vs controls) were interleaved and
shuffled in blocks. From round 16 on, most rounds (not 18, 24 and 28-30) had pass/fail rules written down before
they ran.
Significance is Fisher's exact test.

### Probes

All probes are guest-side or L1-host-side tools; none changes Windows code.

- **Ring-0 fault logger.** A VxD-level hook chained in front of the guest IDT entries for #SS (0Ch) and #GP (0Dh).
  It records the hardware frame (CS:EIP, SS:ESP, EFLAGS, error code, segment registers). Later versions keep the
  first faults from the flat 32-bit code selector in a "sticky" area that is never overwritten, the ring-3 general
  registers, 128 bytes and then 0x240 bytes of the ring-3 stack around ESP, and the CPU's last-branch records.
- **Last-branch records (LBR).** The guest sets DEBUGCTL.LBR (MSR 1D9h) with a small MSR tool and reads MSRs
  1DBh-1DEh (last branch from/to, last exception from/to) at each fault. On AMD, "last exception from/to" is the last
  branch taken *before* the exception.
- **MSR tool.** Reads and writes guest MSRs (used for LBR and SPEC_CTRL tests).
- **Hidden segment state.** In L1, KVM was loaded with the #GP intercept on, and a kprobe on the #GP exit handler read
  the guest's VMCB save area at the faulting instruction: hidden CS/SS/DS/ES/FS/GS/LDTR (selector, attributes,
  limit, base), RIP, RSP, error code. The same method read the hardware LBR from the VMCB.
- **VM-exit tracing.** kvm_exit tracing in L1 filtered to the test VM, to see whether a VM exit (interrupt, etc.)
  happened at a given guest RIP.
- **Call-integrity checks ("twins").** Selected calls in COMCTL32, GDI32 and Explorer were redirected through small
  checkers that save ESI/EDI/EBX/EBP/ESP before the call and compare them, plus the stdcall ESP delta, afterwards.
- **Software emulation (TCG)** as a control, and TCG plugins that check page-table stores against TLB flushes, count
  executions per address, find self-modifying code and profile call paths.

The gdb stub with single-stepping hung this nested guest and was not used.

---

## 3. Root cause evidence

### 3.1 The Zen 2 stack engine is necessary (PROVEN)

Zen cores have a "stack engine": the front end tracks ESP changes of push/pop/call/ret as a hidden running delta, so
these instructions do not wait for the real ESP. The StackWarp paper (USENIX Security 2026) documents that bit 19 of
MSR `C001_1029` disables it.

Experiment: on the host, SMT offline, bit 19 set on every CPU (MSR value 0x3000310E08002 -> 0x3000310E88002).

| Stack engine | Runs (THUNKTST 45 cb 28, unmodified Windows 98 SE) | Result |
|---|---|---|
| ON (normal) | 32 (series with PBO+XMP, stock, new BIOS) | 32/32 crashed within 10-46 s |
| OFF (bit 19 = 1) | 8 | 8/8 OK for the full 120 s, no BAD call, no ring-3 flat #GP in the hidden-state trace |

An Explorer browsing script (12.5-12.8 min each): stack engine OFF 7 rounds, 0 restarts, 0 fault dialogs; ON 6 rounds,
1 Explorer restart, 2 fault dialogs.

Disabling the stack engine is a host-wide MSR change that costs performance and needs root on the host. It is the
diagnosis, not the fix.

### 3.2 The architectural state is valid at the fault (PROVEN); a wrong internal stack pointer (interpretation)

Windows 98's flat ring-3 data/stack selector `016F` is an **expand-down** 32-bit data segment (VMCB attributes
0x4F7, limit CE60h, so valid offsets are CE61h..FFFFFFFFh). Modern operating systems never use expand-down segments.

The hidden-state captures of 5 #GP(0) faults at `BFF92C0E` / `BFF92B9E` all showed: CS flat, SS/DS/ES `016F` valid,
RSP `0084FB88` (or `0059FB50`), FS = the thread's TIB, error code 0. Both addresses the instruction touches
(ESP-4 and ESP+14h) are far above CE60h. Architecturally, `push dword [esp+14h]` cannot fault there.

The thread's stack memory at the fault was also correct (`[esp+14h]` held the event handle). A fault-retry mode in the
logger (re-execute the faulting instruction up to twice) still failed 8/8; when a retry passed, ESP ended 8 bytes off.

Then the LDT entry `016F` was rewritten to a normal expand-up flat 4 GB segment. The #GP at `push [esp+14h]` disappeared,
but the runs still failed (4 BSOD + 1 fault dialog of 5), now with:

- THUNKTST `BAD ShowWindow ... ESP moved 0 (should 8)`: a stdcall return left ESP wrong;
- #GP while executing the stack (`005FF96C`): a `ret` to a wrong slot;
- the KERNEL32 system thread executing its own stack.

Proven here: the hidden segment state and the stack memory are correct, and the faults occur at instructions that
cannot fault architecturally.

Interpretation (not proven): the CPU sometimes computes stack addresses from a wrong ESP while the committed ESP is
right. With the expand-down segment, a too-low internal ESP would fail the limit check and show up as the
"impossible" fault; with an expand-up segment the same error becomes wrong returns. This conflicts with one measured
fact: an SS limit violation on this CPU raises #SS (0Ch), not #GP (0Dh). The vector is unexplained (section 4).

Software emulation (TCG) never showed any of this (4 x 300 s, about 21 million checked calls each, 0 wrong). Note: QEMU
TCG does not enforce segment limits, so "clean under TCG" alone would not exclude a limit-class bug. The decisive
proofs are 3.1 and the hidden-state capture above.

### 3.3 The crashing instructions

The faulting instruction is almost always the first explicit stack or memory access right after a near `ret`
(often `leave ; ret N`) that followed a 32->16 thunk call.

| Victim | Instruction | Last branch before it (LBR) | Notes |
|---|---|---|---|
| KERNEL32 `BFF92C0E` (ResetEvent) | `ff 74 24 14  push dword [esp+14h]` | `ret` of helper `BFF7A2B1` -> `BFF92C08` | KERNEL32 Win16 task thread, called from 16-bit USER |
| KERNEL32 `BFF92B9E` (SetEvent) | `push dword [esp+14h]` | helper `ret` `BFF7A2B1` | same pattern |
| KERNEL32 `BFF7B817` (handle lookup) | `push dword [esp+10h]` | `call` at `BFF92C12` | seen in control runs, in a cross-process synthetic reproduction, and as the moved fault after run-time rewrites of the Set/ResetEvent site |
| COMCTL32 `BFE92752` | `push dword [esi+38h]` | GetDC's `leave ; ret 4` at `BFC024B8` | ESI correct (`004322FC`), ESP = exactly the value after `ret 4` |
| COMCTL32 `BFE92C52` | `push dword [m32]` | GDI32 `BFF22485`: `pushw [ebp+8] ; push [ebp+0Ch] ; call [BFF21796]` (16-bit thunk) `; ... ; leave ; ret 8` | same shape as GetDC |
| COMCTL32 `BFE926DC` | `movsd` | COMCTL32 `BFE92732`: `pop edi ; pop esi ; leave ; ret 8` | |
| GDI32 `BFF25156` | `mov ax,[ecx+2]` | `leave ; ret 4` of a pure 32-bit handle lookup | 2nd instruction after the ret |
| Explorer `407CB0` | `ret 8` returning to `00000001` | | end of the taskbar button paint routine |
| KERNEL32 `BFF719BC` | `pop dword fs:[0]` | return from `call edx` in the 16->32 callback helper | ESP in the shared arena, impossible for the thread |
| Explorer `0040662E` | `push dword [ebp+10h]` | `je` at `0040659C` (not a return) | |
| EIP `00000000` | | ResetEvent epilogue `ret 4` at `BFF92C34` | see 3.4 |

Of the 7 victim classes with LBR records in round 30, 6 were a `PUSH m32` (opcode FF /6, any base register) and one
was a `movsd`. Over all classes, victims also include `POP m32`, `RET` / `RET imm16` and a `mov` load.

The **GetDC class** was caught in flight once by the call-integrity check: at COMCTL32 `BFE9274C`
(`call [BFE9155C]` = USER32 GetDC, stdcall with 1 argument) the committed ESP came back with delta 0 instead of 4.
ESI/EDI/EBX/EBP were preserved, EAX was a valid-looking HDC. The callee's `ret 4` behaved like `ret` (or one extra
push survived). Single catch.

### 3.4 The EIP-0 class and the +0x44 shift

A recurring capture: EIP 0, ESP `005FFED0`, Explorer's taskbar thread, registers EAX 1, EDI `BFF92C17`,
ESI `16E7453A` (a stale dword popped from the shifted slot `005FFEC4`, not the event object). This class also occurs
in unpatched runs. Decoded from 0x240-byte stack captures (more than 40 captures of this class over the later rounds;
the first 4 were decoded in full and checked independently by several reviewers):

- The registers are exactly what ResetEvent's epilogue produces:

  ```
  BFF92C30  mov eax,edi
            pop edi
            pop esi
  BFF92C34  ret 4
  ```

  executed with ESP **0x44 bytes too high**. The 16->32 entry frame is intact (EBP `005FFE8C`), so the correct return
  slot (`EBP-8` = `005FFE84`) still holds the right return address `BFF93FB3`.
- Every slot up to `push esi` at `BFF92C1D` was written at the correct ESP. The return address of the next instruction,
  `call BFF92D88` at `BFF92C1E`, was never written at its correct slot; it landed 0x44 higher. So **ESP gained +0x44
  between two adjacent instructions, `push esi` (BFF92C1D) and `call BFF92D88` (BFF92C1E).** (Located in 3 of 3
  captures of one round by a pre-registered rule; all later captures fit.)
- In the one traced capture, L1 tracing showed **no VM exit** at `BFF92C1D`/`BFF92C1E` (exits handled by L0 alone are
  not visible to this trace). In other runs, interrupts at exactly
  `BFF92C1E` happened twice without any crash. An interrupt at that point is not sufficient.
- The last register-form use of ESP before the shift is `mov ebp,esp` at `BFF7B510` (inside the handle lookup called
  by ResetEvent). The distance from there to the correct ESP at `BFF92C1E` is exactly 0x44. This is one numerical
  identity, a hypothesis, not proof (see 5.4: moving the sync point did not move the shift).
- One stray store: `005FFEC0` was rewritten with `BFF92C17` inside the same invocation. The only producer of that value
  is the return-address store of `call BFF7B80F` at `BFF92C12`, i.e. a duplicate store 0x54 above its correct place.

### 3.5 Other shift sizes

Committed ESP errors after returns were seen with -4 (GetDC `ret 4` acting like `ret`), -8 (a `ret 8` not dropping
its 8 bytes; a callback dispatcher frame ending 8 low after being 8 high earlier) and +0x44 (above). One capture
showed an **odd shift of +0x1A3**: EIP 0 with ESP `0084FD37` (not 4-aligned) in KERNEL32's Win16 task thread; the frame
of the SetEvent/ResetEvent path was written 0x1A3 bytes above its correct place, from before a call through the final
`ret`. It is the only misaligned flat ESP in 703 captures, and the patch present in that run could not create a
non-multiple-of-4 ESP. So the wrong ESP is not always "correct ESP + a replayed multiple of 4". Single sample.

### 3.6 The KERNEL32 16<->32 stack switches

Windows 9x runs 16-bit USER.EXE/GDI.EXE code under 32-bit USER32/GDI32. KERNEL32 switches the thread between its flat
32-bit stack (`SS = 016F`, B = 1) and a 16-bit alias of the same memory (B = 0, only SP valid):

QT_Thunk / FT_Thunk, 32->16 (5 copies in 98 SE, 4 in 95):

```
8E D2        mov ss,dx          ; 16-bit stack alias selector (from TIB+7Ch)
8B E6        mov esp,esi        ; ESP 5000h..DFFFh
2B EB        sub ebp,ebx
8C E6        mov si,fs
66 CB        retf (16-bit)      ; into 16-bit code
```

QT_Thunk / FT_Thunk, 16->32 return (5 copies in 98 SE, 4 in 95):

```
8E D7        mov ss,di          ; back to 016F
8D 24 19     lea esp,[ecx+ebx]
33 FF        xor edi,edi
8E E6        mov fs,si
8E EF        mov gs,di
```

In 98 SE these are at QT_Thunk `BFF7283B` and FT_Thunk `BFF72909`/`BFF729E1`/`BFF72AD3`/`BFF72B75` (32->16), and
`BFF7287A`/`BFF72920`/`BFF72A20`/`BFF72AEA`/`BFF72BB4` (16->32). In Windows 95 (KERNEL32 4.00.1111) the same byte
sequences are at `BFF72932`/`BFF72A00`/`BFF72AD8`/`BFF72BCA` and `BFF72971`/`BFF72A17`/`BFF72B17`/`BFF72BE1`.

Six more switches with the same bytes in both versions: the 16->32 callback helper (`mov ss,esi ; mov esp,ecx` at
`BFF71984`, back with `lss sp,[esp]` at `BFF719D1`), and glue code at `BFF714DE` (`lss esp,[ebp]`), `BFF7177F`
(`mov ss,di ; mov esp,ebx`), `BFF714AC` and `BFF71737` (`mov ss,dx ; mov sp,si ; [sub ebp,ebx ;] retfw`). Two more
SS loads in the FPU exception path are not patched.

Why they matter:

- These are KERNEL32's places where ordinary code changes the stack segment and its size (B bit) together with ESP.
  Each is followed within a few instructions by stack operations (`retf`, pushes) on the other stack type. Other
  stack switches exist in KRNL386, in 16-bit code and in the VMM (for example its ring-3 return path); they are not
  patched.
- VM exits at these switches remove the crashes (section 5). Exits on only part of the QT_Thunk calls (every 16th
  call, USER32 stubs only, some GDI32 callers) did not protect.
- On a 16-bit stack Windows 9x only keeps SP valid; the upper ESP word can change across interrupts (an IRET to a
  B = 0 stack architecturally keeps the old upper word). Code after a switch to 16-bit must not trust ESP.

### 3.7 What the victims had in common before the fault

From LBR "last exception" records, the last guest exception before a corruption was usually one of:

- a VxD call through `int 30h` in the 16-bit stub segment `003B` (from KERNEL32's VxDCall at `BFF713DB`, from the
  KRNL386 idle-sleep stub, or from GDI 16-bit code),
- a trapped `sti` in 16-bit USER (`pushf ; pop dx ; pop cx ; test cx,200h ; je ; sti`, IOPL < CPL, emulated by the
  VMM).

The victim threads were message receivers that had slept inside such an `int 30h` and ran without any exception from
wake-up to the fault. VM-exit tracing showed that in 9 of 10 GetDC-class victim runs there was no VM exit at all in
the `leave ; ret` / victim window. So there was no L1-visible VM exit there: the corruption appears inside the guest's
instruction stream. Exits handled by L0 alone are not visible to this trace.

### 3.8 A related hardware hang (when hot code was patched at run time)

Early experiments rewrote KERNEL32's hot 16->32 entry (`BFF719A3`, `push dword fs:[0]`) at run time in memory, even
only relocating the original instruction to a cave. All 3 such runs hard-reset the host. The machine-check log after
reboot showed `MC5_STATUS 0xbea0000000000108` (bank 5 = execution unit, extended error code 0 = watchdog timeout: the
core stopped retiring instructions), with error addresses inside the Windows 98 VMM (`C000CA7A`, `C000983E`). Under
TCG the same patch ran correctly (4 x 300 s, about 20 million calls each).

This may be a second, more severe symptom of the same Zen 2 problem. That link is not proven (3 runs, all host
resets). Run-time patching was
stopped. ZENFIX9X patches the file on disk (no self-modifying code); 24 runs of file-patched images at the entry
glue, and all later rounds with on-disk patches (several hundred runs), caused no host reset.

### 3.9 Excluded causes

Each by measurement:

| Candidate | How excluded |
|---|---|
| Missing TLB flush in Windows 98 / patcher9x | TCG plugin checked 26.8 million page-table stores: 0 hazards |
| AMD op-cache erratum (CVE-2025-54518) | host chicken bit already set on all threads |
| Speculative store bypass | guest SPEC_CTRL.SSBD set: still crashed (nested: not provable that the setting reached the physical core) |
| Guest CPUID model | `-cpu pentium2` still faulted |
| Interrupt-boundary race in Windows | TCG one-instruction-per-block: clean |
| SMT | off in BIOS: still crashed (single trial) |
| Interrupt controller placement | split irqchip: still crashed |
| Overclock, memory timings, firmware | PBO/XMP off, new BIOS: 8/8 and 8/8 crashed |
| Windows/VMM segment-state bug | hidden state valid at the fault (3.2) |
| Self-modifying code | TCG plugin: only boot-time real-mode SMC, same with and without the workload |
| Stale 16-bit address-size decode of the push | not supported: canary 0/36 (section 5.3); weak test, the push site rarely faulted in that harness |

Not excluded by measurement: a single-hypervisor cause. Crashes were reported under VMware Workstation and non-nested
KVM on the same host, but these were not measured with the reproducer.

### 3.10 What does not reproduce it

Many long synthetic test runs on KVM with the stack engine on (several billion iterations in total; for example
1.4 billion iterations x 4 trials of a 16-bit alias SS switch plus ResetEvent's exact byte sequence) reproduced
nothing: the exact KERNEL32 entry/exit
byte sequences with SS 32->16->32 switches, random SS flips between pushes, far returns into real 16-bit code and back,
emulated cli/sti right before a far jump, VxD calls, real blocking and wake-ups between threads, a replica of the
whole 109-instruction path captured from TCG, self-modifying code with stack ops in flight, misaligned 16-bit pushes,
mispredicted `ret N`. Two processes ping-ponging with a full round trip gave 1 reproduction in 11 runs; 20 long
standalone runs on unmodified Windows gave 0. The real Explorer workload is the only reliable reproducer.

---

## 4. Why it happens: the current model

### What is proven

1. The crashes need the Zen 2 stack engine (3.1).
2. At the fault the hidden segment state and stack memory are correct, and the faults occur at instructions that
   cannot fault architecturally (3.2). That the CPU uses a wrong internal ESP is the interpretation.
3. Committed ESP errors of -4, -8, +0x44 (and once +0x1A3) exist after returns (3.3-3.5).
4. VM exits (`cpuid`) at the KERNEL32 16<->32 thunk switches remove the crashes (rounds 9, 37, 39; p < 1e-12 and
   p = 6e-34). Exits at QT_Thunk entry or epilogue also protected in small rounds, so the exact position is not shown
   to matter. In small rounds (4-8 runs), an equal busy-wait (1/8) and a `cpuid` on every 16th call (1/4, stopped
   early) did not help; these negative results are weak. The IRET barrier round (0/4 vs unpatched 0/3, stopped) was
   uninformative.
5. The +0x44 EIP-0 class appears between two adjacent instructions, with no L1-visible VM exit there in the one traced
   capture, and an explicit ESP write placed after the last explicit ESP use removes that class (5.4).

### The model (NOT proven)

The stack engine keeps a hidden ESP delta for push/pop/call/ret and syncs with the real ESP when an instruction uses
ESP explicitly. StackWarp showed that if this engine loses sync (there by toggling the MSR with stack operations in
flight), the delta is "frozen" and later released in one step, shifting ESP by up to about 640 bytes while the stores
commit.

The model for Windows 9x: a load of SS that changes the stack size (B bit) together with ESP, with stack operations
already decoded around it, leaves the engine with a delta that belongs to the other stack context. The delta is then
applied later, in another place or another thread, as a wrong ESP for one or more stack accesses. A VM exit at the
switch drains the pipeline and reloads RSP from the VMCB, so no stale delta survives. This matches AMD erratum 1468
"Stack Pointer May Be Corrupted" (Zen 2, "highly specific and detailed set of timing conditions", "no fix planned"),
but AMD's erratum text gives no mechanism and this link is not confirmed by AMD.

### What does not fit or is not proven

- **Exact trigger.** No instruction sequence alone reproduces it (3.10). The trigger needs Explorer and system-wide
  state (other threads, 16-bit USER/KRNL386 code, the shared 16-bit stack selector).
- **Why a VM exit helps.** Two explanations are open: (a) the world switch itself resets the stack engine; (b) every
  VM exit on this nested host runs return-predictor hygiene in L0 and L1 (RSB filling, SRSO Safe-RET, untrained
  return thunks). A plain in-guest RSB refill with real-code targets did not protect (2/8), but a speculation-trap RSB
  fill at QT_Thunk entry without any exit protected partly (6/8, then 4/8; pooled 10/16) and the same fill only for
  some callers gave 0/8. The RSB role is not established. Tracing every VM exit in L1 (a kprobe on every exit) also
  suppressed the crash (4/4 OK), so exit-path activity (or its timing) protects independently of placement.
- **Vector.** The ESP-relative pushes fault with #GP(0), although an SS limit violation is #SS on this CPU (shown with a
  test that reads beyond a 16-bit alias limit). A hypothesis that the push was decoded with a stale 16-bit address
  size (`push [si+24h]` via DS) was tested and not supported (weak test, section 5.3).
- **Mid-instruction EIPs** (`BFF72323`/`24`, `BFF9AF52`) mean the instruction pointer bookkeeping is also wrong at some
  faults, not only the stack pointer.
- **Shift size.** The +0x44 equals the distance to the last explicit ESP use, but moving the sync point did not produce
  a +0x4C shift; it removed the class. The +0x1A3 shift is not a multiple of 4.
- **Why Explorer is needed.** Explorer is required (shell killed: 4/4 clean), but which part of its activity matters
  is unknown. A stand-in shell that repaints taskbar-like buttons with the same APIs did not reproduce the effect, and
  exits on the paint-path callers alone did not protect.

---

## 5. What was tried

### 5.1 Overview

| Idea | Result |
|---|---|
| Serialising IRET before all 18 SS loads in KERNEL32 (the 16 switches of 3.6 plus the 2 FPU-path loads; no VM exit) | uninformative (0/4 vs unpatched 0/3, stopped) |
| `cpuid` (VM exit) at QT_Thunk's 32->16 switch | helped (rounds 4, 7: 21/24) |
| Busy-wait of the same length as the `cpuid` (same 14x slowdown, no exit) | did not help (1/8) |
| `cpuid` on every 16th QT_Thunk call | did not help (1/4, stopped early) |
| `cpuid` at QT_Thunk entry or at its epilogue | both helped (3/3, 3/3, stopped early) |
| Ring-3 RSB refill (32 x `call` to real code) at QT_Thunk entry | did not help (2/8) |
| Speculation-trap RSB fill at QT_Thunk entry | partial and inconsistent (6/8, 4/8) |
| Exit only on selected callers (GDI32, SelectObject, FT_Thunk, single call sites) | inconsistent at 8-12 runs per arm |
| `lfence`, relocation, balanced push/ret in QT_Thunk's epilogue | did not help |
| Explicit ESP sync after KERNEL32's partial SP writes | not distinguishable from relocation only |
| Single-site ESP sync on the ResetEvent path | removed the +0x44 class only; overall rate not improved |
| Moving the Set/ResetEvent pushes to a cave (canary for 16-bit decode) | 0 canary hits; decode model not supported (weak test) |
| Call-integrity checks around 7 calls | suppressed most crashes (13/16 vs 1/8) |
| GetDC epilogue moved to a cave | suppressed most crashes in rounds 28-31 (40/60 vs 8/36), not replicated in round 32 (6/12 vs 7/12); the remaining EIP-0 victims also occur unpatched |
| `cpuid` at all 10 QT/FT_Thunk switches | **worked** (8/8, 59/60) |
| `cpuid` at all 16 stack switches (ZENFIX9X format 2) | **worked** (180/180) |

Several patches that only relocate code or add checks (call-integrity, GetDC epilogue) lowered the crash rate. They
change timing and alignment of hot code. They are not fixes: their victims moved to other places.

### 5.2 Round results

"Unpatched" is an unmodified Windows 98 SE. "Control" in rounds 34-39 is an image with one ResetEvent epilogue moved to
a cave with a NOP in place of a sync (functionally the same as unpatched; its OK rate matches the unpatched rate).
Counts are OK runs / runs. Rounds marked "stopped" ended early and are provisional.

| Round | Arm | OK | Comparison |
|---|---|---|---|
| 3 | IRET serialising barrier before all 18 SS loads | 0/4 | unpatched 0/3, relocation-only 1/3 |
| QT epilogue series | `push [ebp-24h] ; ret` / relocation only / `lfence` | 1/4 / 0/4 / 0/8 | unpatched 2/8 (6 hung) |
| Partial-SP sync series | ESP sync after 4 partial SP writes | 10/16 | unpatched 4/16, relocation only 4/8 (p = 0.07, 0.67) |
| 4 | `cpuid` before QT_Thunk's 32->16 switch (pre) | 8/8 | unpatched 2/8 |
| 4 | `cpuid` after it, on the 16-bit side (post) | 7/8 | pre+post 15/16 vs 2/7: p = 0.003 |
| 7 | `cpuid` pre | 6/8 | equal delay 1/8, unpatched 3/8 |
| 4+7 | `cpuid` at QT_Thunk, pooled | 21/24 | vs unpatched 5/16 p = 0.0005; vs delay 1/8 p = 0.0003 |
| 8 (stopped) | `cpuid` on every 16th QT_Thunk call | 1/4 | unpatched 2/3 |
| 9 | `cpuid` at all 10 QT/FT_Thunk switches | 8/8 | unpatched 2/8 (p = 0.007); vs all 46 single-VM unpatched runs (13 OK) p = 0.0002 |
| 10 (stopped) | `cpuid` at QT_Thunk entry / at epilogue | 3/3 / 3/3 | unpatched 0/3 |
| 11 | ring-3 RSB refill at QT entry (no exit) | 2/8 | `cpuid` at entry 7/8, unpatched 2/8 (cpuid vs RSB p = 0.04) |
| 16 | exit only for non-USER32-stub QT callers | 7/8 | unpatched 0/8 (p = 0.001) |
| 16 | speculation-trap RSB fill at QT entry | 6/8 | p = 0.007 |
| 16 | `cpuid` at every QT entry | 5/8 | p = 0.03 |
| 16 | exit only for USER32-stub QT calls / trap fill at epilogue | 0/8 / 1/8 | |
| 17 | GDI32-only / KERNEL32-only / rest | 6/8 / 3/8 / 3/8 | unpatched 3/8 |
| 17 | trap fill for non-USER32 callers / for all (repeat) | 0/8 / 4/8 | |
| 18 | `cpuid` every QT call / GDI32-only | 10/12 / 9/12 | unpatched 4/12 |
| 19 | SelectObject stub only / other GDI32 | 7/12 / 0/12 | unpatched 3/12 |
| 20 | FT_Thunk switches only / one Explorer call site | 8/12 / 2/12 | unpatched 3/12 |
| 21 | Set/ResetEvent pushes in a cave, ESI = 016F / E000 / F000 | 4/12 / 5/12 / 5/12 | 0 canary hits |
| 23 | pushes relocated / relocated + counter | 6/10 / 3/10 | unpatched 3/10 |
| 24 | FT exit before 32->16 / after 16->32 / both | 6/10 / 4/10 / 5/10 | unpatched 1/10 |
| 25 | every FT_Thunk entry / DrawCaptionTempA only / ExtTextOutA only | 5/10 / 3/10 / 2/10 | unpatched 2/10 |
| 26 | FT exits except those two / all FT | 4/12 / 4/12 | unpatched 4/12 |
| 27 | call-integrity checks around 7 calls | 13/16 | unpatched 1/8 (p ~ 0.002) |
| 28-31 | GetDC epilogue moved to a cave | 40/60 | unpatched 8/36 |
| 32 | GetDC epilogue moved | 6/12 | unpatched 7/12 |
| 33 | unpatched, traced | 8/24 | |
| 34 | ESP sync in a cave at `BFF7B796` | 19/60, 0 EIP-0 | control 27/60, 6 EIP-0 (p = 0.014 for EIP-0) |
| 35 (4 VMs) | sync at three positions (delta 0x40 / 0x3C / 0x4C at `BFF92C1E`) | 15/40, 9/40, 12/40; 0 EIP-0 each | control 11/40, 1 EIP-0: inconclusive |
| 36 (4 VMs) | ESP sync right after `BFF7B510` | 15/60, 0 ResetEvent-frame captures | control 16/60, 5 ResetEvent-frame captures (4 EIP-0 at +0x44, 1 at `BFF7B817`) (p ~ 0.03) |
| 37 (4 VMs) | `cpuid` at all 10 QT/FT_Thunk switches | **59/60** | control 20/60 (p < 1e-12) |
| 38 (4 VMs) | ZENFIX9X format 1 installed by the tool (10 sites) | **58/60** | control 20/60 |
| 39 (4 VMs) | ZENFIX9X format 2 (16 sites) | **180/180** | control 17/60 (p = 6e-34) |

Pooled over rounds 4-20: `cpuid` on every QT_Thunk call 57/66; unpatched 27/95.

Caveat: single-site arms with 8-12 runs have low statistical power. Only the
broad arms (`cpuid` at every QT call, all 10 switches, all 16 switches) and the stack-engine MSR test are strong
results. Host conditions changed rates between days; only interleaved arms in the same round compare.

### 5.3 The 16-bit decode hypothesis (not supported)

The bytes `ff 74 24 14` decoded with 16-bit address size are `push [si+24h]` via DS. At the fault ESI held `016F`,
and DS:0193 is below the expand-down limit, which would give exactly a #GP(0). Round 21 moved the three
Set/Pulse/ResetEvent push sequences to caves that first set ESI to `016F`, `E000` or `F000`. With E000/F000 a 16-bit
decoded push would succeed with a wrong value and a canary would catch it. 36 runs, 0 canary hits, 0 faults at the
cave pushes, crash rate unchanged. Rejected by its pre-registered rule.

Caveats: the first version of the fault logger kept only the last 1024 entries, so "0 faults at the cave pushes" only
means "none in the last 1024 entries". The canary counters were in memory and are not affected. Round 23, with a log
that keeps the first faults, then found that the Set/ResetEvent push site was not a regular victim in this harness at
all (0/6 unpatched runs), so the canary had little chance to fire. The test is weak: the decode model is not supported,
rather than firmly excluded.

### 5.4 Single-site ESP sync

An explicit ESP write (`lea esp,[esp+0]`) placed on the ResetEvent path after the last explicit ESP use
(`BFF7B796` in round 34, right after `BFF7B510` in round 36) removed every +0x44 EIP-0 capture (0/60 vs 6/60; 0/60 vs
4/60), and did **not** turn it into a +0x4C shift. The other victim classes (GetDC, SetEvent/ResetEvent push, COMCTL32
movsd) stayed and the OK rate did not improve (round 34: 19/60 vs 27/60, lower but not significant; round 36: 15/60 vs
16/60). The corrupting state is cleared by a sync
before it strikes, but a local patch only moves the crash elsewhere. A fix has to be general.

---

## 6. The fix and its results

ZENFIX9X patches KERNEL32.DLL on disk, once, with a backup. It finds the 16<->32 stack switches by byte signature (3.6),
moves each switch into a cave in the zero slack at the end of a code section, and adds a `cpuid` (which always causes
a VM exit under hardware virtualisation) on the side of the switch where the stack is flat 32-bit. EAX..EDX are saved
and restored with plain `mov` below ESP (no push/pop). The original site becomes `jmp cave` plus `int3` filler. No
direct branch in the 98 SE or the 95 KERNEL32.DLL targets a replaced byte (checked over about 25,700 branches in 98 SE and 21,800 in 95).

- Format 1: the 10 QT_Thunk/FT_Thunk switches of 98 SE (8 in 95).
- Format 2: plus the 6 other switches (callback helper and glue): 16 sites in 98 SE. Windows 95 has less slack: its
  required 8 sites plus the callback entry (9 sites) fit.

The tool only runs on an AMD family 17h CPU with the hypervisor bit set (unless forced) and refuses Windows ME
(untested). Details: [HOW-IT-WORKS.md](HOW-IT-WORKS.md).

### Results (Windows 98 SE, THUNKTST 45 cb 28 with Explorer and window polling, nested KVM on a Ryzen 9 3900XT)

| Image | OK | Faults captured | Control in the same round |
|---|---|---|---|
| Hand-built image, `cpuid` at all 10 switches (round 9) | 8/8 | 0 | 2/8 |
| Same (round 37) | 59/60 | 1 (callback helper `BFF719BC`, not covered by format 1) | 20/60 |
| ZENFIX9X format 1, installed by the tool (round 38) | 58/60 | 1 BSOD, 1 hang (one SetEvent `BFF92B9E` push) | 20/60 |
| ZENFIX9X format 2, 16 sites (round 39) | **180/180** | 0 | 17/60 (p = 6e-34) |

Format 1 had 3 failures in 120 runs (rounds 37 and 38); one of them was inside the callback helper that format 2
covers. Format 2 0/180 vs format 1 3/120: one-sided p = 0.063, so the improvement of format 2 over format 1 is
consistent but not proven by itself.

Cost: in this nested setup a `cpuid` VM exit costs about 8 µs, which made a thunked GDI call about 14x slower in a
tight loop. The effect on normal desktop use was not measured. On a non-nested host the exit is expected
to be much cheaper; not measured.

### Windows 95 OSR2.5

Same reproducer and settings (256 MB, 4 VMs in parallel, one fresh overlay per run), no probes inside the guest.
The patch fits 9 of the 14 switches there (the 8 `QT_Thunk`/`FT_Thunk` switches and the callback entry).

| KERNEL32 | clean runs |
|---|---|
| ZENFIX9X format 2, 9 switches, installed by the tool | **60/60** |
| unpatched, same round, interleaved | 20/59 (39 Explorer fault dialogs; 1 further VM did not boot and is not counted) |

Fisher one-sided p = 7e-17. Every unpatched failure was the same: Explorer page fault in `COMCTL32.DLL` at
`0137:BFEDB845` or `BFEDB848` with a wrong `EDI` (0 or a code address) and `ESP` 0066FA8C. Without probes it is not
shown that the mechanism is identical to 98 SE, but the crash appears in the same kind of place (Explorer, COMCTL32,
next to 16-bit thunk calls) and the same patch removes it.

---

## 7. Open questions and what testers should report

### Open questions

- The exact micro-architectural trigger. Which instruction sequence, in which state, makes the stack engine lose sync.
- Whether the VM exit helps because of the world switch itself or because of the hosts' return-predictor hygiene on
  every exit (4).
- Why the vector is #GP and not #SS, and why some faults report EIPs inside an instruction.
- Whether this is AMD erratum 1468 or a different, undocumented erratum.
- Whether bare-metal Windows 9x on Zen 2 is affected. Without a hypervisor, `cpuid` does not cause a VM exit and the
  patch probably does nothing there.
- Whether other Zen generations are affected. The stack-engine MSR exists on Zen 1 to Zen 5 according to StackWarp.
- Whether the residual paths not patched (two FPU-exception SS loads, 16-bit code outside KERNEL32, the VMM) can still
  trigger it.

### Needed tests

Everything above was measured on **one CPU model, AMD Ryzen 9 3900XT, under nested KVM only**. Please test on:

- other Zen 2 CPUs: Ryzen 5 3600, Ryzen 7 3700X, Ryzen 9 3950X, Ryzen 4000-series APUs, EPYC Rome, and others;
- other Zen generations: Zen/Zen+ (Ryzen 1000/2000), Zen 3 (Ryzen 5000), Zen 4 (Ryzen 7000), Zen 5 (Ryzen 9000);
- non-nested KVM/QEMU, VMware Workstation/Player, VirtualBox, Hyper-V;
- Intel hosts as a negative control (no crash expected).

### What to report

1. CPU model (exact name), CPU family/model/stepping, microcode version.
2. Host OS and hypervisor with version; nested or not; number of vCPUs.
3. Guest: Windows 95 / 98 / 98 SE, version of KERNEL32.DLL, other system patches (patcher9x, etc.).
4. Unpatched: run `THUNKTST 45 cb 28` with Explorer running, several times (10 or more if possible). Count runs that
   finish cleanly vs blue screens, fault dialogs and hangs. Note fault addresses from dialogs and blue screens.
5. Patched with ZENFIX9X: the same number of runs, same counts. Include the output of `ZENFIX9X /STATUS`.
6. Whether normal use (Explorer browsing, taskbar) crashed before and after the patch.
7. If you can change host MSRs: the result with the stack engine disabled (MSR `C001_1029` bit 19 = 1 on every CPU,
   SMT siblings included) on an unpatched guest. This tells whether your crash is the same bug.

A small number of runs cannot show a difference: in our setup an unpatched guest passed about 25-33 % of runs, so
10 runs per side are the useful minimum.
