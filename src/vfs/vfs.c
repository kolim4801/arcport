/* SPDX-License-Identifier: GPL-3.0-or-later */
/* VFS layer stack + overlay + lookup. See vfs.h and docs/spec/vfs-order.md.
 *
 * Index layout (B-050 / D-048): one compact index owns every resolved entry.
 *   - a string arena holds interned directory prefixes and unique basenames
 *     (interned, case-folded at insert) plus the loose filesystem paths;
 *   - a flat record array (one 20-byte vfs_rec per archive/loose entry,
 *     shadowed entries kept so the verify tool can still read every one) stores
 *     32-bit arena offsets and the raw read metadata (archive offset + sizes +
 *     flags + layer index), never pointers;
 *   - an open-addressing hash table (power-of-two, slot = record index + 1,
 *     0 = empty) maps a key to its winning (last-inserted, later-wins) record.
 * After an archive's entries are copied in, its parsed table is released with
 * dat_detach_index() so the per-archive index no longer counts toward RSS; the
 * record's (layer, offset, sizes, flags) is enough to read the payload lazily
 * through dat_read_raw(). Lookup remains O(1) average and resolution order
 * byte-identical (same insert order, same later-wins overwrite). The 8-byte
 * unique-key pairs and all retained capacities count toward index_bytes. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE  /* dirent, stat/S_ISDIR, strcasecmp under -std=c11 */
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "vfs/vfs.h"

#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* ------------------------------------------------------------------ *
 * Overlay order (SA-01 §4). Lower index = lower priority; a later layer
 * wins. The within-layer ordering choices tagged V1/V2/V3 are the open
 * spikes (docs/spec/vfs-order.md §6); they are isolated to this one place
 * and to build_layers() below so they can change once the original is
 * observed under Proton, without touching the reader.
 * ------------------------------------------------------------------ */
enum vfs_order {
    VFS_L_ROOT_DATS = 0, /* 1: root arcanum*.dat, ascending by name   (SPIKE V1) */
    VFS_L_TIG,           /* 2: tig.dat (TIG shell/UI art)                        */
    VFS_L_MODULE_DAT,    /* 3: modules/<m>.dat (active module base)              */
    VFS_L_MODULE_PATCH,  /* 4: modules/<m>.PATCHn, ascending n        (SPIKE V2) */
    VFS_L_MODULE_LOOSE,  /* 5: modules/<m>/ loose files                          */
    VFS_L_DATA_LOOSE     /* 6: data/ loose files (loose shadows archives, V3)    */
};

typedef enum { VFS_ARCHIVE = 0, VFS_LOOSE = 1 } vfs_kind;

typedef struct {
    vfs_kind     kind;
    char        *label;
    dat_archive *arc;      /* VFS_ARCHIVE (index detached after build) */
    char        *root;     /* VFS_LOOSE: filesystem directory */
    size_t       nentries; /* records owned by this layer (shadowed included) */
} vfs_layer;

/* One overlay record: 32-bit offsets + raw read metadata, no pointers. 20 B. */
typedef struct {
    uint32_t key_off;       /* index into keys[] (shared by shadowed entries) */
    uint32_t aux;           /* archive: data offset; loose: fs-path arena offset */
    uint32_t size_packed;   /* archive only */
    uint32_t size_unpacked; /* archive only */
    uint16_t flags;         /* archive only (low 16 bits; 0x2 = compressed) */
    uint8_t  layer;         /* index into layers[] (≤ 255, enforced) */
    uint8_t  kind;          /* vfs_kind */
} vfs_rec;

typedef struct { uint32_t dir, base; } vfs_key; /* arena offsets, 8 B/unique */

#define VFS_IDX_INIT_SLOTS 1024u

struct arc_vfs {
    vfs_layer *layers;   size_t nlayers, caplayers;

    /* compact index */
    char     *arena;  size_t arena_len, arena_cap;  /* interned keys + loose paths */
    vfs_rec  *recs;   size_t nrecs, caprecs;         /* all entries, shadowed incl. */
    uint32_t *table;  size_t nslots;                 /* open addressing, slot=idx+1 */
    vfs_key *keys; size_t capkeys;
    uint32_t *dirs; size_t ndirs, dirslots; /* build-only prefix hash */
    char **names; size_t names_bytes; /* optional stable entry_describe names */
    size_t    nunique;                               /* distinct keys = occupancy   */

    size_t     open_failures; /* recognized archives that failed to open */
    int        oom;           /* an index allocation failed during build */
    dat_stats  dat_anomalies; /* summed spec-tolerated oddities across archives */
};

/* ---- small string / path helpers ---- */

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) { memcpy(p, s, n); }
    return p;
}

static char *joinpath(const char *dir, const char *name)
{
    size_t dn = strlen(dir), nn = strlen(name);
    int sep = (dn && dir[dn - 1] != '/');
    char *p = malloc(dn + sep + nn + 1);
    if (!p) { return NULL; }
    memcpy(p, dir, dn);
    if (sep) { p[dn] = '/'; }
    memcpy(p + dn + sep, name, nn + 1);
    return p;
}

/* Normalise a virtual path into dst: lower-case, '/'->'\\', drop leading
 * separators. dst must hold strlen(src)+1. */
static void norm_key(char *dst, const char *src)
{
    while (*src == '/' || *src == '\\') { src++; }
    size_t i = 0;
    for (; src[i]; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c == '/') ? '\\' : (char)tolower(c);
    }
    dst[i] = '\0';
}

/* Case-insensitive lookup of a single child name in dir; returns full path, or
 * NULL if absent. A NULL return is ambiguous (not-found vs. allocation failure),
 * so when a match is found but the path allocation fails, *oom is set to 1 (left
 * untouched otherwise) — else a discovered layer would be dropped silently
 * instead of failing the build closed. CR finding. */
static char *find_child(const char *dir, const char *name, int *oom)
{
    DIR *d = opendir(dir);
    if (!d) { return NULL; }
    char *out = NULL;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strcasecmp(de->d_name, name) == 0) {
            out = joinpath(dir, de->d_name);
            if (!out && oom) { *oom = 1; }
            break;
        }
    }
    closedir(d);
    return out;
}

static int is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Like is_dir(), but rejects symlinks: lstat does not follow the final
 * component. Loose-layer roots and the modules/ directory are walked
 * recursively, so a symlinked root (e.g. install/data -> /external, or a
 * symlinked modules/) would index an out-of-install tree and break
 * containment. Use this to gate every directory we traverse. CR finding. */
static int is_real_dir(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* ---- compact index (FNV-1a hash, later-wins overlay) ---- */

static size_t hash_key(const char *s)
{
    size_t h = 1469598103934665603ULL;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 1099511628211ULL; }
    return h;
}

/* Append n bytes (including any NUL) to the arena; return the start offset.
 * Sets v->oom and returns 0 on failure — callers must re-check v->oom, since 0
 * is also a legitimate offset (only ever the very first insert). */
static uint32_t arena_add(arc_vfs *v, const char *s, size_t n)
{
    if (v->arena_len + n > 0xFFFFFFFFu) { v->oom = 1; return 0; }
    if (v->arena_len + n > v->arena_cap) {
        size_t nc = v->arena_cap ? v->arena_cap : 4096;
        while (nc < v->arena_len + n) { nc *= 2; }
        char *p = realloc(v->arena, nc);
        if (!p) { v->oom = 1; return 0; }
        v->arena = p; v->arena_cap = nc;
    }
    uint32_t off = (uint32_t)v->arena_len;
    if (n) { memcpy(v->arena + off, s, n); }
    v->arena_len += n;
    return off;
}

/* Hash/compare the two pieces as the original full key, without a temporary
 * allocation. Prefix includes its final separator; the empty prefix is valid. */
static size_t stored_hash(arc_vfs *v, uint32_t ki)
{
    const vfs_key *k = &v->keys[ki];
    size_t h = 1469598103934665603ULL;
    const char *parts[] = {v->arena + k->dir, v->arena + k->base};
    for (size_t i = 0; i < 2; i++) {
        for (const char *p = parts[i]; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ULL; }
    }
    return h;
}

static int key_equal(arc_vfs *v, uint32_t ki, const char *key)
{
    const vfs_key *k = &v->keys[ki];
    const char *dir = v->arena + k->dir;
    size_t n = strlen(dir);
    return strncmp(dir, key, n) == 0 && strcmp(v->arena + k->base, key + n) == 0;
}

static char *key_copy(arc_vfs *v, uint32_t ki)
{
    const vfs_key *k = &v->keys[ki];
    const char *dir = v->arena + k->dir, *base = v->arena + k->base;
    size_t dn = strlen(dir), bn = strlen(base) + 1;
    char *s = malloc(dn + bn);
    if (s) { memcpy(s, dir, dn); memcpy(s + dn, base, bn); }
    return s;
}

/* Prefix table exists only while building. Offset+1 leaves zero as empty. */
static uint32_t intern_dir(arc_vfs *v, const char *key, size_t n)
{
    if (!v->dirslots || (v->ndirs + 1) * 10 > v->dirslots * 7) {
        size_t ns = v->dirslots ? v->dirslots * 2 : 64;
        uint32_t *t = calloc(ns, sizeof *t);
        if (!t) { v->oom = 1; return 0; }
        for (size_t i = 0; i < v->dirslots; i++) {
            if (!v->dirs[i]) { continue; }
            size_t b = hash_key(v->arena + v->dirs[i] - 1) & (ns - 1);
            while (t[b]) { b = (b + 1) & (ns - 1); }
            t[b] = v->dirs[i];
        }
        free(v->dirs); v->dirs = t; v->dirslots = ns;
    }
    size_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)key[i]; h *= 1099511628211ULL; }
    size_t b = h & (v->dirslots - 1);
    while (v->dirs[b]) {
        const char *d = v->arena + v->dirs[b] - 1;
        if (strlen(d) == n && memcmp(d, key, n) == 0) { return v->dirs[b] - 1; }
        b = (b + 1) & (v->dirslots - 1);
    }
    uint32_t off = arena_add(v, key, n);
    arena_add(v, "", 1);
    if (!v->oom) { v->dirs[b] = off + 1; v->ndirs++; }
    return off;
}

/* Rehash into a table of double the slots. Iterates the current winners (the
 * occupied slots), so the later-wins resolution is preserved. On allocation
 * failure sets v->oom: a table that cannot grow would eventually fill and loop
 * forever on insert, so this must fail the build closed (CR finding analogue). */
static void table_grow(arc_vfs *v)
{
    size_t nn = v->nslots ? v->nslots * 2 : VFS_IDX_INIT_SLOTS;
    uint32_t *nt = calloc(nn, sizeof *nt);
    if (!nt) { v->oom = 1; return; }
    for (size_t i = 0; i < v->nslots; i++) {
        uint32_t slot = v->table[i];
        if (!slot) { continue; }
        size_t b = stored_hash(v, v->recs[slot - 1].key_off) & (nn - 1);
        while (nt[b]) { b = (b + 1) & (nn - 1); }
        nt[b] = slot;
    }
    free(v->table);
    v->table = nt;
    v->nslots = nn;
}

/* Insert one resolved entry. Called in layer/entry order, so a later insert for
 * the same key overwrites the table slot's winner (later-wins); the shadowed
 * record stays in the record array for the verify tool. loosepath != NULL marks
 * a loose entry (aux = its fs path, interned); otherwise aux = archive offset. */
static void idx_put(arc_vfs *v, const char *key, uint8_t kind, const char *loosepath,
                    uint32_t offset, uint32_t size_packed, uint32_t size_unpacked,
                    uint16_t flags, uint8_t layer)
{
    if (v->oom || v->nslots == 0) { return; }

    size_t mask = v->nslots - 1;
    size_t b = hash_key(key) & mask;
    uint32_t found = 0;
    while (v->table[b]) {
        if (key_equal(v, v->recs[v->table[b] - 1].key_off, key)) {
            found = v->table[b];
            break;
        }
        b = (b + 1) & mask;
    }

    uint32_t key_off;
    int is_new = 0;
    if (found) {
        key_off = v->recs[found - 1].key_off;  /* reuse the interned key */
    } else {
        if (v->nunique == v->capkeys) {
            size_t nc = v->capkeys ? v->capkeys * 2 : 1024;
            vfs_key *p = realloc(v->keys, nc * sizeof *p);
            if (!p) { v->oom = 1; return; }
            v->keys = p; v->capkeys = nc;
        }
        const char *sep = strrchr(key, '\\');
        size_t dn = sep ? (size_t)(sep - key) + 1 : 0;
        uint32_t dir = intern_dir(v, key, dn);
        uint32_t base = arena_add(v, key + dn, strlen(key + dn) + 1);
        if (v->oom) { return; }
        key_off = (uint32_t)v->nunique;
        v->keys[key_off] = (vfs_key){dir, base};
        is_new = 1;
    }

    uint32_t aux = offset;
    if (loosepath) {
        aux = arena_add(v, loosepath, strlen(loosepath) + 1); /* key_off stays valid */
        if (v->oom) { return; }
    }

    if (v->nrecs == v->caprecs) {
        size_t nc = v->caprecs ? v->caprecs * 2 : 1024;
        vfs_rec *p = realloc(v->recs, nc * sizeof *p);
        if (!p) { v->oom = 1; return; }
        v->recs = p; v->caprecs = nc;
    }
    uint32_t ri = (uint32_t)v->nrecs;
    vfs_rec *r = &v->recs[ri];
    r->key_off = key_off;
    r->aux = aux;
    r->size_packed = size_packed;
    r->size_unpacked = size_unpacked;
    r->flags = flags;
    r->layer = layer;
    r->kind = kind;
    v->nrecs++;
    v->layers[layer].nentries++;

    v->table[b] = ri + 1;  /* winner: empty slot (new) or the matched key (override) */
    if (is_new) {
        v->nunique++;
        if (v->nunique * 10 > v->nslots * 7) { table_grow(v); } /* keep load ≤ 0.7 */
    }
}

/* Lookup by already-normalised key. Returns record index + 1, or 0 if absent. */
static uint32_t idx_get(arc_vfs *v, const char *key)
{
    if (!v->table || v->nslots == 0) { return 0; }
    size_t mask = v->nslots - 1;
    size_t b = hash_key(key) & mask;
    while (v->table[b]) {
        if (key_equal(v, v->recs[v->table[b] - 1].key_off, key)) {
            return v->table[b];
        }
        b = (b + 1) & mask;
    }
    return 0;
}

/* ---- layer registration ---- */

static vfs_layer *add_layer(arc_vfs *v)
{
    if (v->nlayers >= 255) { v->oom = 1; return NULL; } /* layer idx must fit u8 */
    if (v->nlayers == v->caplayers) {
        size_t cap = v->caplayers ? v->caplayers * 2 : 8;
        vfs_layer *p = realloc(v->layers, cap * sizeof *p);
        if (!p) { v->oom = 1; return NULL; }
        v->layers = p; v->caplayers = cap;
    }
    vfs_layer *l = &v->layers[v->nlayers++];
    memset(l, 0, sizeof *l);
    return l;
}

static void add_archive_layer(arc_vfs *v, const char *path, const char *label)
{
    char err[128];
    int oom = 0;
    dat_archive *a = dat_open_ex(path, err, sizeof err, &oom);
    if (!a) {
        if (oom) {
            /* An allocation failure is transient, not a property of the archive.
             * Counting it as an open failure and continuing would hand back an
             * overlay that silently resolves this archive's files to older,
             * lower-priority content. Fail the whole build closed instead, so
             * arc_vfs_open() surfaces a typed out-of-memory error. CR finding. */
            v->oom = 1;
            return;
        }
        /* A recognized archive that won't open is a defect, not an absent layer:
         * record it so verify can fail. ls/cat still proceed with the rest. */
        v->open_failures++;
        fprintf(stderr, "vfs: skipping %s: %s\n", path, err);
        return;
    }
    vfs_layer *l = add_layer(v);
    if (!l) { dat_close(a); return; }
    uint8_t layer_idx = (uint8_t)(v->nlayers - 1);
    l->kind = VFS_ARCHIVE; l->arc = a; l->label = dupstr(label);
    if (!l->label) { v->oom = 1; }
    for (size_t i = 0; i < dat_count(a); i++) {
        const dat_entry *e = dat_at(a, i);
        idx_put(v, e->name, VFS_ARCHIVE, NULL,
                (uint32_t)e->offset, (uint32_t)e->size_packed,
                (uint32_t)e->size_unpacked, (uint16_t)e->flags, layer_idx);
    }
    dat_stats st = dat_stats_of(a);
    v->dat_anomalies.names_unterminated += st.names_unterminated;
    v->dat_anomalies.flags_unexpected   += st.flags_unexpected;

    /* Every entry is now copied into the compact index; release the archive's
     * parsed table + name arena. The read handle (fp + geometry) stays so
     * arc_vfs_read()/verify can still inflate payloads via dat_read_raw(). This
     * is the bulk of the B-050 saving (per-archive names + entry structs). */
    dat_detach_index(a);
}

/* Recursively register a loose directory tree under the layer's root. Virtual
 * path = backslash path relative to root, normalised. */
static void walk_loose(arc_vfs *v, const char *root, const char *sub, uint8_t layer)
{
    char *dir = sub[0] ? joinpath(root, sub) : dupstr(root);
    /* Every allocation failure below sets v->oom: a silently dropped file would
     * leave an archive version exposed in place of its loose override, so the
     * build must fail-closed rather than hand back an incomplete overlay. */
    if (!dir) { v->oom = 1; return; }
    DIR *d = opendir(dir);
    if (!d) { free(dir); return; }
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) { continue; }
        char *rel = sub[0] ? joinpath(sub, de->d_name) : dupstr(de->d_name);
        char *full = joinpath(dir, de->d_name);
        if (!rel || !full) { v->oom = 1; free(rel); free(full); continue; }
        /* lstat, not stat: a directory symlink can point at an ancestor or
         * outside the install and would recurse until a resource limit hit,
         * silently yielding a partial VFS; a file symlink could likewise
         * escape containment. Skip symlinks entirely and index only real
         * directories and regular files. CR finding. */
        struct stat st;
        if (lstat(full, &st) != 0 || S_ISLNK(st.st_mode)) {
            /* unreadable or a symlink: skip (containment + no cycles) */
        } else if (S_ISDIR(st.st_mode)) {
            walk_loose(v, root, rel, layer);
        } else if (S_ISREG(st.st_mode)) {
            char *key = malloc(strlen(rel) + 1);
            if (key) { norm_key(key, rel); idx_put(v, key, VFS_LOOSE, full, 0, 0, 0, 0, layer); free(key); }
            else { v->oom = 1; }
        }
        free(rel); free(full);
    }
    closedir(d);
    free(dir);
}

static void add_loose_layer(arc_vfs *v, const char *root, const char *label)
{
    /* is_real_dir, not is_dir: a symlinked root (install/data -> /external)
     * would otherwise be walked and index an out-of-install tree. CR finding. */
    if (!root || !is_real_dir(root)) { return; }
    vfs_layer *l = add_layer(v);
    if (!l) { return; }
    uint8_t layer_idx = (uint8_t)(v->nlayers - 1);
    l->kind = VFS_LOOSE; l->root = dupstr(root); l->label = dupstr(label);
    if (!l->root || !l->label) { v->oom = 1; }
    walk_loose(v, root, "", layer_idx);
}

/* ---- directory scans for the root/patch layers ---- */

typedef struct { char **names; size_t n, cap; } namelist;

/* Returns 0 on allocation failure (nothing stored), 1 otherwise. Never stores a
 * NULL name: a NULL would crash the later qsort/joinpath that assume each slot
 * is a valid string (CR finding). */
static int nl_push(namelist *nl, const char *s)
{
    if (nl->n == nl->cap) {
        size_t cap = nl->cap ? nl->cap * 2 : 16;
        char **p = realloc(nl->names, cap * sizeof *p);
        if (!p) { return 0; }
        nl->names = p; nl->cap = cap;
    }
    char *dup = dupstr(s);
    if (!dup) { return 0; }
    nl->names[nl->n++] = dup;
    return 1;
}

static void nl_free(namelist *nl)
{
    for (size_t i = 0; i < nl->n; i++) { free(nl->names[i]); }
    free(nl->names);
}

static int cmp_ci(const void *a, const void *b)
{
    return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

/* Iterative '*'/'?' wildcard match; pat and str are both already normalised
 * (lower-case, backslash), so a plain char compare is case-insensitive. */
static int glob_match(const char *pat, const char *str)
{
    const char *star = NULL, *ss = NULL;
    while (*str) {
        if (*pat == '?' || *pat == *str) { pat++; str++; }
        else if (*pat == '*') { star = pat++; ss = str; }
        else if (star) { pat = star + 1; str = ++ss; }
        else { return 0; }
    }
    while (*pat == '*') { pat++; }
    return *pat == '\0';
}

static int ends_with_ci(const char *s, const char *suf)
{
    size_t ls = strlen(s), lf = strlen(suf);
    return ls >= lf && strcasecmp(s + ls - lf, suf) == 0;
}

static int starts_with_ci(const char *s, const char *pre)
{
    size_t lp = strlen(pre);
    return strncasecmp(s, pre, lp) == 0;
}

/* Return the n in "<module>.patchN" (lower-cased), or -1 if it does not match. */
static long patch_number(const char *fname, const char *module)
{
    char pre[256];
    snprintf(pre, sizeof pre, "%s.patch", module);
    if (!starts_with_ci(fname, pre)) { return -1; }
    const char *digits = fname + strlen(pre);
    if (!*digits) { return -1; }
    for (const char *p = digits; *p; p++) { if (!isdigit((unsigned char)*p)) { return -1; } }
    return strtol(digits, NULL, 10);
}

static void build_layers(arc_vfs *v, const char *install_dir)
{
    const char *module = getenv("ARCPORT_MODULE");
    if (!module || !*module) { module = "Arcanum"; }

    /* Layer 1: root arcanum*.dat, ascending by name (SPIKE V1). */
    {
        namelist nl = {0};
        DIR *d = opendir(install_dir);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (starts_with_ci(de->d_name, "arcanum") && ends_with_ci(de->d_name, ".dat")) {
                    if (!nl_push(&nl, de->d_name)) { v->oom = 1; }
                }
            }
            closedir(d);
        }
        if (nl.n > 1) { qsort(nl.names, nl.n, sizeof *nl.names, cmp_ci); }
        for (size_t i = 0; i < nl.n; i++) {
            char *path = joinpath(install_dir, nl.names[i]);
            char label[300];
            snprintf(label, sizeof label, "root:%s", nl.names[i]);
            if (path) { add_archive_layer(v, path, label); free(path); }
            else { v->oom = 1; }
        }
        nl_free(&nl);
    }

    /* Layer 2: tig.dat. */
    {
        char *tig = find_child(install_dir, "tig.dat", &v->oom);
        if (tig) { add_archive_layer(v, tig, "tig:tig.dat"); free(tig); }
    }

    /* Layers 3-5 live under modules/. A symlinked modules/ would place every
     * layer below it outside the install, so refuse to traverse one. CR finding. */
    char *mdir = find_child(install_dir, "modules", &v->oom);
    if (mdir && is_real_dir(mdir)) {
        /* Layer 3: modules/<m>.dat. */
        {
            char base[300];
            snprintf(base, sizeof base, "%s.dat", module);
            char *p = find_child(mdir, base, &v->oom);
            if (p) {
                char label[320];
                snprintf(label, sizeof label, "module:%s.dat", module);
                add_archive_layer(v, p, label);
                free(p);
            }
        }
        /* Layer 4: modules/<m>.PATCHn, ascending n (SPIKE V2). */
        {
            typedef struct { long n; char *name; } patchrec;
            patchrec *pr = NULL; size_t npr = 0, cappr = 0;
            DIR *d = opendir(mdir);
            if (d) {
                struct dirent *de;
                while ((de = readdir(d))) {
                    long n = patch_number(de->d_name, module);
                    if (n < 0) { continue; }
                    if (npr == cappr) {
                        size_t cap = cappr ? cappr * 2 : 8;
                        patchrec *q = realloc(pr, cap * sizeof *q);
                        if (!q) { v->oom = 1; break; }
                        pr = q; cappr = cap;
                    }
                    /* Skip (don't store a NULL name): the sort and joinpath
                     * below assume every pr[i].name is a valid string. */
                    char *nm = dupstr(de->d_name);
                    if (!nm) { v->oom = 1; continue; }
                    pr[npr].n = n; pr[npr].name = nm; npr++;
                }
                closedir(d);
            }
            for (size_t i = 0; i + 1 < npr; i++) { /* ascending by n (small list) */
                for (size_t j = i + 1; j < npr; j++) {
                    if (pr[j].n < pr[i].n) { patchrec t = pr[i]; pr[i] = pr[j]; pr[j] = t; }
                }
            }
            for (size_t i = 0; i < npr; i++) {
                char *path = joinpath(mdir, pr[i].name);
                char label[320];
                snprintf(label, sizeof label, "patch:%s", pr[i].name);
                if (path) { add_archive_layer(v, path, label); free(path); }
                else { v->oom = 1; }
                free(pr[i].name);
            }
            free(pr);
        }
        /* Layer 5: modules/<m>/ loose files. is_real_dir keeps a symlinked
         * modules/<m> from being labelled and walked; add_loose_layer re-checks
         * it as the authoritative gate. */
        {
            char *mloose = find_child(mdir, module, &v->oom);
            if (mloose && is_real_dir(mloose)) {
                char label[320];
                snprintf(label, sizeof label, "loose:modules/%s", module);
                add_loose_layer(v, mloose, label);
            }
            free(mloose);
        }
    }
    free(mdir);

    /* Layer 6: data/ loose files (loose shadows archives, SPIKE V3). */
    {
        char *data = find_child(install_dir, "data", &v->oom);
        if (data) { add_loose_layer(v, data, "loose:data"); free(data); }
    }
}

/* ---- public API ---- */

arc_vfs *arc_vfs_open(const char *install_dir, char *err, size_t errlen)
{
    if (!install_dir || !is_dir(install_dir)) {
        if (err && errlen) { snprintf(err, errlen, "install dir not found"); }
        return NULL;
    }
    arc_vfs *v = calloc(1, sizeof *v);
    if (!v) { if (err && errlen) { snprintf(err, errlen, "out of memory"); } return NULL; }
    v->nslots = VFS_IDX_INIT_SLOTS;
    v->table = calloc(v->nslots, sizeof *v->table);
    if (!v->table) { free(v); if (err && errlen) { snprintf(err, errlen, "out of memory"); } return NULL; }
    build_layers(v, install_dir);
    if (v->oom) {
        /* An index allocation failed mid-build. Rather than hand back a VFS
         * silently missing files (or holding a stranded node), fail the open
         * so the caller can surface it. CR finding. */
        arc_vfs_close(v);
        if (err && errlen) { snprintf(err, errlen, "out of memory"); }
        return NULL;
    }
    free(v->dirs); v->dirs = NULL; v->dirslots = 0;
    if (v->nunique && v->nunique < v->capkeys) {
        vfs_key *p = realloc(v->keys, v->nunique * sizeof *p);
        if (p) { v->keys = p; v->capkeys = v->nunique; }
    }
    /* Shrink the arena + record array to fit (non-fatal if the realloc fails):
     * the build grows them in power-of-two steps, so trimming the tail returns
     * the slack to the allocator and tightens the reported footprint. */
    if (v->arena_len && v->arena_len < v->arena_cap) {
        char *p = realloc(v->arena, v->arena_len);
        if (p) { v->arena = p; v->arena_cap = v->arena_len; }
    }
    if (v->nrecs && v->nrecs < v->caprecs) {
        vfs_rec *p = realloc(v->recs, v->nrecs * sizeof *p);
        if (p) { v->recs = p; v->caprecs = v->nrecs; }
    }
    return v;
}

void arc_vfs_close(arc_vfs *v)
{
    if (!v) { return; }
    if (v->names) {
        for (size_t i = 0; i < v->nunique; i++) { free(v->names[i]); }
    }
    free(v->names);
    free(v->keys);
    free(v->dirs);
    free(v->arena);
    free(v->recs);
    free(v->table);
    for (size_t i = 0; i < v->nlayers; i++) {
        if (v->layers[i].kind == VFS_ARCHIVE) { dat_close(v->layers[i].arc); }
        free(v->layers[i].root);
        free(v->layers[i].label);
    }
    free(v->layers);
    free(v);
}

int arc_vfs_exists(arc_vfs *v, const char *path)
{
    if (!v || !path) { return 0; }
    char *key = malloc(strlen(path) + 1);
    if (!key) { return 0; }
    norm_key(key, path);
    int ok = idx_get(v, key) != 0;
    free(key);
    return ok;
}

static void *read_loose(const char *path, size_t *size_out, char *err, size_t errlen)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) { if (err && errlen) { snprintf(err, errlen, "cannot open loose file"); } return NULL; }
    long sz;
    if (fseek(fp, 0, SEEK_END) != 0 || (sz = ftell(fp)) < 0) {
        if (err && errlen) { snprintf(err, errlen, "cannot size loose file"); } fclose(fp); return NULL;
    }
    rewind(fp);
    void *buf = malloc(sz ? (size_t)sz : 1);
    if (!buf) { if (err && errlen) { snprintf(err, errlen, "out of memory"); } fclose(fp); return NULL; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        if (err && errlen) { snprintf(err, errlen, "cannot read loose file"); } free(buf); fclose(fp); return NULL;
    }
    fclose(fp);
    if (size_out) { *size_out = (size_t)sz; }
    return buf;
}

/* Read the payload for record r (archive via dat_read_raw, loose via the file). */
static void *read_record(arc_vfs *v, const vfs_rec *r, size_t *size_out, char *err, size_t errlen)
{
    if (r->kind == VFS_LOOSE) { return read_loose(v->arena + r->aux, size_out, err, errlen); }

    dat_archive *a = v->layers[r->layer].arc;
    size_t sz = (size_t)r->size_unpacked;
    void *buf = malloc(sz ? sz : 1);
    if (!buf) { if (err && errlen) { snprintf(err, errlen, "out of memory"); } return NULL; }
    if (dat_read_raw(a, (int32_t)r->aux, (int32_t)r->size_packed, (int32_t)r->size_unpacked,
                     r->flags, buf, sz, err, errlen) != 0) {
        free(buf); return NULL;
    }
    if (size_out) { *size_out = sz; }
    return buf;
}

void *arc_vfs_read(arc_vfs *v, const char *path, size_t *size_out, char *err, size_t errlen)
{
    if (!v || !path) { if (err && errlen) { snprintf(err, errlen, "bad argument"); } return NULL; }
    char *key = malloc(strlen(path) + 1);
    if (!key) { if (err && errlen) { snprintf(err, errlen, "out of memory"); } return NULL; }
    norm_key(key, path);
    uint32_t s = idx_get(v, key);
    free(key);
    if (!s) { if (err && errlen) { snprintf(err, errlen, "not found"); } return NULL; }
    return read_record(v, &v->recs[s - 1], size_out, err, errlen);
}

/* ---- enumerate ---- */

int arc_vfs_enumerate(arc_vfs *v, const char *glob, arc_vfs_cb cb, void *user)
{
    if (!v || !cb) { return 0; }
    char **keys = malloc((v->nunique ? v->nunique : 1) * sizeof *keys);
    if (!keys) { return -1; }
    size_t k = 0;
    for (size_t i = 0; i < v->nslots; i++) {
        if (v->table[i]) {
            keys[k] = key_copy(v, v->recs[v->table[i] - 1].key_off);
            if (!keys[k]) {
                while (k) { free(keys[--k]); }
                free(keys); return -1;
            }
            k++;
        }
    }
    qsort(keys, k, sizeof *keys, cmp_ci);

    char *g = NULL;
    if (glob) {
        g = malloc(strlen(glob) + 1);
        if (!g) {
            for (size_t i = 0; i < k; i++) { free(keys[i]); }
            free(keys); return -1;
        }
        norm_key(g, glob);
    }

    for (size_t i = 0; i < k; i++) {
        if (g && !glob_match(g, keys[i])) { continue; }
        if (cb(keys[i], user)) { break; }
    }
    free(g);
    for (size_t i = 0; i < k; i++) { free(keys[i]); }
    free(keys);
    return 0;
}

/* ---- stats / layer access ---- */

size_t arc_vfs_file_count(arc_vfs *v) { return v ? v->nunique : 0; }
size_t arc_vfs_layer_count(arc_vfs *v) { return v ? v->nlayers : 0; }
size_t arc_vfs_open_failures(arc_vfs *v) { return v ? v->open_failures : 0; }
size_t arc_vfs_entry_count(arc_vfs *v) { return v ? v->nrecs : 0; }
size_t arc_vfs_arena_bytes(arc_vfs *v) { return v ? v->arena_cap : 0; }
size_t arc_vfs_keys_bytes(arc_vfs *v) { return v ? v->capkeys * sizeof(vfs_key) : 0; }
size_t arc_vfs_table_bytes(arc_vfs *v) { return v ? v->nslots * sizeof(uint32_t) : 0; }
size_t arc_vfs_records_bytes(arc_vfs *v) { return v ? v->caprecs * sizeof(vfs_rec) : 0; }

size_t arc_vfs_layer_entry_count(arc_vfs *v, size_t i)
{
    return (v && i < v->nlayers) ? v->layers[i].nentries : 0;
}

dat_stats arc_vfs_dat_stats(arc_vfs *v)
{
    dat_stats z = { 0, 0 };
    return v ? v->dat_anomalies : z;
}

size_t arc_vfs_index_bytes(arc_vfs *v)
{
    if (!v) { return 0; }
    size_t total = sizeof *v;
    total += v->caplayers * sizeof(vfs_layer);
    total += v->arena_cap;
    total += v->capkeys * sizeof(vfs_key);
    total += v->dirslots * sizeof(uint32_t);
    total += v->names_bytes;
    total += v->caprecs * sizeof(vfs_rec);
    total += v->nslots * sizeof(uint32_t);
    for (size_t i = 0; i < v->nlayers; i++) {
        if (v->layers[i].kind == VFS_ARCHIVE) { total += dat_index_bytes(v->layers[i].arc); }
        if (v->layers[i].root)  { total += strlen(v->layers[i].root) + 1; }
        if (v->layers[i].label) { total += strlen(v->layers[i].label) + 1; }
    }
    return total;
}

int arc_vfs_entry_describe(arc_vfs *v, size_t i, const char **name,
                           const char **layer_label, int *is_loose)
{
    if (!v || i >= v->nrecs) { return -1; }
    const vfs_rec *r = &v->recs[i];
    if (name) {
        /* Preserve the API's stable-until-close pointer contract, but only
         * materialise names explicitly requested by diagnostic callers. */
        if (!v->names) {
            v->names = calloc(v->nunique, sizeof *v->names);
            if (!v->names) { *name = NULL; return -1; }
            v->names_bytes += v->nunique * sizeof *v->names;
        }
        if (!v->names[r->key_off]) {
            char *s = key_copy(v, r->key_off);
            if (!s) { *name = NULL; return -1; }
            v->names[r->key_off] = s;
            v->names_bytes += strlen(s) + 1;
        }
        *name = v->names[r->key_off];
    }
    if (layer_label) { *layer_label = v->layers[r->layer].label; }
    if (is_loose)    { *is_loose = (r->kind == VFS_LOOSE); }
    return 0;
}

void *arc_vfs_entry_read(arc_vfs *v, size_t i, size_t *size_out, char *err, size_t errlen)
{
    if (!v || i >= v->nrecs) { if (err && errlen) { snprintf(err, errlen, "bad index"); } return NULL; }
    return read_record(v, &v->recs[i], size_out, err, errlen);
}

dat_archive *arc_vfs_layer_archive(arc_vfs *v, size_t i, const char **label)
{
    if (!v || i >= v->nlayers || v->layers[i].kind != VFS_ARCHIVE) { return NULL; }
    if (label) { *label = v->layers[i].label; }
    return v->layers[i].arc;
}

const char *arc_vfs_layer_label(arc_vfs *v, size_t i)
{
    return (v && i < v->nlayers) ? v->layers[i].label : NULL;
}
