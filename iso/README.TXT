ZENFIX9X 1.1 - KERNEL32 stack-switch patch for Windows 95/98 in VMs on AMD Zen hosts
https://github.com/VC-Sandbox/zenfix9x

Fixes random crashes (Explorer fault dialogs, EIP 0, blue screens, hangs) of Windows 95/98 guests on AMD Zen 2
hosts. TESTED ONLY ON AN AMD RYZEN 9 3900XT (nested QEMU/KVM). Needs testing on other Zen 2 CPUs and on other Zen
generations (crashes are also reported on Zen 4).

Keep a backup of the VM disk before patching.

Install:  double-click INSTALL.BAT on this CD (or run ZENFIX9X.EXE from an MS-DOS prompt), then restart Windows.
Check:    STATUS.BAT  (ZENFIX9X /STATUS)
Remove:   UNDO.BAT    (ZENFIX9X /UNDO), then restart Windows.

  ZENFIX9X            check the CPU, write the patched copy, replace KERNEL32.DLL at the next restart
  ZENFIX9X /STATUS    show whether KERNEL32.DLL is patched
  ZENFIX9X /UNDO      put the original back at the next restart (backup: SYSTEM\KERNEL32.Z2B)
  ZENFIX9X /FORCE     patch without the AMD Zen / virtual machine check
  ZENFIX9X /FILE in out   patch a copy of a KERNEL32.DLL

New in 1.1: on Windows 95 OSR2.5 all 14 stack switches are patched (1.0: 9). If you used 1.0 on Windows 95,
run INSTALL.BAT again and restart. On Windows 98 SE nothing changes.

THUNKTST.EXE is the crash reproducer: THUNKTST 45 cb 28 (see docs/TESTING.md in the repository).
Windows ME is refused (untested). Do not use on real hardware.
