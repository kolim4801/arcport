/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Stub VFS counts full enumerations without any game data. */
#include <stdio.h>
#include <string.h>
#include "map/mapsource_vfs.h"

static int enumerations, fail_enumeration, fails;
#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
void *arc_vfs_read(arc_vfs *v, const char *p, size_t *n, char *e, size_t z)
{ (void)v; (void)p; (void)n; (void)e; (void)z; return NULL; }
int arc_vfs_exists(arc_vfs *v, const char *p)
{ (void)v; return p && strcmp(p, "present.dat") == 0; }
int arc_vfs_enumerate(arc_vfs *v, const char *glob, arc_vfs_cb cb, void *user)
{
    (void)v;
    enumerations++;
    EXPECT(strcmp(glob, "proto\\*.pro") == 0);
    if (fail_enumeration) { return -1; }
    const char *paths[] = { "proto\\000001 - a.pro", "proto\\000001 - z.pro",
                            "proto\\000003 - c.pro", "proto\\1234567 - big.pro" };
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
        if (cb(paths[i], user)) { break; }
    }
    return 0;
}
int main(void)
{
    int token;
    arc_map_source s = arc_map_source_vfs((arc_vfs *)&token);
    EXPECT(s.read && s.resolve && s.exists);
    EXPECT(s.exists(s.ctx, "present.dat") == 1);
    EXPECT(s.exists(s.ctx, "absent.dat") == 0);
    char out[128], glob[64];
    EXPECT(enumerations == 0);
    for (int i = 0; i < 1000; i++) {
        snprintf(glob, sizeof glob, "proto\\%06d - *.pro", i);
        int rc = s.resolve(s.ctx, glob, out, sizeof out);
        EXPECT((rc == 0) == (i == 1 || i == 3));
        if (i != 1 && i != 3) { EXPECT(rc == 1); }
        if (i == 1) { EXPECT(strcmp(out, "proto\\000001 - a.pro") == 0); }
    }
    EXPECT(enumerations == 1);
    EXPECT(s.resolve(s.ctx, "proto\\1234567 - *.pro", out, sizeof out) == 0);
    EXPECT(s.resolve(s.ctx, "proto\\000001 - *.pro", out, 2) == -1);
    EXPECT(enumerations == 1);
    arc_map_source_vfs_free(&s);
    EXPECT(!s.ctx && !s.read && !s.exists);
    arc_map_source_vfs_free(&s);
    s = arc_map_source_vfs((arc_vfs *)&token);
    fail_enumeration = 1;
    EXPECT(s.resolve(s.ctx, "proto\\000001 - *.pro", out, sizeof out) == -1);
    fail_enumeration = 0;
    EXPECT(s.resolve(s.ctx, "proto\\000001 - *.pro", out, sizeof out) == 0);
    EXPECT(enumerations == 3);
    arc_map_source_vfs_free(&s);
    return fails ? 1 : 0;
}
