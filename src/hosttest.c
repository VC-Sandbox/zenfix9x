/* hosttest.c - build machine test of z2core: hosttest IN OUT  (patches a KERNEL32.DLL copy offline, prints the plan) */
#include <stdio.h>
#include <stdlib.h>
#include "z2core.h"
int main(int argc, char **argv)
{
    FILE *f; long n; unsigned char *b; struct z2info inf; int r, i;
    if (argc < 3) { fprintf(stderr, "usage: hosttest IN OUT\n"); return 2; }
    f = fopen(argv[1], "rb"); if (!f) return 2;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    b = malloc(n); if (fread(b, 1, n, f) != (size_t)n) return 2; fclose(f);
    r = z2_patch(b, n, &inf);
    printf("result %d  pre %d post %d extra %d patched %d (v%d) sites %d skipped %d  cave need %lu free %lu\n", r, inf.pre, inf.post, inf.extra, inf.patched, inf.version, inf.sites, inf.skipped,
           inf.cave_need, inf.cave_free);
    for (i = 0; i < inf.sites; i++) printf("  site %08lx -> cave %08lx\n", inf.site_va[i], inf.cave_va[i]);
    if (r) return 1;
    f = fopen(argv[2], "wb"); fwrite(b, 1, n, f); fclose(f);
    return 0;
}
