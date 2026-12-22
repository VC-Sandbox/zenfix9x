# Testing on other CPUs

ZENFIX9X has only been tested on an **AMD Ryzen 9 3900XT** host (Zen 2), with QEMU/KVM running nested. Help is needed
to find out:

1. whether **other Zen 2 CPUs** show the crash (Ryzen 3000 desktop, Ryzen 4000/5000 APUs with Zen 2 cores such as
   the 4700U or 5700U, Threadripper 3000, EPYC Rome);
2. whether **other Zen generations** show it (Zen and Zen+: Ryzen 1000/2000; Zen 3: Ryzen 5000; Zen 4: Ryzen 7000,
   reported affected in patcher9x issue 26; Zen 5: Ryzen 9000), and whether Intel CPUs are free of it;
3. whether it happens **without nesting** (KVM directly on the host) and under **VMware, VirtualBox and Hyper-V**;
4. whether ZENFIX9X removes it there.

## What you need

* A Windows 98 SE (preferred) or Windows 95 virtual machine, with a snapshot or a copy of its disk.
* `THUNKTST.EXE` and `ZENFIX9X.EXE` from the release (or built with `build.sh`).

## Procedure

1. Boot the VM from the clean snapshot, wait until the desktop is idle.
2. Copy `THUNKTST.EXE` to `C:\` and run from an MS-DOS prompt or Start > Run:

   ```
   C:\THUNKTST.EXE 45 cb 28
   ```

   It calls `USER32`/`GDI32` functions through the 16-bit thunks in several threads for four phases of 45 seconds
   (with window-procedure callbacks from inside the 16-bit calls, `cb`, function set `28`) and opens a small window
   "THUNKTST - leave me alone". Do not touch the VM while it runs. The log is `C:\THUNKTST.LOG`.
3. After **60 seconds** note the result:
   * **OK**: no error dialog, no blue screen, the taskbar is still there and the VM responds;
   * **FAULTDLG**: a "This program has performed an illegal operation" dialog (Explorer, THUNKTST or another program;
     press *Details* and note the module and addresses);
   * **BSOD**: a blue screen;
   * **HUNG**: the VM no longer responds, or the taskbar is gone.
4. Restore the snapshot and repeat. **At least 20 runs** are needed for a usable number (on the 3900XT about two
   thirds of unpatched runs failed).
5. Patch: copy `ZENFIX9X.EXE` to `C:\`, run `C:\ZENFIX9X.EXE` (on Intel or pre-Zen AMD use `ZENFIX9X /FORCE`),
   restart Windows, check `ZENFIX9X /STATUS` says "patched (format 2)" (98 SE) or "(format 3)" (95), and make a new snapshot.
6. Repeat steps 1-4 from the patched snapshot, again at least 20 times.

Restoring a snapshot (instead of only rebooting) keeps every run identical.

## What to report

Open an issue with:

| item | example |
|---|---|
| host CPU (exact model) | AMD Ryzen 9 3900XT |
| host OS and hypervisor with versions | Linux 6.12, QEMU 9.x with KVM |
| nested or not | nested (KVM inside a KVM VM) |
| guest CPU model given to the VM | QEMU `-cpu max` |
| guest | Windows 98 SE 4.10.2222 |
| unpatched results | 7 OK, 9 FAULTDLG, 3 BSOD, 1 HUNG of 20 |
| patched results | 20 OK of 20 |
| `ZENFIX9X /STATUS` output | |
| fault dialog details (module, EIP, ESP) of a few failures | `EXPLORER caused an invalid page fault in module COMCTL32.DLL at 0137:bfe92752` |

A result of "no crashes unpatched" is just as useful: it tells which CPUs and hypervisors are not affected.

## Settings used for the published results

* Host: AMD Ryzen 9 3900XT, Linux, QEMU with KVM, nested (the KVM host itself was a KVM guest).
* VM: `qemu-system-i386 -machine pc -accel kvm -cpu max -smp 1 -m 1536` (Windows 98 SE) or `-m 256` (Windows 95),
  IDE disk with DMA, one fresh copy-on-write overlay of the same clean disk per run.
* Four VMs in parallel; `THUNKTST 45 cb 28`, verdict after 60 seconds, checked by screenshots and window lists through
  an in-guest agent.
