/*
 * z2core.c - patch logic of ZENFIX9X (portable C, no OS calls).
 *
 * Problem: Windows 95/98/ME guests on AMD Zen 2 hosts (KVM, nested KVM) crash at random with impossible stack
 * pointers (EIP 0, "ret" to garbage, ESP shifted by +0x44 or odd amounts). The corruption is tied to the 16<->32 bit
 * stack switches in KERNEL32 (loads of SS together with ESP). A VM exit (cpuid) placed directly at every one of these
 * switches removes the crashes (test rounds 9, 37, 38, 39: 305/308 runs clean vs 59/188 unpatched, 180/180 with all 16 sites); serialising without
 * an exit, delays and return-stack refills do not.
 *
 * The patch: the instructions of every switch are moved to a cave in the zero slack at the end of a code section,
 * with the cpuid on the side of the switch where the stack is flat (32-bit), because a 16-bit stack only has a valid
 * SP, not a valid ESP:
 *   32->16 switch ("pre"):  cave = save eax..edx below ESP ; cpuid ; restore ; <switch instructions> ; jmp back
 *   16->32 switch ("post"): cave = <switch instructions> ; save ; cpuid ; restore ; <rest> ; jmp back
 * The save/restore uses plain mov to [esp-4..-16] (no push/pop). The site becomes jmp cave + int3 filler. Sites are
 * found by byte signature, so the same code patches Windows 95 and 98 SE.
 *   Required: QT_Thunk / FT_Thunk (98 SE 5+5, 95 4+4).
 *   Extra:    the 16->32 callback helper (mov ss,esi ; mov esp,ecx ... lss sp,[esp]) and the other 16<->32 glue
 *             switches (6 sites in both). They are applied in this order while cave space lasts (Windows 95 has
 *             little), and the result says how many were left out.
 * When that layout leaves switches out, a compact one is tried (format 3) that fits all 14 of Windows 95:
 *   - the QT_Thunk/FT_Thunk calls share one cave: their code is the same up to and including the far return;
 *   - the two glue switches that end in "mov ss,dx ; mov sp,si ; retf" share one, "sub ebp,ebx" done first by one of them;
 *   - registers that the code after the switch overwrites are not saved below ESP: EDI holds EAX after QT_Thunk's
 *     return (xor edi,edi follows), ECX is not kept in the callback helper (movzx ecx,fs:[1Eh] follows).
 * The two remaining SS loads in KERNEL32 (FPU exception handler) are not patched: their stack is not known to be flat.
 */
#include "z2core.h"
#include <string.h>

struct sig { const unsigned char *b; unsigned char n, move, stub_at, ret, req; };

/* required */
static const unsigned char S_QT[]  = {0x8e,0xd2,0x8b,0xe6,0x2b,0xeb,0x8c,0xe6,0x66,0xcb};      /* mov ss,dx;mov esp,esi;sub ebp,ebx */
static const unsigned char S_QTR[] = {0x8e,0xd7,0x8d,0x24,0x19,0x33,0xff,0x8e,0xe6,0x8e,0xef}; /* mov ss,di;lea esp,[ecx+ebx] */
/* extra, in priority order */
static const unsigned char S_CB[]  = {0x8e,0xd6,0x8b,0xe1,0x64,0x0f,0xb7,0x0d,0x1e,0,0,0};     /* mov ss,esi;mov esp,ecx;movzx ecx,fs:[1e] */
static const unsigned char S_CBR[] = {0x66,0x0f,0xb2,0x24,0x24,0x66,0x64,0x89,0x1d,0x1e,0,0,0}; /* lss sp,[esp] */
static const unsigned char S_G1[]  = {0x0f,0xb7,0xc9,0x0f,0xb2,0x65,0x00,0x66,0x8c,0xd6};      /* movzx ecx,cx;lss esp,[ebp] */
static const unsigned char S_G2[]  = {0x66,0x8e,0xd7,0x8b,0xe3,0x8e,0x65,0xfa};                /* mov ss,di;mov esp,ebx */
static const unsigned char S_G3[]  = {0x66,0x8e,0xd2,0x66,0x8b,0xe6,0x66,0xcb};                /* mov ss,dx;mov sp,si;retfw */
static const unsigned char S_G4[]  = {0x66,0x8e,0xd2,0x66,0x8b,0xe6,0x2b,0xeb,0x66,0xcb};      /* mov ss,dx;mov sp,si;sub ebp,ebx;retfw */

static const struct sig SIGS[] = {
    /* bytes  len           move stub ret req */
    { S_QT,  sizeof S_QT,   6,   0,   0,  1 },
    { S_QTR, sizeof S_QTR,  5,   5,   0,  1 },
    { S_CB,  sizeof S_CB,  12,   4,   0,  0 },
    { S_CBR, sizeof S_CBR,  5,   0,   0,  0 },
    { S_G1,  sizeof S_G1,   7,   7,   0,  0 },   /* a jmp lands on the mov si,ss after the lss */
    { S_G2,  sizeof S_G2,   5,   5,   0,  0 },
    { S_G3,  sizeof S_G3,   8,   0,   1,  0 },
    { S_G4,  sizeof S_G4,  10,   0,   1,  0 },
};
#define NSIGS (int)(sizeof SIGS / sizeof SIGS[0])

static const unsigned char CPUID_STUB[] = {
    0x89,0x44,0x24,0xfc, 0x89,0x5c,0x24,0xf8, 0x89,0x4c,0x24,0xf4, 0x89,0x54,0x24,0xf0,   /* mov [esp-4..-16],eax..edx */
    0x0f,0xa2,                                                                           /* cpuid */
    0x8b,0x44,0x24,0xfc, 0x8b,0x5c,0x24,0xf8, 0x8b,0x4c,0x24,0xf4, 0x8b,0x54,0x24,0xf0 }; /* restore */
/* marker + format version byte (version 1 had no byte: the slack after it is zero) */
static const unsigned char MARKER[8] = {'K','E','X','Z','2','F','I','X'};
#define MAXSEC 32

static unsigned long cave_size(const struct sig *s) { return s->move + sizeof CPUID_STUB + (s->ret ? 0 : 5); }

static unsigned rd16(const unsigned char *p) { return p[0] | p[1] << 8; }
static unsigned long rd32(const unsigned char *p) { return p[0] | p[1] << 8 | (unsigned long)p[2] << 16 | (unsigned long)p[3] << 24; }
static void wr32(unsigned char *p, unsigned long v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24); }

struct sec { unsigned long va, vs, ro, rs, ch; unsigned char *hdr; int code; };
struct pe { unsigned char *b; unsigned long len, base; int ns; struct sec s[MAXSEC]; };

static int pe_parse(struct pe *p, unsigned char *b, unsigned long len)
{
    unsigned long o, sh; int i;
    p->b = b; p->len = len;
    if (len < 0x200 || b[0] != 'M' || b[1] != 'Z') return 0;
    o = rd32(b + 0x3c);
    if (o + 0xf8 > len || memcmp(b + o, "PE\0\0", 4) || rd16(b + o + 4) != 0x14c) return 0;
    p->ns = rd16(b + o + 6);
    if (p->ns < 1 || p->ns > MAXSEC) return 0;
    p->base = rd32(b + o + 24 + 28);
    sh = o + 24 + rd16(b + o + 20);
    if (sh + 40ul * p->ns > len) return 0;
    for (i = 0; i < p->ns; i++) {
        unsigned char *h = b + sh + 40 * i;
        struct sec *s = &p->s[i];
        s->hdr = h; s->vs = rd32(h + 8); s->va = rd32(h + 12); s->rs = rd32(h + 16); s->ro = rd32(h + 20); s->ch = rd32(h + 36);
        if (s->ro + s->rs > len) return 0;
        /* code section, not an init-only section that KERNEL32 may discard */
        s->code = (s->ch & 0x20) && memcmp(h, "_INIT", 5) != 0;
    }
    return 1;
}

static long find(const unsigned char *b, unsigned long from, unsigned long to, const unsigned char *sig, unsigned n)
{
    unsigned long i;
    for (i = from; i + n <= to; i++) if (!memcmp(b + i, sig, n)) return (long)i;
    return -1;
}

/* collect the sites: site[] file offsets, kind[] index into SIGS; per-signature counts in cnt[] */
static int scan(struct pe *p, unsigned long *site, int *kind, int max, int *cnt, int *patched, int *ver)
{
    int i, k, ns = 0; unsigned char *b = p->b;
    for (k = 0; k < NSIGS; k++) cnt[k] = 0;
    *patched = 0; *ver = 0;
    for (k = 0; k < NSIGS; k++)
        for (i = 0; i < p->ns; i++) {
            struct sec *s = &p->s[i]; long f; unsigned long a;
            if (!s->code) continue;
            for (a = s->ro; (f = find(b, a, s->ro + s->rs, SIGS[k].b, SIGS[k].n)) >= 0; a = f + 1) {
                cnt[k]++;
                if (ns < max) { site[ns] = f; kind[ns] = k; ns++; }
            }
        }
    for (i = 0; i < p->ns; i++) {
        struct sec *s = &p->s[i]; long f;
        if (!s->code) continue;
        if ((f = find(b, s->ro, s->ro + s->rs, MARKER, sizeof MARKER)) >= 0) {
            *patched = 1;
            *ver = (unsigned long)f + 8 < s->ro + s->rs && b[f + 8] ? b[f + 8] : 1;
        }
    }
    return ns;
}

static int classify(const int *cnt, struct z2info *inf)
{
    int k;
    inf->pre = cnt[0]; inf->post = cnt[1]; inf->extra = 0;
    for (k = 2; k < NSIGS; k++) inf->extra += cnt[k];
    if (inf->patched) return Z2_PATCHED;
    if (!inf->pre || inf->pre != inf->post || inf->pre > 8) return Z2_UNKNOWN;
    for (k = 2; k < NSIGS; k++) if (cnt[k] > 1) return Z2_UNKNOWN;
    return Z2_OK;
}

int z2_status(unsigned char *b, unsigned long len, struct z2info *inf)
{
    struct pe p; unsigned long site[Z2_MAXSITES]; int kind[Z2_MAXSITES], cnt[NSIGS];
    memset(inf, 0, sizeof *inf);
    if (!pe_parse(&p, b, len)) return Z2_NOTPE;
    scan(&p, site, kind, Z2_MAXSITES, cnt, &inf->patched, &inf->version);
    return classify(cnt, inf);
}

/* cave allocator over the zero raw slack of the code sections */
struct cave { int sec; unsigned long cur, end; };

static int cave_take(struct cave *c, int nc, unsigned long need, unsigned long *fileoff, int align)
{
    int k;
    for (k = 0; k < nc; k++) {
        unsigned long a = align ? (c[k].cur + 15) & ~15ul : c[k].cur;
        if (a + need > c[k].end) a = c[k].cur;           /* no room for alignment: pack */
        if (a + need <= c[k].end) { *fileoff = a; c[k].cur = a + need; return k; }
    }
    return -1;
}

/* ---- compact layout ---- */
struct item { unsigned char code[64]; unsigned n; int nref, ref[8]; unsigned char at[8]; int back; unsigned long off; int sec; };

static const unsigned char STUB_EDI[] = {     /* EAX kept in EDI */
    0x8b,0xf8, 0x89,0x5c,0x24,0xf8, 0x89,0x4c,0x24,0xf4, 0x89,0x54,0x24,0xf0, 0x0f,0xa2,
    0x8b,0xc7, 0x8b,0x5c,0x24,0xf8, 0x8b,0x4c,0x24,0xf4, 0x8b,0x54,0x24,0xf0 };
static const unsigned char STUB_NOECX[] = {   /* ECX not kept */
    0x89,0x44,0x24,0xfc, 0x89,0x5c,0x24,0xf8, 0x89,0x54,0x24,0xf0, 0x0f,0xa2,
    0x8b,0x44,0x24,0xfc, 0x8b,0x5c,0x24,0xf8, 0x8b,0x54,0x24,0xf0 };
enum { K_QT, K_QTR, K_CB, K_CBR, K_G1, K_G2, K_G3, K_G4 };

static void put(struct item *t, const void *b, unsigned n) { memcpy(t->code + t->n, b, n); t->n += n; }
static void refer(struct item *t, int site, unsigned at) { t->ref[t->nref] = site; t->at[t->nref] = (unsigned char)at; t->nref++; }

/* build the items; site numbers index site[]/kind[]. 0: the switches are not the ones this layout knows */
static int compact_items(struct item *it, const int *kind, int ns, const int *cnt)
{
    int n = 0, i, k, qt = -1, glue = -1;
    for (k = K_CB; k <= K_G4; k++) if (cnt[k] != 1) return 0;
    if (cnt[K_QT] > 8) return 0;
    for (i = 0; i < ns; i++) {
        const struct sig *g = &SIGS[kind[i]]; struct item *t;
        if (kind[i] == K_QT && qt >= 0) { refer(&it[qt], i, 0); continue; }
        if (kind[i] == K_G4 && glue >= 0) { refer(&it[glue], i, 0); continue; }
        t = &it[n]; memset(t, 0, sizeof *t); t->back = -1;
        switch (kind[i]) {
        case K_QT: qt = n; put(t, CPUID_STUB, sizeof CPUID_STUB); put(t, S_QT, sizeof S_QT); refer(t, i, 0); break;
        case K_G3: glue = n; put(t, S_G4 + 6, 2); put(t, CPUID_STUB, sizeof CPUID_STUB); put(t, S_G3, sizeof S_G3); refer(t, i, 2); break;
        case K_G4: return 0;                                     /* K_G3 comes first in SIGS */
        default:
            put(t, g->b, g->stub_at);
            if (kind[i] == K_QTR) put(t, STUB_EDI, sizeof STUB_EDI);
            else if (kind[i] == K_CB) put(t, STUB_NOECX, sizeof STUB_NOECX);
            else put(t, CPUID_STUB, sizeof CPUID_STUB);
            put(t, g->b + g->stub_at, g->move - g->stub_at);
            refer(t, i, 0); t->back = i; t->n += 5;              /* room for the jmp back */
        }
        n++;
    }
    return n;
}

/* largest first into the first section with room */
static int compact_place(struct item *it, int n, struct cave *c, int nc, unsigned long *moff)
{
    unsigned size; int i, left = n;
    for (size = 64; size; size--)
        for (i = 0; i < n; i++) if (it[i].n == size) {
            it[i].sec = cave_take(c, nc, size, &it[i].off, 0);
            if (it[i].sec < 0) return 0;
            left--;
        }
    return !left && cave_take(c, nc, sizeof MARKER + 1, moff, 0) >= 0;
}

static unsigned long va_of(const struct pe *p, unsigned long off)
{
    int j;
    for (j = 0; j < p->ns; j++) if (off >= p->s[j].ro && off < p->s[j].ro + p->s[j].rs) return p->base + p->s[j].va + (off - p->s[j].ro);
    return 0;
}

static void compact_write(struct pe *p, struct item *it, int n, const unsigned long *site, const int *kind, struct z2info *inf)
{
    unsigned char *b = p->b; int i, k, j;
    for (i = 0; i < n; i++) {
        struct item *t = &it[i]; unsigned long cva = va_of(p, t->off);
        memcpy(b + t->off, t->code, t->n);
        if (t->back >= 0) {
            unsigned char *q = b + t->off + t->n - 5;
            q[0] = 0xe9; wr32(q + 1, va_of(p, site[t->back]) + SIGS[kind[t->back]].move - (cva + t->n));
        }
        for (k = 0; k < t->nref; k++) {
            unsigned long so = site[t->ref[k]], sva = va_of(p, so);
            b[so] = 0xe9; wr32(b + so + 1, cva + t->at[k] - (sva + 5));
            for (j = 5; j < SIGS[kind[t->ref[k]]].move; j++) b[so + j] = 0xcc;
            inf->site_va[inf->sites] = sva; inf->cave_va[inf->sites] = cva + t->at[k]; inf->sites++;
        }
    }
}

int z2_patch(unsigned char *b, unsigned long len, struct z2info *inf)
{
    struct pe p; struct cave c[MAXSEC], c2[MAXSEC], c3[MAXSEC]; static struct item it[Z2_MAXSITES]; int nc = 0, i, k, st, ns, cnt[NSIGS], align, left = 0, format = 2;
    unsigned long site[Z2_MAXSITES], coff[Z2_MAXSITES], moff; int kind[Z2_MAXSITES], take[Z2_MAXSITES];
    memset(inf, 0, sizeof *inf);
    if (!pe_parse(&p, b, len)) return Z2_NOTPE;
    ns = scan(&p, site, kind, Z2_MAXSITES, cnt, &inf->patched, &inf->version);
    st = classify(cnt, inf);
    if (st != Z2_OK) return st;
    for (i = 0; i < p.ns; i++) {
        struct sec *s = &p.s[i]; unsigned long a, lo;
        if (!s->code) continue;
        lo = s->ro + (s->vs < s->rs ? s->vs : s->rs);
        for (a = lo; a < s->ro + s->rs && !b[a]; a++) ;
        if (a == s->ro + s->rs && s->ro + s->rs > lo) { c[nc].sec = i; c[nc].cur = lo; c[nc].end = s->ro + s->rs; nc++; }
    }
    for (k = 0, inf->cave_free = 0; k < nc; k++) inf->cave_free += c[k].end - c[k].cur;
    inf->cave_need = sizeof MARKER + 1;
    for (i = 0; i < ns; i++) inf->cave_need += cave_size(&SIGS[kind[i]]);
    /* plan: marker and all required sites must fit, extras (already in priority order) while space lasts;
       caves 16-aligned, or packed when alignment would leave a site out */
    for (align = 1; align >= 0; align--) {
        int miss = 0;
        memcpy(c2, c, sizeof c);
        if (cave_take(c2, nc, sizeof MARKER + 1, &moff, align) < 0) { if (align) continue; left = 100; break; }
        for (i = 0; i < ns; i++) {
            take[i] = cave_take(c2, nc, cave_size(&SIGS[kind[i]]), &coff[i], align);
            if (take[i] < 0) { if (SIGS[kind[i]].req) miss = 100; else miss++; }
        }
        left = miss;
        if (!miss) break;
    }
    if (left) {
        int n = compact_items(it, kind, ns, cnt);
        memcpy(c3, c, sizeof c);
        if (n && compact_place(it, n, c3, nc, &moff)) { compact_write(&p, it, n, site, kind, inf); memcpy(c2, c3, sizeof c2); format = 3; }
        else if (left >= 100) return Z2_NOSPACE;
        else cave_take(memcpy(c3, c, sizeof c), nc, sizeof MARKER + 1, &moff, 0);     /* the packed plan's marker place */
    }
    /* all planned: write */
    for (i = 0; format == 2 && i < ns; i++) {
        const struct sig *g = &SIGS[kind[i]];
        struct sec *s, *ss = 0; unsigned long so = site[i], co, cva, sva; unsigned char *q; int j;
        if (take[i] < 0) { inf->skipped++; continue; }
        s = &p.s[c[take[i]].sec]; co = coff[i]; q = b + co;
        cva = p.base + s->va + (co - s->ro);
        for (j = 0; j < p.ns; j++) if (so >= p.s[j].ro && so < p.s[j].ro + p.s[j].rs) ss = &p.s[j];
        sva = p.base + ss->va + (so - ss->ro);
        memcpy(q, b + so, g->stub_at); q += g->stub_at;
        memcpy(q, CPUID_STUB, sizeof CPUID_STUB); q += sizeof CPUID_STUB;
        memcpy(q, b + so + g->stub_at, g->move - g->stub_at); q += g->move - g->stub_at;
        if (!g->ret) { q[0] = 0xe9; wr32(q + 1, (sva + g->move) - (cva + cave_size(g))); }
        b[so] = 0xe9; wr32(b + so + 1, cva - (sva + 5));
        for (j = 5; j < g->move; j++) b[so + j] = 0xcc;
        inf->site_va[inf->sites] = sva; inf->cave_va[inf->sites] = cva; inf->sites++;
    }
    memcpy(b + moff, MARKER, sizeof MARKER); b[moff + sizeof MARKER] = (unsigned char)format;
    inf->version = format;
    /* raise VirtualSize of each section that received caves */
    for (k = 0; k < nc; k++) {
        struct sec *s = &p.s[c[k].sec];
        if (c2[k].cur > c[k].cur) {
            unsigned long nvs = c2[k].cur - s->ro;
            if (nvs > s->vs) wr32(s->hdr + 8, nvs);
        }
    }
    return Z2_OK;
}
