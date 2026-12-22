#ifndef Z2CORE_H
#define Z2CORE_H
enum { Z2_OK = 0, Z2_NOTPE, Z2_UNKNOWN, Z2_PATCHED, Z2_NOSPACE };
#define Z2_MAXSITES 32
#define Z2_VERSION 2              /* patch format: 1 = QT/FT_Thunk sites only, 2 = all 16<->32 stack switches that fit,
                                     3 = all of them in the compact layout (only where format 2 leaves some out) */
struct z2info {
    int pre, post;                 /* QT_Thunk/FT_Thunk switch signatures found (required, counts must match) */
    int extra;                     /* other 16<->32 switch signatures found */
    int patched, version;          /* marker present, its format version (see Z2_VERSION) */
    int sites, skipped;            /* sites patched, extra sites left out for lack of cave space */
    unsigned long cave_need, cave_free;
    unsigned long site_va[Z2_MAXSITES], cave_va[Z2_MAXSITES];
};
int z2_status(unsigned char *b, unsigned long len, struct z2info *inf);
int z2_patch(unsigned char *b, unsigned long len, struct z2info *inf);
#endif
