/*
 * thunktst.c - THUNKTST.EXE: measures how often Windows 98 USER32/GDI32 calls (32->16 bit thunks) come back with
 * the stack pointer or the callee-saved registers (EBX ESI EDI EBP) wrong. Plain Win32, needs nothing else
 * (no KernelEx). Written for the Explorer / Chrome crashes on VMware + Ryzen that do not happen on 86Box.
 *
 *   THUNKTST [seconds per phase, default 60]
 *
 * Phases (each the same length):
 *   A  1 worker thread calling USER32/GDI32 functions in a loop
 *   B  4 worker threads
 *   C  4 worker threads + a thread that keeps committing / freeing / touching memory (page-table changes)
 *   D  1 worker thread + the memory thread
 * Every call goes through check_call: EBX/ESI/EDI get known values, EBP = a real frame (the thunk code
 * uses the caller's EBP frame, so a marker value there faults inside KERNEL32), ESP is recorded, and after the call all
 * of them are compared. A wrong one is counted and the thread is put back (ESP/EBP/registers from a save area
 * whose address is in TIB+0x14), so the test keeps running. Results: C:\THUNKTST.LOG and on screen.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

typedef struct {
    DWORD esp_before, esp_after, ebx, esi, edi, ebp, ret;     /* written by check_call after the call */
    DWORD save_ebp, save_esp;                                  /* check_call's own frame */
    DWORD cbn, defbad, cbesp[8];  /* +36 callbacks during the call, +40 nested DefWindowProc ESP error, +44 entry ESPs */
} CSAVE;

/* DWORD check_call(void *fn, int nargs, const DWORD *args, CSAVE *s)  (cdecl)
 * returns 0 if ESP/EBX/ESI/EDI/EBP were fine after the call, else 1 (details in *s) */
DWORD check_call(void *fn, int nargs, const DWORD *args, CSAVE *s);
__asm__(
    ".text\n.globl _check_call\n_check_call:\n"
    "  pushl %ebp\n  movl %esp, %ebp\n  pushl %ebx\n  pushl %esi\n  pushl %edi\n"
    "  movl 20(%ebp), %eax\n"
    "  movl %ebp, 28(%eax)\n  movl %esp, 32(%eax)\n"
    "  movl %eax, %fs:0x14\n"
    "  subl $0x48, %esp\n"        /* 0x40 bytes of caller locals for the callee's frame-relative saves + slack */
    "  movl 12(%ebp), %ecx\n  movl 16(%ebp), %edx\n"
    "1: testl %ecx, %ecx\n  jz 2f\n  pushl -4(%edx,%ecx,4)\n  decl %ecx\n  jmp 1b\n"
    "2: movl %esp, 0(%eax)\n"
    "  movl 8(%ebp), %eax\n"
    "  movl $0x5EB05EB0, %ebx\n  movl $0x51515151, %esi\n  movl $0xED1ED1ED, %edi\n"
    "  leal 0x40(%esp), %ebp\n"   /* a real frame: thunk code (QT_Thunk) saves EBX/ESI/EDI/return target at [ebp-4..-24h] */
    "  call *%eax\n"
    "  movl %fs:0x14, %ecx\n"
    "  movl %esp, 4(%ecx)\n  movl %ebx, 8(%ecx)\n  movl %esi, 12(%ecx)\n  movl %edi, 16(%ecx)\n  movl %ebp, 20(%ecx)\n"
    "  movl %eax, 24(%ecx)\n"
    "  movl 28(%ecx), %ebp\n  movl 32(%ecx), %esp\n"
    "  xorl %eax, %eax\n"
    "  movl 0(%ecx), %edx\n  movl 12(%ebp), %ebx\n  leal (%edx,%ebx,4), %edx\n  cmpl 4(%ecx), %edx\n  jne 3f\n"
    "  cmpl $0x5EB05EB0, 8(%ecx)\n  jne 3f\n  cmpl $0x51515151, 12(%ecx)\n  jne 3f\n"
    "  cmpl $0xED1ED1ED, 16(%ecx)\n  jne 3f\n  movl 0(%ecx), %edx\n  addl $0x40, %edx\n  cmpl %edx, 20(%ecx)\n  jne 3f\n"
    "  jmp 4f\n"
    "3: movl $1, %eax\n"
    "4: popl %edi\n  popl %esi\n  popl %ebx\n  popl %ebp\n  ret\n");

/* argument kinds: 'c' child window, 'w' top window, 'd' screen DC, 'n' the literal in val[], 's' pointer to a short
 * string, 'b' pointer to a 256-byte per-thread buffer, 'k' the stock object in val[] (GetStockObject) */
typedef struct { const char *name; FARPROC fn; int nargs; char kind[8]; DWORD val[7]; } FN;
static FN g_fn[32]; static int g_nfn;
static volatile LONG g_callfn[32];
static int g_cbmode, g_idle, g_threads, g_tool; static DWORD g_mask; static HWND g_own[8];
static const char *marker(DWORD v);
static HWND g_wnd, g_child; static HDC g_sdc;
static volatile LONG g_stop, g_mem_on, g_calls, g_bad;
static volatile LONG g_badfn[32];
static FILE *g_log;
static CRITICAL_SECTION g_cs;

static void logf(const char *fmt, ...)
{
    va_list a; char b[512];
    va_start(a, fmt); _vsnprintf(b, sizeof(b) - 1, fmt, a); va_end(a); b[sizeof(b) - 1] = 0;
    EnterCriticalSection(&g_cs);
    fputs(b, stdout); if (g_log) { fputs(b, g_log); fflush(g_log); }
    LeaveCriticalSection(&g_cs);
}

static void add6(const char *dll, const char *n, const char *kind, DWORD v0, DWORD v1, DWORD v2, DWORD v3, DWORD v4, DWORD v5);
static void add(const char *dll, const char *n, const char *kind, DWORD v0, DWORD v1, DWORD v2, DWORD v3)
{
    add6(dll, n, kind, v0, v1, v2, v3, 0, 0);
}
static void add6(const char *dll, const char *n, const char *kind, DWORD v0, DWORD v1, DWORD v2, DWORD v3, DWORD v4, DWORD v5)
{
    FARPROC f = GetProcAddress(GetModuleHandleA(dll), n);
    if (!f || g_nfn >= 32) return;
    g_fn[g_nfn].name = n; g_fn[g_nfn].fn = f; g_fn[g_nfn].nargs = (int)strlen(kind);
    strcpy(g_fn[g_nfn].kind, kind);
    g_fn[g_nfn].val[0] = v0; g_fn[g_nfn].val[1] = v1; g_fn[g_nfn].val[2] = v2; g_fn[g_nfn].val[3] = v3;
    g_fn[g_nfn].val[4] = v4; g_fn[g_nfn].val[5] = v5; g_nfn++;
}

static DWORD arg(const FN *f, int j, char *buf, int k)
{
    switch (f->kind[j]) {
    case 'o': return (DWORD)(ULONG_PTR)g_own[k & 7];
    case 'c': return (DWORD)(ULONG_PTR)g_child;
    case 'w': return (DWORD)(ULONG_PTR)g_wnd;
    case 'd': return (DWORD)(ULONG_PTR)g_sdc;
    case 's': return (DWORD)(ULONG_PTR)"Thunk";
    case 'b': return (DWORD)(ULONG_PTR)buf;
    case 'k': return (DWORD)(ULONG_PTR)GetStockObject((int)f->val[j]);
    default:  return f->val[j];
    }
}

static DWORD WINAPI worker(LPVOID p)
{
    CSAVE s; DWORD args[8]; int k = (int)(INT_PTR)p, i, j; char buf[256];
    if (g_cbmode && !g_own[k & 7])
        g_own[k & 7] = CreateWindowExA(g_tool ? WS_EX_TOOLWINDOW : 0, "ThunkMk", "mk", WS_OVERLAPPED, 0, 0, 50, 50, NULL, NULL, GetModuleHandleA(NULL), NULL);
    while (!g_stop) {
        for (i = 0; i < g_nfn && !g_stop; i++) {
            FN *f = &g_fn[(i + k) % g_nfn];
            for (j = 0; j < f->nargs; j++) args[j] = arg(f, j, buf, k);
            InterlockedIncrement(&g_callfn[(i + k) % g_nfn]);
            memset(&s, 0, sizeof(s));
            if (check_call((void *)f->fn, f->nargs, args, &s)) {
                LONG n = InterlockedIncrement(&g_bad);
                InterlockedIncrement(&g_badfn[(i + k) % g_nfn]);
                if (n <= 40) {
                    const char *m1 = marker(s.ebx), *m2 = marker(s.esi), *m3 = marker(s.edi), *m4 = marker(s.ebp);
                    logf("  BAD %-16s thread %d: ESP moved %ld (should %d)  EBX %08lx ESI %08lx EDI %08lx EBP %08lx  ret %08lx%s%s%s%s%s%s%s%s\n",
                         f->name, k, (long)(s.esp_after - s.esp_before), 4 * f->nargs, s.ebx, s.esi, s.edi, s.ebp, s.ret,
                         m1 ? " EBX:" : "", m1 ? m1 : "", m2 ? " ESI:" : "", m2 ? m2 : "", m3 ? " EDI:" : "", m3 ? m3 : "", m4 ? " EBP:" : "", m4 ? m4 : "");
                    {   char cb[200]; int q, n2 = 0; DWORD nn = s.cbn < 8 ? s.cbn : 8;
                        for (q = 0; q < (int)nn; q++) n2 += sprintf(cb + n2, " %+ld", (long)(s.cbesp[q] - s.esp_before));
                        logf("      callbacks %lu, nested DefWindowProc ESP error %+ld, callback entry ESP - esp_before:%s\n",
                             s.cbn, (long)s.defbad, cb);
                    }
                }
            }
            InterlockedIncrement(&g_calls);
        }
    }
    return 0;
}

static DWORD WINAPI memchurn(LPVOID p)
{
    DWORD r = 12345;
    (void)p;
    while (!g_stop) {
        if (!g_mem_on) { Sleep(20); continue; }
        {
            int n = 16 + (int)((r = r * 1103515245 + 12345) >> 16) % 48, k;
            BYTE *m = (BYTE *)VirtualAlloc(NULL, n * 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (m) {
                for (k = 0; k < n; k++) m[k * 4096] = (BYTE)k;
                VirtualFree(m + 4096, 8 * 4096, MEM_DECOMMIT);
                VirtualAlloc(m + 4096, 8 * 4096, MEM_COMMIT, PAGE_READWRITE);
                for (k = 0; k < n; k++) m[k * 4096] ^= 1;
                VirtualFree(m, 0, MEM_RELEASE);
            }
            {
                HANDLE h = GetProcessHeap(); void *a = HeapAlloc(h, 0, 200000);
                if (a) { memset(a, 1, 200000); HeapFree(h, 0, a); }
            }
        }
    }
    return 0;
}

static LRESULT CALLBACK wp(HWND w, UINT m, WPARAM a, LPARAM b) { return DefWindowProcA(w, m, a, b); }

/* "cb" mode: window procedure called back from inside the 16-bit USER call. It writes markers into the stack slots
 * at the same EBP displacements from which KERNEL32's QT_Thunk reloads EBX/ESI/EDI ([ebp-4]/[ebp-8]/[ebp-0Ch]) and its
 * return target ([ebp-24h]), and control markers into [ebp-10h..-1Ch]. If a register comes back from the thunk
 * holding one of the first four, a load was satisfied from this callback's store (store-forwarding/renaming fault). */
LRESULT CALLBACK mkwp(HWND w, UINT m, WPARAM a, LPARAM b);
__asm__(".text\n.globl _mkwp@16\n_mkwp@16:\n"
        "  pushl %ebp\n  movl %esp, %ebp\n  subl $0x40, %esp\n"
        "  movl $0xA1A1A1A1, -4(%ebp)\n  movl $0xB2B2B2B2, -8(%ebp)\n  movl $0xC3C3C3C3, -0xC(%ebp)\n  movl $0xD4D4D4D4, -0x24(%ebp)\n"
        "  movl $0xE5E5E5E5, -0x10(%ebp)\n  movl $0xE6E6E6E6, -0x14(%ebp)\n  movl $0xE7E7E7E7, -0x18(%ebp)\n  movl $0xE8E8E8E8, -0x1C(%ebp)\n"
        "  movl %fs:0x14, %eax\n  testl %eax, %eax\n  jz 2f\n"     /* record entry ESP in the current check_call's CSAVE */
        "  movl 36(%eax), %ecx\n  cmpl $8, %ecx\n  jae 1f\n  leal 4(%ebp), %edx\n  movl %edx, 44(%eax,%ecx,4)\n"
        "1: incl 36(%eax)\n"
        "2: pushl %edi\n  movl %esp, %edi\n"
        "  pushl 20(%ebp)\n  pushl 16(%ebp)\n  pushl 12(%ebp)\n  pushl 8(%ebp)\n"
        "  call *__imp__DefWindowProcA@16\n"
        "  cmpl %esp, %edi\n  je 3f\n"                                 /* nested call came back with a wrong ESP */
        "  movl %fs:0x14, %ecx\n  testl %ecx, %ecx\n  jz 4f\n  movl %esp, %edx\n  subl %edi, %edx\n  movl %edx, 40(%ecx)\n"
        "4: movl %edi, %esp\n"
        "3: popl %edi\n"
        "  leave\n  ret $16\n");
static const char *marker(DWORD v)
{
    switch (v) { case 0xA1A1A1A1: return "A1=[ebp-4]"; case 0xB2B2B2B2: return "B2=[ebp-8]"; case 0xC3C3C3C3: return "C3=[ebp-0Ch]";
    case 0xD4D4D4D4: return "D4=[ebp-24h]"; case 0xE5E5E5E5: case 0xE6E6E6E6: case 0xE7E7E7E7: case 0xE8E8E8E8: return "control"; }
    return NULL;
}

static void phase(const char *name, int threads, int mem, int secs)
{
    HANDLE h[8]; int i; DWORD t0; LONG c0, b0; MSG msg; int step = 0;
    for (i = 0; i < g_nfn; i++) { g_badfn[i] = 0; g_callfn[i] = 0; }
    c0 = g_calls; b0 = g_bad; g_stop = 0; g_mem_on = mem;
    logf("phase %s: %d worker thread(s)%s, %d s\n", name, threads, mem ? " + memory churn" : "", secs);
    for (i = 0; i < threads; i++) { DWORD tid; h[i] = CreateThread(NULL, 0, worker, (LPVOID)(INT_PTR)i, 0, &tid); }   /* 9x: lpThreadId must not be NULL */
    t0 = GetTickCount();
    while (GetTickCount() - t0 < (DWORD)secs * 1000) {     /* the window's thread keeps pumping and moving it */
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        SetWindowPos(g_wnd, NULL, 100 + (step & 15), 100, 300 + (step & 7), 200, SWP_NOZORDER | SWP_NOACTIVATE);
        step++;
        Sleep(10);
    }
    g_stop = 1;
    if (threads) WaitForMultipleObjects(threads, h, TRUE, 10000);
    for (i = 0; i < threads; i++) CloseHandle(h[i]);
    logf("phase %s result: %ld calls, %ld came back wrong (%.2f per million)\n", name, g_calls - c0, g_bad - b0,
         (g_calls - c0) ? 1e6 * (double)(g_bad - b0) / (double)(g_calls - c0) : 0.0);
    for (i = 0; i < g_nfn; i++) logf("    %-22s %10ld calls %6ld wrong\n", g_fn[i].name, g_callfn[i], g_badfn[i]);
}

static LONG WINAPI crashed(EXCEPTION_POINTERS *e)
{
    CONTEXT *c = e->ContextRecord; EXCEPTION_RECORD *r = e->ExceptionRecord; int i; char line[200]; int n;
    logf("CRASH: exception %08lx at %08lx thread %08lx (info %08lx %08lx) - so far %ld calls, %ld wrong\n",
         r->ExceptionCode, (DWORD)(ULONG_PTR)r->ExceptionAddress, GetCurrentThreadId(),
         r->NumberParameters > 0 ? (DWORD)r->ExceptionInformation[0] : 0, r->NumberParameters > 1 ? (DWORD)r->ExceptionInformation[1] : 0,
         g_calls, g_bad);
    logf("  EAX=%08lx EBX=%08lx ECX=%08lx EDX=%08lx ESI=%08lx EDI=%08lx\n  EIP=%08lx ESP=%08lx EBP=%08lx EFL=%08lx CS=%04lx SS=%04lx DS=%04lx ES=%04lx FS=%04lx GS=%04lx\n",
         c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Eip, c->Esp, c->Ebp, c->EFlags,
         c->SegCs, c->SegSs, c->SegDs, c->SegEs, c->SegFs, c->SegGs);
    if (!IsBadReadPtr((void *)(ULONG_PTR)(c->Eip - 32), 48)) {
        n = sprintf(line, "  code @EIP-32:");
        for (i = -32; i < 16; i++) n += sprintf(line + n, i == 0 ? " |%02x" : " %02x", ((BYTE *)(ULONG_PTR)c->Eip)[i]);
        logf("%s\n", line);
    }
    for (i = -0x50; i < 0; i += 4) {                   /* below ESP: KERNEL32's fault frame (fault number, error code) */
        DWORD *sp = (DWORD *)(ULONG_PTR)(c->Esp + i * 4);
        if (IsBadReadPtr(sp, 16)) continue;
        logf("  below %08lx: %08lx %08lx %08lx %08lx\n", (DWORD)(ULONG_PTR)sp, sp[0], sp[1], sp[2], sp[3]);
    }
    for (i = 0; i < 48; i += 4) {
        DWORD *sp = (DWORD *)(ULONG_PTR)(c->Esp + i * 4);
        if (IsBadReadPtr(sp, 16)) break;
        logf("  stack %08lx: %08lx %08lx %08lx %08lx\n", (DWORD)(ULONG_PTR)sp, sp[0], sp[1], sp[2], sp[3]);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

int main(int argc, char **argv)
{
    WNDCLASSA wc; int secs = argc > 1 ? atoi(argv[1]) : 60; HANDLE mt; SYSTEMTIME t;
    if (secs < 5) secs = 60;
    g_cbmode = argc > 2 && !strcmp(argv[2], "cb");
    /* THUNKTST secs [cb|idle|all] [function mask hex] [threads]: idle = windows only, no worker calls (bisecting) */
    g_idle = argc > 2 && !strcmp(argv[2], "idle");
    g_mask = argc > 3 ? strtoul(argv[3], NULL, 16) : 0xFFFFFFFFu;
    g_threads = argc > 4 ? atoi(argv[4]) : 0;
    g_tool = argc > 5 && !strcmp(argv[5], "tool");     /* marker windows without a taskbar button */
    InitializeCriticalSection(&g_cs);
    SetUnhandledExceptionFilter(crashed);
    g_log = fopen("C:\\THUNKTST.LOG", "a");
    GetLocalTime(&t);
    logf("\n##### THUNKTST %04d-%02d-%02d %02d:%02d:%02d, %d s per phase\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, secs);
    memset(&wc, 0, sizeof(wc)); wc.lpfnWndProc = wp; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "ThunkTst";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassA(&wc);
    g_wnd = CreateWindowA("ThunkTst", "THUNKTST - leave me alone", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 300, 200, NULL, NULL, wc.hInstance, NULL);
    g_child = CreateWindowA("BUTTON", "x", WS_CHILD | WS_VISIBLE, 10, 10, 50, 20, g_wnd, (HMENU)77, wc.hInstance, NULL);
    g_sdc = GetDC(NULL);
    if (g_cbmode) {
        WNDCLASSA mc; memset(&mc, 0, sizeof(mc)); mc.lpfnWndProc = mkwp; mc.hInstance = wc.hInstance; mc.lpszClassName = "ThunkMk";
        RegisterClassA(&mc);
        add("USER32.DLL", "SendMessageA", "onnn", 0, WM_USER + 1, 0, 0);
        add("USER32.DLL", "SendMessageA", "onnn", 0, WM_GETTEXTLENGTH, 0, 0);
        add("USER32.DLL", "SetWindowTextA", "os", 0, 0, 0, 0);
        /* these make 16-bit USER call the window procedure back while the thunk is in progress */
        add("USER32.DLL", "ShowWindow", "on", 0, SW_SHOWNOACTIVATE, 0, 0);
        add6("USER32.DLL", "MoveWindow", "onnnnn", 0, 10, 10, 60, 40, TRUE);
        add("USER32.DLL", "ShowWindow", "on", 0, SW_HIDE, 0, 0);
        add6("USER32.DLL", "MoveWindow", "onnnnn", 0, 20, 30, 80, 50, TRUE);
        logf("cb mode: own marker windows, %d functions\n", g_nfn);
        goto run;
    }
    /* a1kind: 0 child window, 1 top window, 2 screen DC */
    /* answered in 32-bit USER32/GDI32 code on Windows 98 (no thunk) */
    add("USER32.DLL", "GetParent", "c", 0, 0, 0, 0);
    add("USER32.DLL", "GetWindow", "cn", 0, GW_OWNER, 0, 0);
    add("USER32.DLL", "IsWindowVisible", "w", 0, 0, 0, 0);
    add("GDI32.DLL", "GetDeviceCaps", "dn", 0, 8 /* HORZRES */, 0, 0);
    /* these go down to 16-bit USER.EXE / GDI.EXE through the 32->16 thunks */
    add("USER32.DLL", "SetWindowTextA", "cs", 0, 0, 0, 0);
    add("USER32.DLL", "GetWindowTextA", "cbn", 0, 0, 64, 0);
    add("USER32.DLL", "ShowWindow", "cn", 0, SW_SHOWNA, 0, 0);
    add("USER32.DLL", "InvalidateRect", "cnn", 0, 0, FALSE, 0);
    add("USER32.DLL", "GetClientRect", "cb", 0, 0, 0, 0);
    add("USER32.DLL", "MapWindowPoints", "cnbn", 0, 0, 0, 1);
    add("USER32.DLL", "SendMessageA", "cnnn", 0, WM_GETTEXTLENGTH, 0, 0);
    add("USER32.DLL", "PostMessageA", "wnnn", 0, WM_NULL, 0, 0);
    add("GDI32.DLL", "GetPixel", "dnn", 0, 5, 5, 0);
    add("GDI32.DLL", "GetTextExtentPoint32A", "dsnb", 0, 0, 5, 0);
    add("GDI32.DLL", "SelectObject", "dk", 0, SYSTEM_FONT, 0, 0);
    add("GDI32.DLL", "GetTextColor", "d", 0, 0, 0, 0);
    add("GDI32.DLL", "GetCurrentObject", "dn", 0, OBJ_FONT, 0, 0);
run:
    {   /* keep only the functions selected by the mask */
        int i, j = 0;
        for (i = 0; i < g_nfn; i++) if (g_mask & (1u << i)) g_fn[j++] = g_fn[i];
        g_nfn = j;
        for (i = 0; i < g_nfn; i++) logf("  fn %d: %s/%d\n", i, g_fn[i].name, g_fn[i].nargs);
    }
    if (g_idle) g_nfn = 0;
    logf("%d functions, window %08lx child %08lx screen DC %08lx\n", g_nfn, (DWORD)(ULONG_PTR)g_wnd, (DWORD)(ULONG_PTR)g_child, (DWORD)(ULONG_PTR)g_sdc);
    { DWORD tid; mt = CreateThread(NULL, 0, memchurn, NULL, 0, &tid); }
    if (g_idle || g_threads) {
        int n = g_idle ? 0 : g_threads;
        phase("A", n, 0, secs); phase("B", n, 0, secs); phase("C", n, 1, secs); phase("D", n, 1, secs);
    } else {
        phase("A", 1, 0, secs);
        phase("B", 4, 0, secs);
        phase("C", 4, 1, secs);
        phase("D", 1, 1, secs);
    }
    g_stop = 1; g_mem_on = 0; InterlockedExchange(&g_stop, 1);
    TerminateThread(mt, 0);
    logf("total: %ld calls, %ld wrong. Log: C:\\THUNKTST.LOG\n", g_calls, g_bad);
    if (g_log) fclose(g_log);
    MessageBoxA(NULL, "THUNKTST finished - results in C:\\THUNKTST.LOG", "THUNKTST", MB_OK);
    return 0;
}
