/* SPDX-License-Identifier: GPL-3.0-or-later */
/* VFS-backed arc_map_source. See mapsource_vfs.h. */
#include "map/mapsource_vfs.h"

#include <stdio.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    arc_vfs *v;
    char **paths;
    size_t count, cap;
    int ready, failed;
} vfs_source;

static int vfs_read_cb(void *ctx, const char *path, void **data, size_t *size)
{
    arc_vfs *v = ((vfs_source *)ctx)->v;
    size_t n = 0;
    void *buf = arc_vfs_read(v, path, &n, NULL, 0);
    if (!buf) { return -1; }
    *data = buf;   /* arc_vfs_read returns a malloc'd buffer; the loader frees it */
    *size = n;
    return 0;
}

/* Enumeration is sorted, so retain that order for binary prefix lookup.
 * Only prototype keys are retained, never the full install namespace. */
static void clear_index(vfs_source *s)
{
    for (size_t i = 0; i < s->count; i++) { free(s->paths[i]); }
    free(s->paths);
    s->paths = NULL; s->count = s->cap = 0;
}

static int index_cb(const char *path, void *user)
{
    vfs_source *s = user;
    if (s->count == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 64;
        char **paths = realloc(s->paths, cap * sizeof *paths);
        if (!paths) { s->failed = 1; return 1; }
        s->paths = paths; s->cap = cap;
    }
    char *copy = malloc(strlen(path) + 1);
    if (!copy) { s->failed = 1; return 1; }
    strcpy(copy, path);
    s->paths[s->count++] = copy;
    return 0;
}

static int vfs_exists_cb(void *ctx, const char *path)
{
    arc_vfs *v = ((vfs_source *)ctx)->v;
    return arc_vfs_exists(v, path);
}

static int vfs_resolve_cb(void *ctx, const char *glob, char *out, size_t outlen)
{
    vfs_source *s = ctx;
    /* This bridge resolves the prototype-number glob emitted by proto.c. */
    char *end;
    long number;
    char canonical[64];
    if (!out || !outlen) { return -1; }
    if (!glob || strncmp(glob, "proto\\", 6) != 0) { return 1; }
    errno = 0;
    number = strtol(glob + 6, &end, 10);
    if (errno || end == glob + 6 || number < 0 || number > INT32_MAX ||
        strcmp(end, " - *.pro") != 0) { return 1; }
    snprintf(canonical, sizeof canonical, "proto\\%06d - *.pro", (int)number);
    if (strcmp(canonical, glob) != 0) { return 1; }
    if (!s->ready) {
        s->failed = 0;
        if (arc_vfs_enumerate(s->v, "proto\\*.pro", index_cb, s) != 0 || s->failed) {
            clear_index(s);
            return -1;  /* retry building on the next lookup */
        }
        s->ready = 1;
    }
    size_t prefix = strlen(canonical) - strlen("*.pro");
    canonical[prefix] = '\0';
    size_t lo = 0, hi = s->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(s->paths[mid], canonical) < 0) { lo = mid + 1; }
        else { hi = mid; }
    }
    if (lo == s->count || strncmp(s->paths[lo], canonical, prefix) != 0) {
        return 1;
    }
    if (strlen(s->paths[lo]) >= outlen) { return -1; }
    strcpy(out, s->paths[lo]);
    return 0;
}

arc_map_source arc_map_source_vfs(arc_vfs *v)
{
    arc_map_source s = {0};
    if (!v) { return s; }
    vfs_source *ctx = calloc(1, sizeof *ctx);
    if (!ctx) { return s; }
    ctx->v = v;
    s.ctx = ctx;
    s.read = vfs_read_cb;
    s.resolve = vfs_resolve_cb;
    s.exists = vfs_exists_cb;
    return s;
}

void arc_map_source_vfs_free(arc_map_source *source)
{
    if (!source || !source->ctx) { return; }
    vfs_source *s = source->ctx;
    clear_index(s);
    free(s);
    memset(source, 0, sizeof *source);
}
