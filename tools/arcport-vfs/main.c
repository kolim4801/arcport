/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-vfs: inspect an Arcanum install through the VFS (B-004).
 *
 *   arcport-vfs verify <install_dir>      open every layer, print stats, then
 *                                         read+inflate every entry once and
 *                                         check its unpacked size.
 *   arcport-vfs stats  <install_dir>      compact-index footprint only (B-050):
 *                                         entries, unique, arena/table/records
 *                                         bytes, total index bytes.
 *   arcport-vfs ls     <install_dir> [glob]
 *   arcport-vfs cat    <install_dir> <path>
 *
 * Exits nonzero on any error (verify) or if the path is missing (cat). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vfs/vfs.h"
#include "vfs/dat.h"

static int usage(void)
{
    fprintf(stderr,
        "usage: arcport-vfs verify <install_dir>\n"
        "       arcport-vfs stats  <install_dir>\n"
        "       arcport-vfs ls     <install_dir> [glob]\n"
        "       arcport-vfs cat    <install_dir> <path>\n");
    return 2;
}

static void print_layers(arc_vfs *v)
{
    size_t nlayers = arc_vfs_layer_count(v);
    printf("layers (%zu), in overlay order (later wins):\n", nlayers);
    for (size_t i = 0; i < nlayers; i++) {
        const char *label = NULL;
        dat_archive *a = arc_vfs_layer_archive(v, i, &label);
        if (!label) { label = arc_vfs_layer_label(v, i); }
        printf("  [%2zu] %-28s %8zu entries%s\n", i, label ? label : "?",
               arc_vfs_layer_entry_count(v, i), a ? "" : "  (loose dir)");
    }
}

static int cmd_verify(const char *dir)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
    if (!v) { fprintf(stderr, "arcport-vfs: %s: %s\n", dir, err); return 1; }

    print_layers(v);
    printf("unique files : %zu\n", arc_vfs_file_count(v));
    printf("entries      : %zu (shadowed included)\n", arc_vfs_entry_count(v));
    printf("index memory : %zu bytes (%.2f MiB)\n",
           arc_vfs_index_bytes(v), arc_vfs_index_bytes(v) / (1024.0 * 1024.0));

    /* Read + inflate every entry once (shadowed included, as when the per-archive
     * tables were walked directly); verify the unpacked size. */
    size_t ok = 0, bad = 0, n = arc_vfs_entry_count(v);
    unsigned long long total_bytes = 0;
    for (size_t i = 0; i < n; i++) {
        const char *name = NULL, *label = NULL;
        size_t sz = 0;
        void *buf = arc_vfs_entry_read(v, i, &sz, err, sizeof err);
        if (!buf) {
            arc_vfs_entry_describe(v, i, &name, &label, NULL);
            fprintf(stderr, "FAIL %s!%s: %s\n", label ? label : "?", name ? name : "?", err);
            bad++;
        } else {
            ok++;
            total_bytes += sz;
            free(buf);
        }
    }
    printf("entries read : %zu ok, %zu failed, %llu bytes inflated\n", ok, bad, total_bytes);
    dat_stats anom = arc_vfs_dat_stats(v);
    if (anom.names_unterminated || anom.flags_unexpected) {
        /* Spec-tolerated, not a verify failure: SA-01 does not define these as
         * corrupt (vfs-order.md §6 V6/V7). Surfaced so the real-data run can
         * quantify them for the spec team. */
        printf("anomalies    : %zu name field(s) without a NUL, %zu entr(y/ies) "
               "with unexpected flags (spec-tolerated; see vfs-order.md §6)\n",
               anom.names_unterminated, anom.flags_unexpected);
    }
    size_t open_failures = arc_vfs_open_failures(v);
    if (open_failures) {
        printf("archives     : %zu recognized archive(s) failed to open\n", open_failures);
    }
    size_t nlayers = arc_vfs_layer_count(v);
    arc_vfs_close(v);
    if (nlayers == 0) {
        fprintf(stderr, "arcport-vfs: %s: no archive or loose layers found\n", dir);
    }
    if (bad || open_failures || nlayers == 0) { printf("verify: FAIL\n"); return 1; }
    printf("verify: OK\n");
    return 0;
}

/* Compact-index footprint report (B-050/D-048). Lets the real-data run re-measure
 * the index on Ziji's install (B-059) without reading every payload. */
static int cmd_stats(const char *dir)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
    if (!v) { fprintf(stderr, "arcport-vfs: %s: %s\n", dir, err); return 1; }

    size_t total = arc_vfs_index_bytes(v);
    print_layers(v);
    printf("entries      : %zu\n", arc_vfs_entry_count(v));
    printf("unique       : %zu\n", arc_vfs_file_count(v));
    printf("arena  bytes : %zu\n", arc_vfs_arena_bytes(v));
    printf("keys   bytes : %zu\n", arc_vfs_keys_bytes(v));
    printf("table  bytes : %zu\n", arc_vfs_table_bytes(v));
    printf("records bytes: %zu\n", arc_vfs_records_bytes(v));
    printf("index  bytes : %zu (%.2f MiB)\n", total, total / (1024.0 * 1024.0));
    size_t nlayers = arc_vfs_layer_count(v);
    arc_vfs_close(v);
    if (nlayers == 0) {
        fprintf(stderr, "arcport-vfs: %s: no archive or loose layers found\n", dir);
        return 1;
    }
    return 0;
}

static int ls_cb(const char *path, void *user)
{
    (void)user;
    puts(path);
    return 0;
}

static int cmd_ls(const char *dir, const char *glob)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
    if (!v) { fprintf(stderr, "arcport-vfs: %s: %s\n", dir, err); return 1; }
    arc_vfs_enumerate(v, glob, ls_cb, NULL);
    arc_vfs_close(v);
    return 0;
}

static int cmd_cat(const char *dir, const char *path)
{
    char err[256];
    arc_vfs *v = arc_vfs_open(dir, err, sizeof err);
    if (!v) { fprintf(stderr, "arcport-vfs: %s: %s\n", dir, err); return 1; }
    size_t sz = 0;
    void *buf = arc_vfs_read(v, path, &sz, err, sizeof err);
    if (!buf) { fprintf(stderr, "arcport-vfs: %s: %s\n", path, err); arc_vfs_close(v); return 1; }
    int rc = 0;
    if (fwrite(buf, 1, sz, stdout) != sz || fflush(stdout) != 0) {
        fprintf(stderr, "arcport-vfs: stdout write failed\n");
        rc = 1;
    }
    free(buf);
    arc_vfs_close(v);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc < 3) { return usage(); }
    if (strcmp(argv[1], "verify") == 0 && argc == 3) { return cmd_verify(argv[2]); }
    if (strcmp(argv[1], "stats") == 0 && argc == 3) { return cmd_stats(argv[2]); }
    if (strcmp(argv[1], "ls") == 0 && (argc == 3 || argc == 4)) {
        return cmd_ls(argv[2], argc == 4 ? argv[3] : NULL);
    }
    if (strcmp(argv[1], "cat") == 0 && argc == 4) { return cmd_cat(argv[2], argv[3]); }
    return usage();
}
