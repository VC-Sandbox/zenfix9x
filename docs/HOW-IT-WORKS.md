# How the patch works

## Where the stack switches are

Windows 95/98 run 16-bit and 32-bit code side by side. When 32-bit code calls 16-bit `USER`/`GDI` (and back),
`KERNEL32.DLL` switches the stack: it loads `SS` with a 16-bit or a flat 32-bit selector and loads `ESP` (or `SP`)
right after it. These are the points around which every captured corruption happened. On a 16-bit stack only `SP` is
valid; the high word of `ESP` is not kept by Windows (an interrupt that returns to a 16-bit stack segment can change it).

Windows 98 SE `KERNEL32.DLL` (4.10.2222, base `BFF70000`) has 18 loads of `SS`. ZENFIX9X patches the 16 that switch
between 16-bit and 32-bit stacks:

| address (98 SE) | instructions | direction | `cpuid` placed | role |
|---|---|---|---|---|
| BFF7283B, BFF72909, BFF729E1, BFF72AD3, BFF72B75 | `mov ss,dx ; mov esp,esi ; sub ebp,ebx` | 32→16 | before | `QT_Thunk` / `FT_Thunk` call into 16-bit code (required) |
| BFF7287A, BFF72920, BFF72A20, BFF72AEA, BFF72BB4 | `mov ss,di ; lea esp,[ecx+ebx]` | 16→32 | after | return from 16-bit code (required) |
| BFF71984 | `mov ss,esi ; mov esp,ecx ; movzx ecx,word ptr fs:[1Eh]` | 16→32 | after the switch | callback helper: 16-bit code calls a 32-bit window procedure |
| BFF719D1 | `lss sp,[esp]` | 32→16 | before | callback helper: back to the 16-bit stack |
| BFF714DE | `movzx ecx,cx ; lss esp,[ebp]` | 16→32 | after | 16→32 entry glue (the `movzx` is moved too because a `jmp` at BFF7140F lands on the instruction after the `lss`) |
| BFF7177F | `mov ss,di ; mov esp,ebx` | 16→32 | after | 16→32 entry glue |
| BFF714AC | `mov ss,dx ; mov sp,si ; retf` | 32→16 | before | return to 16-bit code |
| BFF71737 | `mov ss,dx ; mov sp,si ; sub ebp,ebx ; retf` | 32→16 | before | return to 16-bit code |

Not patched: `lss esp,[esp]` at BFFACB3D and `pop ss` at BFFB079C, both in the floating-point exception handler. Their
stack type is not known for certain, and normal programs almost never get there.

Windows 95 OSR2.5 has the same byte sequences (4 + 4 `QT_Thunk`/`FT_Thunk` switches and the same 6 others) at other
addresses. Its file has only 452 free bytes in its code sections. The layout below holds 9 of the 14 switches there
(format 2); the compact layout (format 3) holds all 14.

## The cave

Each site is replaced by `jmp cave` followed by `int3` filler for the rest of the moved bytes. The cave holds:

```
32->16 ("before"):  mov [esp-4],eax ; mov [esp-8],ebx ; mov [esp-12],ecx ; mov [esp-16],edx
                    cpuid
                    mov eax,[esp-4] ; mov ebx,[esp-8] ; mov ecx,[esp-12] ; mov edx,[esp-16]
                    <the moved switch instructions>
                    jmp back                    (no jmp when the moved code ends in retf)

16->32 ("after"):   <the moved switch instructions>
                    save eax..edx below ESP ; cpuid ; restore
                    <any moved instructions after the switch>
                    jmp back
```

The rules behind this layout:

* **`cpuid` on the flat side.** Before a 32→16 switch and after a 16→32 switch the stack is the flat 32-bit one, so
  `[esp-4..-16]` is valid memory. After a switch to a 16-bit stack the high word of `ESP` is unreliable, so nothing may
  be stored relative to `ESP` there.
* **No stack operations.** The registers are saved with `mov`, not `push`/`pop`, so the stub adds no push/pop/call/ret
  next to the switch (those are what the stack engine tracks).
* **The `mov ss` / `mov esp` pair stays together.** A `mov ss` blocks interrupts for one instruction so that the
  following `mov esp` is atomic with it; the cave never puts anything between them.
* **No branch lands inside the replaced bytes.** Every direct branch in the file was checked (98 SE: 25,709, 95:
  21,835); this is why the BFF714DE site starts one instruction early.

`cpuid` is used because it is an unprivileged instruction that hypervisors intercept (on Intel VT-x it always exits;
KVM on AMD intercepts it too). A VM exit is a full world switch. That clears the corrupting state; serialising instructions that do not
exit (such as `iret`) were tested and do not.

### The compact layout (format 3)

Used only when the layout above would leave switches out; a file where everything fits is patched as before, byte for
byte. It saves space where identical code exists more than once or a register is known to be free:

* the `QT_Thunk`/`FT_Thunk` calls (32→16) end in the same far return, so they share one cave that includes it;
* two of the glue switches end in the same `mov ss,dx ; mov sp,si ; retf` and share one cave;
* after a `QT_Thunk` return EDI is free to hold EAX over the `cpuid`, and the callback helper does not need ECX, so those
  saves are shorter or left out;
* the largest caves are placed first.

The rules above hold for it unchanged.

## The file changes

* The cave code goes into the zero bytes between the end of a code section's data (`VirtualSize`) and the end of its
  raw data in the file. The section's `VirtualSize` is raised to cover it. Sections named `_INIT` (discarded after
  start-up) are not used. Caves are 16-byte aligned, or packed when alignment would leave a switch out.
* A 9-byte marker `KEXZ2FIX` + format number (2, or 3 for the compact layout) is written into the same space. Format 1 (the first version,
  10 switches) has no format byte; running the new tool over a format-1 install, or over a
  format-2 one that left switches out, patches the kept original again.
* Nothing else changes; the file keeps its size. The PE checksum is not updated; Windows 95 and 98 SE start with the patched file
  regardless (tested).
* The required `QT_Thunk`/`FT_Thunk` signatures must be found in equal numbers (1 to 8 each), and each optional one at
  most once, or the tool refuses to change anything ("unknown KERNEL32 version").

## Installing

`KERNEL32.DLL` is in use while Windows runs, so the tool writes the patched copy to `SYSTEM\KERNEL32.Z2N`, copies the
original to `SYSTEM\KERNEL32.Z2B` (only if no backup exists yet), and adds a `[rename]` line to `WININIT.INI` (short
file names). `WININIT.EXE` replaces the file at the next start before Windows loads it. `/UNDO` copies the backup to
`KERNEL32.Z2U` and renames that over `KERNEL32.DLL` the same way, keeping the backup.

## Cost

One VM exit per stack switch: a few microseconds under nested KVM, less on a plain host. Thunk-heavy 16-bit `USER`/
`GDI` calls get slower inside a VM (with `cpuid` at `QT_Thunk` only, a tight `GetDC` loop ran about 14 times slower in the
nested test setup). The effect on everyday use has not been measured. On real hardware the patch is pointless and only costs time (`cpuid`
is slow there too).
