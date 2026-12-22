# ZENFIX9X

A one-time patch of the local `KERNEL32.DLL` of **Windows 95 and Windows 98** guests that crash at random in a virtual
machine on an **AMD Zen 2** host.

> **Test status:** tested only on an **AMD Ryzen 9 3900XT** (Zen 2) host, with Windows 98 SE and Windows 95 OSR2.5
> guests in QEMU/KVM running nested (KVM inside a KVM virtual machine). It still needs testing on other Zen 2 CPUs
> (Ryzen 3000 desktop, Ryzen 4000/5000 APUs with Zen 2 cores, EPYC Rome, Threadripper 3000), on other Zen generations
> (Zen, Zen+, Zen 3, Zen 4, Zen 5), without nesting, and under VMware, VirtualBox and Hyper-V. Reports are welcome; see
> [docs/TESTING.md](docs/TESTING.md).

## Reports from other users

The same symptoms are reported in the [patcher9x](https://github.com/JHRobotics/patcher9x) issue tracker on other
AMD CPUs: Zen 2 (Ryzen 5 Pro 4650G, Ryzen 7 4800H, Ryzen 5 4600G; issues 18, 19, 38) and **Zen 4** (Ryzen 5 7600
with Windows 95, only with SMT on; issue 26). One reporter saw no problem on Zen/Zen+ (2200G, 2400G) and Zen 3 (5600G,
5700G); another reports app crashes on a Zen+ 2400G under VMware (issue 21). ZENFIX9X was not tested on any of these.

## The problem

On a Zen 2 host, Windows 95/98 guests crash at random: fault dialogs at impossible addresses (Explorer in `COMCTL32`,
`KERNEL32`), jumps to address 0, blue screens and hangs. Captures show the stack pointer moved by amounts that no
instruction in the program could produce. All of it happens around the places where `KERNEL32.DLL` switches between a
16-bit and a 32-bit stack (`QT_Thunk`, `FT_Thunk`, the 16→32 callback helper and the other 16↔32 glue).

The cause is in the CPU, not in Windows: the crashes disappear completely when the host's **stack engine** (the part of
the CPU that tracks `ESP` changes from push/pop/call/ret) is switched off through a model-specific register. Inside
the guest, a VM exit placed right at every stack switch also makes them disappear. Serialising instructions without an
exit, delays of the same length, and refilling the return-stack predictor do not.

The full investigation, the exact crashing instructions and all experiments are in
[docs/INVESTIGATION.md](docs/INVESTIGATION.md).

## Results

Crash reproducer `THUNKTST 45 cb 28`, Windows 98 SE, 4 VMs in parallel, one fresh VM per run:

| KERNEL32 | clean runs | unpatched in the same round |
|---|---|---|
| unpatched | 59/188 over four rounds | |
| `cpuid` at the 10 QT_Thunk/FT_Thunk switches | 8/8, 59/60 | 2/8, 20/60 |
| ZENFIX9X format 1 (10 switches), installed by the tool | 58/60 | 20/60 |
| **ZENFIX9X format 2 (all 16 switches), installed by the tool** | **180/180** | 17/60 |

Windows 95 OSR2.5: 96 of 96 clean with all 14 switches patched, see [Windows 95](#windows-95) below.

## What the patch does

Every 16↔32 bit stack switch in `KERNEL32.DLL` is found by its byte pattern and moved into the unused zero bytes at
the end of a code section, with a `cpuid` instruction next to it (registers saved and restored with plain `mov`, no
stack operations). `cpuid` makes the hypervisor take a VM exit, and the world switch clears the state that corrupts
`ESP`. Details: [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md).

It works like patcher9x: it changes your own copy of the file once, keeps the original as a backup, and adds nothing
that loads at boot, so it costs no memory. No Microsoft file is shipped. Each stack switch costs one extra VM exit
(a few microseconds).

| Windows | switches patched |
|---|---|
| 98 SE (4.10.2222) | 16 of 16 |
| 95 OSR2.5 | 14 of 14 (compact layout, format 3; version 1.0 patched 9) |
| 98 first edition, 95 RTM/OSR1/OSR2 | untested; patched if the byte patterns match |
| ME | refused for now (untested; System File Protection restores `KERNEL32.DLL`) |

## Use

Download from the [releases](../../releases):

* **`ZENFIX9X.ISO`**: attach it to the VM as a CD and double-click `INSTALL.BAT` on it, then restart Windows.
  `STATUS.BAT` and `UNDO.BAT` do the other two jobs. The CD has no autorun.
* or `ZENFIX9X.EXE` alone: copy it into the guest and run it from an MS-DOS prompt.

Options:

```
ZENFIX9X            check the CPU, write the patched copy, replace KERNEL32.DLL at the next restart
                   (a copy patched by an older ZENFIX9X is updated: the backup is patched again)
ZENFIX9X /STATUS    show whether KERNEL32.DLL is patched and what the CPU check says
ZENFIX9X /UNDO      put the original back at the next restart
ZENFIX9X /FORCE     patch without the AMD Zen (family 17h or newer) / virtual machine check
ZENFIX9X /FILE in out   patch a copy of a KERNEL32.DLL (nothing is replaced)
```

Then restart Windows. The patched copy is `SYSTEM\KERNEL32.Z2N`, the backup `SYSTEM\KERNEL32.Z2B`; `WININIT.INI`
swaps the file before Windows starts.

The CPU check patches when the CPU reports AMD family 17h or newer (Zen, Zen+, Zen 2, Zen 3, Zen 4, Zen 5) and a
hypervisor. On Zen generations that do not show the crash the patch only costs the extra VM exits. On Intel and older
AMD CPUs use `/FORCE` to test it. `/FORCE` never patches a CPU without the `cpuid` instruction (386, early
486), which would crash on the patched code. Do not use it on real hardware: it only adds cost there.

Keep a backup of the VM disk before patching.

## Compatibility

* **KernelEx 4.x installer.** KernelEx's setup (install, upgrade and uninstall) renames `WINDOWS\SYSBCKUP\KERNEL32.DLL`
  over `SYSTEM\KERNEL32.DLL` when that file exists (to undo the old KernelEx 4.0 file patch). ZENFIX9X never writes
  that file, and clean Windows 95 OSR2.5 and 98 SE installs do not have it, but if your system does, installing or
  removing KernelEx puts an unpatched `KERNEL32.DLL` back. Run `ZENFIX9X /STATUS` after installing or removing
  KernelEx and patch again if needed (the backup `KERNEL32.Z2B` is kept and stays the original).
* **Other KERNEL32 patchers.** Programs that patch `KERNEL32.DLL` in memory by searching for byte patterns still find
  their code unless they look for the 16 stack switches listed in [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md).
  The KernelEx-95 VxD's patch locations do not overlap ZENFIX9X's sites or caves. With KernelEx 4.5.2 + KernelEx-NG on
  Windows 98 SE, the patched system passed KernelEx-NG's full self-test (863 checks, 0 failed) and ran VLC,
  Office and a game without a crash; with KernelEx-95 on Windows 95 OSR2 (KVM) all
  12 of its KERNEL32 patterns were still found, 7 KernelEx-95 reinstalls with restarts ran without a crash (6 of 7
  crashed before patching), and the patch stayed in place.

## Windows 95

Windows 95 OSR2.5 shows the same kind of crash: in every unpatched failure Explorer page-faults in `COMCTL32.DLL`
(`BFEDB845`/`BFEDB848`, wrong `EDI`). Same reproducer, 60 s per run, 4 VMs in parallel:

| KERNEL32 | clean runs |
|---|---|
| **ZENFIX9X format 2 (9 of 14 switches), installed by the tool** | **60/60** |
| unpatched, same round | 20/59 (1 VM that did not boot not counted) |

On that plain Windows 95 the 9 switches of version 1.0 were enough. On a Windows 95 with Microsoft's updates (Internet
Explorer 5.5, DCOM, DirectX) and KernelEx-95 they were not. There, format 3 with all 14 switches, 5 VMs in parallel:

| test | format 2 (9 of 14) | format 3 (14 of 14) |
|---|---|---|
| `THUNKTST 45 cb 28`, 60 s, clean runs | 22/36 | **96/96** |
| ArtWeaver 0.5.7 silent setup, clean runs | 56/63 | **100/100** |
| Sumatra PDF 1.1 and SISContents starts, runs without a crash | 112/120 | **90/90** |

Three THUNKTST runs of format 3 made before the final version of the test script are not in the table: two were clean, one
was noted as "no taskbar" without details; it did not come back in the 96 runs with full logging. A format 2 install that left
switches out is upgraded by running the new `ZENFIX9X.EXE` over it.

## Building

`build.sh` builds into `build/`, with i686-w64-mingw32-gcc (mingw-w64) and a host gcc; `mkiso.sh` then makes
`build/ZENFIX9X.ISO` (genisoimage) from it and the files in `iso/`:

* `ZENFIX9X.EXE`: the patcher (i586, no SSE/MMX, imports only KERNEL32, PE subsystem 4.0, so it runs on a bare
  Windows 95).
* `THUNKTST.EXE`: the crash reproducer used for every test.
* `z2hosttest`: runs the same patch code on a `KERNEL32.DLL` copy on the build machine and prints the plan.

## Repository

| path | contents |
|---|---|
| `src/z2core.c` | the patch logic (signatures, caves, PE handling); portable C, no OS calls |
| `src/zenfix9x.c` | the Windows program (CPU check, backup, `WININIT.INI`, options) |
| `src/hosttest.c` | build-machine test driver |
| `test/thunktst.c` | the reproducer |
| `iso/` | the batch files and README of the install CD |
| `docs/` | investigation, how the patch works, how to test |

## License

MIT, see [LICENSE](LICENSE). Windows and its files are Microsoft's; this project only patches the copy you own.
