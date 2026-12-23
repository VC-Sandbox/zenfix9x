/*
 * ZENFIX9X - one-time on-disk patch of the local KERNEL32.DLL of Windows 95/98 against the AMD Zen 2 + virtual machine
 * stack corruption (see z2core.c). Like patcher9x it changes the user's own file and keeps the original as a backup;
 * nothing is loaded at boot and no RAM is used at run time. No Microsoft file is shipped.
 *
 *   ZENFIX9X            check the CPU, write SYSTEM\KERNEL32.Z2N + backup KERNEL32.Z2B, replace at next boot (WININIT.INI)
 *   ZENFIX9X /FORCE     the same without the CPU check
 *   ZENFIX9X /STATUS    report the state of the installed KERNEL32.DLL
 *   ZENFIX9X /UNDO      put the backup back at next boot
 *   ZENFIX9X /FILE IN OUT  patch a copy offline (no CPU check, nothing replaced)
 *
 * The patch adds a cpuid instruction at each 16<->32 bit stack switch. It is only meant for Windows running in a VM on
 * an AMD Zen-family host (family 17h or newer), which is what the default check enforces. CPUs without cpuid (386, early 486) would
 * fault on it, so the check also refuses those even with /FORCE.
 * Built with -nostdlib: imports only KERNEL32 so that it runs on a bare Windows 95.
 */
#include <windows.h>
#include "z2core.h"

void *memcpy(void *d, const void *s, unsigned n) { char *a = d; const char *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, unsigned n) { char *a = d; while (n--) *a++ = (char)c; return d; }
int memcmp(const void *x, const void *y, unsigned n)
{ const unsigned char *a = x, *b = y; for (; n; n--, a++, b++) if (*a != *b) return *a - *b; return 0; }

static HANDLE out;
static void say(const char *s) { DWORD w; WriteFile(out, s, lstrlenA(s), &w, 0); }
static void sayhex(unsigned long v) { char t[9]; int i; for (i = 7; i >= 0; i--, v >>= 4) t[i] = "0123456789ABCDEF"[v & 15]; t[8] = 0; say(t); }
static void saynum(unsigned long v) { char t[12]; int i = 11; t[i] = 0; do t[--i] = (char)('0' + v % 10); while (v /= 10); say(t + i); }

static int has_cpuid(void)
{
    unsigned long a, b;
    __asm__ volatile("pushfl; popl %0; movl %0,%1; xorl $0x200000,%0; pushl %0; popfl; pushfl; popl %0; pushl %1; popfl"
                     : "=&r"(a), "=&r"(b));
    return ((a ^ b) & 0x200000) != 0;
}
static void cpuid(unsigned long leaf, unsigned long r[4])
{
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}

/* 0 = AMD Zen (family 17h: Zen, Zen+, Zen 2) or newer (19h Zen 3/4, 1Ah Zen 5, ...) in a VM, else a reason.
   Crashes are reported on Zen 2 and Zen 4 (patcher9x issues 18, 19, 26, 38); the patch is harmless on the others. */
static const char *cpu_check(void)
{
    unsigned long r[4], fam; static char vend[13];
    if (!has_cpuid()) return "this CPU has no CPUID instruction; the patch would crash it";
    cpuid(0, r);
    memcpy(vend, &r[1], 4); memcpy(vend + 4, &r[3], 4); memcpy(vend + 8, &r[2], 4); vend[12] = 0;
    if (lstrcmpA(vend, "AuthenticAMD")) return "the CPU is not an AMD CPU";
    cpuid(1, r);
    fam = ((r[0] >> 8) & 15) + (((r[0] >> 8) & 15) == 15 ? (r[0] >> 20) & 255 : 0);
    if (fam < 0x17) return "the CPU is older than AMD Zen (family 17h)";
    if (!(r[2] & 0x80000000ul)) return "Windows is not running in a virtual machine";
    return 0;
}

static unsigned char *load(const char *p, DWORD *n)
{
    HANDLE h = CreateFileA(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    unsigned char *b; DWORD r;
    if (h == INVALID_HANDLE_VALUE) return 0;
    *n = GetFileSize(h, 0);
    b = HeapAlloc(GetProcessHeap(), 0, *n + 16);
    if (!b || !ReadFile(h, b, *n, &r, 0) || r != *n) { CloseHandle(h); return 0; }
    CloseHandle(h);
    return b;
}
static int save(const char *p, const unsigned char *b, DWORD n)
{
    HANDLE h = CreateFileA(p, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0); DWORD w;
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!WriteFile(h, b, n, &w, 0) || w != n) { CloseHandle(h); return 0; }
    CloseHandle(h);
    return 1;
}

static char sys[MAX_PATH], k32[MAX_PATH], znew[MAX_PATH], zbak[MAX_PATH], zund[MAX_PATH], ini[MAX_PATH];
static void cat(char *d, const char *a, const char *b) { lstrcpyA(d, a); lstrcatA(d, b); }

/* WININIT.INI [rename] dest=src, both as short paths; processed by WININIT.EXE before Windows starts */
static int rename_at_boot(const char *dst, const char *src)
{
    char sd[MAX_PATH], ss[MAX_PATH];
    if (!GetShortPathNameA(dst, sd, MAX_PATH) || !GetShortPathNameA(src, ss, MAX_PATH)) return 0;
    if (!WritePrivateProfileStringA("rename", sd, ss, ini)) return 0;
    WritePrivateProfileStringA(0, 0, 0, ini);          /* flush the profile cache */
    return 1;
}

static void report(int r, struct z2info *i)
{
    switch (r) {
    case Z2_NOTPE: say("not a valid KERNEL32.DLL file\r\n"); break;
    case Z2_PATCHED: say("already patched\r\n"); break;
    case Z2_UNKNOWN: say("unknown KERNEL32 version: found "); saynum(i->pre); say(" + "); saynum(i->post);
        say(" thunk switches (expected matching counts, other switches at most once each); nothing changed\r\n"); break;
    case Z2_NOSPACE: say("not enough free space in the code sections ("); saynum(i->cave_need); say(" bytes needed, ");
        saynum(i->cave_free); say(" free); nothing changed\r\n"); break;
    }
}

static int patch_file(const char *in, const char *outp)
{
    DWORD n; unsigned char *b = load(in, &n); struct z2info inf; int r, k;
    if (!b) { say("cannot read "); say(in); say("\r\n"); return 2; }
    r = z2_patch(b, n, &inf);
    if (r) { report(r, &inf); return r == Z2_PATCHED ? 0 : 3; }
    for (k = 0; k < inf.sites; k++) { say("  stack switch "); sayhex(inf.site_va[k]); say(" -> "); sayhex(inf.cave_va[k]); say("\r\n"); }
    saynum(inf.sites); say(" stack switches patched");
    if (inf.skipped) { say(", "); saynum(inf.skipped); say(" others left out (no free space in KERNEL32's code sections)"); }
    say("\r\n");
    if (!save(outp, b, n)) { say("cannot write "); say(outp); say("\r\n"); return 2; }
    return 0;
}

/* format that patching the kept original would give (0: no usable backup) */
static int backup_format(void)
{
    DWORD n; unsigned char *b = load(zbak, &n); struct z2info inf;
    return b && z2_patch(b, n, &inf) == Z2_OK ? inf.version : 0;
}

static int is_flag(const char *a, const char *f) { return lstrcmpiA(a, f) == 0; }

static int run(int argc, char **argv)
{
    OSVERSIONINFOA v; const char *why; int force = 0, r;
    DWORD n;
    say("ZENFIX9X 1.1 - KERNEL32 stack-switch patch for Windows 95/98 in VMs on AMD Zen hosts\r\n");
    if (argc >= 4 && is_flag(argv[1], "/FILE")) return patch_file(argv[2], argv[3]);
    v.dwOSVersionInfoSize = sizeof v; GetVersionExA(&v);
    if (v.dwPlatformId != VER_PLATFORM_WIN32_WINDOWS) { say("this is for Windows 95/98 only\r\n"); return 1; }
    GetSystemDirectoryA(sys, MAX_PATH); GetWindowsDirectoryA(ini, MAX_PATH); lstrcatA(ini, "\\WININIT.INI");
    cat(k32, sys, "\\KERNEL32.DLL"); cat(znew, sys, "\\KERNEL32.Z2N"); cat(zbak, sys, "\\KERNEL32.Z2B"); cat(zund, sys, "\\KERNEL32.Z2U");
    if (argc >= 2 && is_flag(argv[1], "/STATUS")) {
        unsigned char *b = load(k32, &n); struct z2info inf;
        if (!b) { say("cannot read KERNEL32.DLL\r\n"); return 2; }
        r = z2_status(b, n, &inf);
        if (r == Z2_PATCHED) {
            say("KERNEL32.DLL is patched (format "); saynum(inf.version); say(")\r\n");
            if (inf.version < Z2_VERSION || inf.version < backup_format()) say("an older format: run ZENFIX9X again to update it from the backup\r\n");
        }
        if (r == Z2_OK) { say("KERNEL32.DLL is not patched ("); saynum(inf.pre); say(" + "); saynum(inf.post);
            say(" thunk switches and "); saynum(inf.extra); say(" other stack switches found)\r\n"); }
        if (r != Z2_OK && r != Z2_PATCHED) report(r, &inf);
        why = cpu_check(); say("CPU check: "); say(why ? why : "AMD Zen family in a virtual machine - patch applies"); say("\r\n");
        if (GetFileAttributesA(zbak) != 0xffffffff) { say("backup: "); say(zbak); say("\r\n"); }
        return 0;
    }
    if (argc >= 2 && is_flag(argv[1], "/UNDO")) {
        if (GetFileAttributesA(zbak) == 0xffffffff) { say("no backup "); say(zbak); say("\r\n"); return 2; }
        if (!CopyFileA(zbak, zund, FALSE) || !rename_at_boot(k32, zund)) { say("cannot prepare the restore\r\n"); return 2; }
        say("the original KERNEL32.DLL will be restored at the next restart (backup kept)\r\n");
        return 0;
    }
    if (argc >= 2 && is_flag(argv[1], "/FORCE")) force = 1;
    else if (argc >= 2) { say("usage: ZENFIX9X [/FORCE | /STATUS | /UNDO | /FILE in out]\r\n"); return 1; }
    if (v.dwMinorVersion >= 90) { say("Windows ME is not tested yet (System File Protection restores KERNEL32.DLL); nothing changed\r\n"); return 1; }
    why = cpu_check();
    if (why && (!force || !has_cpuid())) {
        say("not patched: "); say(why); say("\r\n");
        if (has_cpuid()) say("use /FORCE to patch anyway\r\n");
        return 1;
    }
    {   /* an older patch format is updated by patching the kept original again */
        unsigned char *b = load(k32, &n); struct z2info inf;
        if (b && z2_status(b, n, &inf) == Z2_PATCHED) {
            if (inf.version >= Z2_VERSION && inf.version >= backup_format()) { say("already patched\r\n"); return 0; }
            if (GetFileAttributesA(zbak) == 0xffffffff) { say("patched by an older ZENFIX9X but the backup "); say(zbak); say(" is missing; nothing changed\r\n"); return 2; }
            say("updating the patch from the backup "); say(zbak); say("\r\n");
            r = patch_file(zbak, znew);
            if (r) return r;
            if (!rename_at_boot(k32, znew)) { say("cannot write WININIT.INI\r\n"); DeleteFileA(znew); return 2; }
            say("updated copy written; restart Windows to use it\r\n");
            return 0;
        }
    }
    r = patch_file(k32, znew);
    if (r) return r;
    if (GetFileAttributesA(zbak) == 0xffffffff && !CopyFileA(k32, zbak, TRUE)) { say("cannot write the backup\r\n"); DeleteFileA(znew); return 2; }
    if (!rename_at_boot(k32, znew)) { say("cannot write WININIT.INI\r\n"); DeleteFileA(znew); return 2; }
    say("patched copy written; restart Windows to use it. Backup: "); say(zbak); say("\r\n");
    return 0;
}

/* minimal argv split of GetCommandLineA (quotes supported) */
void __cdecl start(void)
{
    static char buf[1024]; static char *argv[8]; int argc = 0; char *p = buf, *s = GetCommandLineA();
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    lstrcpynA(buf, s, sizeof buf);
    while (*p && argc < 8) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') { argv[argc++] = ++p; while (*p && *p != '"') p++; }
        else { argv[argc++] = p; while (*p && *p != ' ' && *p != '\t') p++; }
        if (*p) *p++ = 0;
    }
    ExitProcess(run(argc, argv));
}
