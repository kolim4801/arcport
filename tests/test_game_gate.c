/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L /* popen/pclose/mkdir under strict C11 */
/* ARC-17 (audit #14): headless --game APP-level integration gate.
 *
 * Drives the real arcport binary (not library code) headless through
 * --game/--start-state scenarios via --input-script on the shared SYNTHETIC
 * install fixture (tests/synthetic_install.h — LEGAL §3: zero game bytes):
 *
 *   S1 chargen     charselect -> ENTER chain -> INGAME + auto Virgil dialogue
 *                  (front-end menus + character application + dialogue runner)
 *   S2 first map   ingame movement script -> the session's tracked walker
 *                  (the COMPANION: the walk input drives companion
 *                  step-booking in the live path) leaves its start tile,
 *                  p2_tile_steps > 0, while the PC stays pinned on the
 *                  crash-site spawn tile; whole run replayed twice,
 *                  [stats]/[game] lines must be byte-identical (determinism
 *                  pin)
 *   S3 save/load   ingame -> top-bar SAV click -> slot 0 write -> LOD click ->
 *                  slot 0 load -> back INGAME; a slot file must exist on disk
 *   S4 travel      worldmap start state -> open (world_map=1), M closes it
 *                  (world-map UI path; arc_wm travel engine is covered by the
 *                  travel ctests — the app gate pins the UI wiring)
 *
 * Every scenario asserts exit code 0 and a [stats] line (B-114 contract).
 * Skips when the arcport binary was built without SDL: the --game replay
 * path is SDL-gated in main.c and would silently fall back to the plain
 * realmap replay (no [game] lines). ARC-35: a skip never counts as passed —
 * the skip exits GAME_GATE_SKIP_RC, which CTest maps to a "Skipped" verdict
 * via the SKIP_RETURN_CODE test property (CMakeLists.txt); the release
 * verification run (tools/ci-local.sh) exports ARCPORT_GAME_GATE_STRICT=1
 * (any non-empty value) and thereby turns the very same situation into a
 * hard failure; an empty value keeps the plain skip semantics. ci presets
 * build with SDL, so the gate runs in full on CI machines.
 *
 * No paths, map names or user directories are printed on failure — only
 * scenario tags and field keys (LEGAL.md §4).
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <unistd.h>

#include "synthetic_install.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; \
} } while (0)

/* Local pins for the arc_game_screen enum (main.c): the gate asserts APP
 * state, so the screen ids are pinned here; a renumbering is a behaviour
 * change the gate must catch, not silently absorb. */
#define PIN_SCREEN_INGAME 6
#define PIN_SCREEN_LOAD_MENU 8

/* ARC-35: dedicated exit code for the probed no-SDL skip. CTest declares the
 * matching SKIP_RETURN_CODE so the gate shows up as "Skipped" instead of
 * silently passing; ARCPORT_GAME_GATE_STRICT (release gate) overrides this
 * to a hard failure. Kept in sync with set_tests_properties(game_gate ...)
 * in CMakeLists.txt — the 42 is pinned by tests/game-gate-skip-contract.sh. */
#ifndef GAME_GATE_SKIP_RC
#define GAME_GATE_SKIP_RC 42
#endif

static char out[131072];

/* Appends shell-single-quoted `s` to cmd (safe for paths with spaces or
 * metacharacters — popen runs a shell, so every argument is quoted). */
static int append_quoted(char *cmd, size_t cap, size_t *n, const char *s)
{
    if (*n + 3 >= cap) { return -1; }
    cmd[(*n)++] = '\'';
    for (; *s; s++) {
        if (*s == '\'') {
            /* close quote, quoted apostrophe, reopen */
            if (*n + 4 >= cap) { return -1; }
            cmd[(*n)++] = '\''; cmd[(*n)++] = '\\';
            cmd[(*n)++] = '\''; cmd[(*n)++] = '\'';
        } else {
            if (*n + 1 >= cap) { return -1; }
            cmd[(*n)++] = *s;
        }
    }
    if (*n + 2 >= cap) { return -1; }
    cmd[(*n)++] = '\'';
    cmd[*n] = '\0';
    return 0;
}

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f) { return; }
    fputs(text, f);
    fclose(f);
}


/* Runs arcport with argv-style args (NULL-terminated), captures stdout into
 * `out`, returns the exit status, -1 on pipe/overflow trouble. A missing or
 * non-executable binary is a hard gate failure (checked in main upfront, so
 * a popen shell 127 can never masquerade as anything else). */
static int run_arcport(const char *const *argv)
{
    const char *bin = getenv("ARCPORT_BIN");
    if (!bin || !*bin) { bin = "./arcport"; }
    char cmd[4096];
    size_t n = 0;
    cmd[0] = '\0';
    if (append_quoted(cmd, sizeof cmd, &n, bin) != 0) { return -1; }
    for (const char *const *a = argv; *a; a++) {
        if (n + 1 >= sizeof cmd) { return -1; }
        cmd[n++] = ' ';
        if (append_quoted(cmd, sizeof cmd, &n, *a) != 0) { return -1; }
    }
    if (n + 12 >= sizeof cmd) { return -1; }
    memcpy(cmd + n, " 2>/dev/null", 12);
    n += 12;
    cmd[n] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) { return -1; }
    /* Drain to EOF, keeping the TAIL of the output (the [stats]/[game]
     * lines print at the END of a run). Never stop reading on a full
     * buffer — a blocked child on a full pipe would deadlock pclose. */
    size_t got = 0;
    for (;;) {
        if (got == sizeof out - 1) {
            /* drop the front half, keep reading */
            memmove(out, out + (sizeof out - 1) / 2, (sizeof out - 1) / 2);
            got = (sizeof out - 1) / 2;
        }
        size_t r = fread(out + got, 1, sizeof out - 1 - got, p);
        if (r == 0) { break; }
        got += r;
    }
    out[got] = '\0';
    int st = pclose(p);
    if (st == -1) { return -1; }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* First line in `out` starting with `prefix`, or NULL. */
static const char *line(const char *prefix)
{
    size_t n = strlen(prefix);
    const char *p = out;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        if (strncmp(p, prefix, n) == 0) { return p; }
        p = eol ? eol + 1 : NULL;
    }
    return NULL;
}

static int has_line(const char *prefix) { return line(prefix) != NULL; }

/* Parses " key=<int>" inside a stats/game line. */
static long field_long(const char *l, const char *key)
{
    size_t klen = strlen(key);
    const char *p = l;
    while (p && *p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        const char *s = p, *end = p + linelen;
        while (s < end) {
            while (s < end && *s == ' ') { s++; }
            const char *ke = s;
            while (ke < end && *ke != ' ') { ke++; }
            if ((size_t)(ke - s) > klen + 1 &&
                strncmp(s, key, klen) == 0 && s[klen] == '=') {
                return strtol(s + klen + 1, NULL, 10);
            }
            s = ke;
        }
        p = eol ? eol + 1 : NULL;
    }
    return LONG_MIN;
}

/* " p1=%d,%d" pair parse (returns 1 on success). */
static int field_pair(const char *l, const char *key, int *vx, int *vy)
{
    size_t klen = strlen(key);
    const char *s = strstr(l, key);
    if (!s) { return 0; }
    s += klen;
    if (*s != '=') { return 0; }
    char *e = NULL;
    long x = strtol(s + 1, &e, 10);
    if (!e || *e != ',') { return 0; }
    long y = strtol(e + 1, &e, 10);
    if (!e) { return 0; }
    *vx = (int)x; *vy = (int)y;
    return 1;
}

/* Count of regular files in dir (0 on error). */
static int dir_file_count(const char *path)
{
    DIR *d = opendir(path);
    if (!d) { return 0; }
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        n++;
    }
    closedir(d);
    return n;
}

static void rm_rf(const char *path)
{
    DIR *d = opendir(path);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
                continue;
            }
            char p[1024];
            snprintf(p, sizeof p, "%s/%s", path, de->d_name);
            rm_rf(p);
        }
        closedir(d);
    }
    remove(path);
}

int main(void)
{
    const char *bin = getenv("ARCPORT_BIN");
    if (!bin || !*bin) { bin = "./arcport"; }
    if (access(bin, X_OK) != 0) {
        /* a release gate must never skip for a missing binary */
        fprintf(stderr, "FAIL: arcport binary not executable\n");
        return 1;
    }

    /* Exclusive pid-unique scratch (0700): a pre-planted directory or
     * symlink can never steer this gate's writes/deletes — every mkdir
     * below MUST succeed; any EEXIST is a hard failure, so no stale slot
     * file can fake the save/load assertions either. */
    char scratch[256];
    snprintf(scratch, sizeof scratch, "game_gate_scratch_%ld", (long)getpid());
    if (mkdir(scratch, 0700) != 0) {
        fprintf(stderr, "FAIL: scratch directory not exclusively creatable\n");
        return 1;
    }
    char data[512], saves[512], script[600];
    /* VFS root is the directory CONTAINING data/ (same contract as the
     * B-119 replay: synth_dump DIR + --data DIR) */
    snprintf(data, sizeof data, "%s", scratch);
    snprintf(saves, sizeof saves, "%s/saves", scratch);
    if (mkdir(saves, 0700) != 0) {
        fprintf(stderr, "FAIL: save directory not exclusively creatable\n");
        return 1;
    }
    if (build_synthetic_install(scratch) != 0) {
        fprintf(stderr, "game_gate: fixture build failed\n");
        return 1;
    }
    /* ARC-28: opt-in crash-site NPC sandbox (combat scenario S6) — the
     * shared base install stays untouched so every other consumer of
     * synthetic_install.h pins the same map0 defaults as before.       */
    if (build_synthetic_crash_site(scratch) != 0) {
        fprintf(stderr, "game_gate: crash-site fixture build failed\n");
        return 1;
    }

    /* SDL-build probe: a windowed frame render only succeeds on SDL builds
     * (a no-SDL build rejects --window). The skip below is bound to THIS
     * probe — an SDL build whose --game replay falls back (no [game] lines)
     * is a gate FAILURE, never a skip. */
    const char *probe[] = { "--data", data, "--window", "--frames", "1", NULL };
    int sdl_build = (run_arcport(probe) == 0);

    /* ---- S1: char-gen -> first map -> auto dialogue ---------------------- */
    snprintf(script, sizeof script, "%s/s1_chargen.txt", scratch);
    write_file(script,
        "# ARC-17 S1: confirm the front-end chain into the game\n"
        "50 key_down return\n"
        "66 key_up return\n"
        "150 key_down return\n"
        "166 key_up return\n"
        "250 key_down return\n"
        "266 key_up return\n"
        "350 key_down return\n"
        "366 key_up return\n"
        "600 key_down return\n"
        "616 key_up return\n");
    const char *s1[] = { "--data", data, "--game", "--start-state", "charselect",
                         "--save-dir", saves, "--stats", "--input-script", script, NULL };
    int rc1 = run_arcport(s1);
    if (!sdl_build && rc1 == 0 && has_line("[stats]") && !has_line("[game]")) {
        /* The ONE legitimate skip: a PROBED no-SDL build silently falls
         * back from the --game replay to the plain realmap replay, which
         * exits 0 and prints [stats] but no [game] lines. On an SDL build
         * (probe succeeded) a missing [game] line fails the gate below.
         * ARC-28: a skip is NEVER a pass — the counter output states how
         * many scenario groups did NOT run, so a green total can never be
         * mistaken for executed coverage. ARCPORT_GAME_GATE_STRICT=1
         * turns the skip into a hard failure (release/preset gates). */
        printf("skip: arcport without --game replay path (no-SDL build) "
               "— scenario_groups_not_executed=%d (S1..S10), skipped_assertions"
               " do NOT count as passed (skip != pass)\n", 10);
        rm_rf(scratch);
        const char *strict = getenv("ARCPORT_GAME_GATE_STRICT");
        if (strict && *strict) {   /* any NON-empty value = release mode */
            fprintf(stderr, "FAIL: no-SDL build under ARCPORT_GAME_GATE_STRICT\n");
            return 1;
        }
        /* ARC-35: never exit 0 here — CTest's SKIP_RETURN_CODE turns this
         * code into a visible "Skipped" verdict (skip != pass). */
        return GAME_GATE_SKIP_RC;
    }
    EXPECT(rc1 == 0);
    EXPECT(has_line("[stats]"));
    const char *g1 = line("[game]");
    EXPECT(g1 != NULL);
    if (g1) {
        EXPECT(field_long(g1, "screen") == PIN_SCREEN_INGAME);
        int px = -9999, py = -9999;
        EXPECT(field_pair(g1, "p1", &px, &py) == 1);
        /* pinned crash-site spawn tile of the synthetic first map */
        EXPECT(px == 63 && py == 63);
    }

    /* ---- S1b: dialogue runner (start-state dialogue + reply present) ----- */
    snprintf(script, sizeof script, "%s/s1b_dialogue.txt", scratch);
    write_file(script, "# ARC-17 S1b: dialogue start state, no-op\n");
    const char *s1b[] = { "--data", data, "--game", "--start-state", "dialogue",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s1b) == 0);
    EXPECT(has_line("[dlg]"));
    EXPECT(has_line("[dlg_reply 1]"));

    /* ---- S2: first-map movement + determinism pin ------------------------ */
    snprintf(script, sizeof script, "%s/s2_move.txt", scratch);
    write_file(script,
        "# ARC-17 S2: walk off the start tile\n"
        "0 key_down right\n"
        "480 key_up right\n"
        "560 key_down down\n"
        "1040 key_up down\n");
    const char *s2[] = { "--data", data, "--game", "--start-state", "ingame",
                         "--save-dir", saves, "--stats", "--input-script", script, NULL };
    int rc2 = run_arcport(s2);
    EXPECT(rc2 == 0);
    const char *g2 = line("[game]");
    EXPECT(g2 != NULL);
    if (g2) {
        int px = -1, py = -1;
        EXPECT(field_pair(g2, "p1", &px, &py) == 1);
        /* the walk input drives the session's tracked walker (companion
         * step-booking in the live path); the PC stays on the spawn tile */
        EXPECT(px == 63 && py == 63);
        int qx = -1, qy = -1;
        EXPECT(field_pair(g2, "p2", &qx, &qy) == 1);
        EXPECT(!(qx == 62 && qy == 62));       /* the walker left its tile  */
    }
    const char *st2 = line("[stats]");
    EXPECT(st2 != NULL);
    if (st2) {
        EXPECT(field_long(st2, "p2_tile_steps") > 0);
    }
    /* determinism: identical replay must reproduce [stats]+[game] byte for
     * byte (same fixed 16ms clock, no wall-clock inputs on this path).
     * Full-line equality — a prefix match would absorb appended fields. */
    char stats_a[2048] = "", game_a[2048] = "";
    const char *l = line("[stats]");
    if (l) { size_t n = strcspn(l, "\n"); n = n < sizeof stats_a - 1 ? n : sizeof stats_a - 1; memcpy(stats_a, l, n); stats_a[n] = '\0'; }
    l = line("[game]");
    if (l) { size_t n = strcspn(l, "\n"); n = n < sizeof game_a - 1 ? n : sizeof game_a - 1; memcpy(game_a, l, n); game_a[n] = '\0'; }
    char stats_b[2048] = "", game_b[2048] = "";
    int rc2b = run_arcport(s2);
    EXPECT(rc2b == 0);
    l = line("[stats]");
    if (l) { size_t n = strcspn(l, "\n"); n = n < sizeof stats_b - 1 ? n : sizeof stats_b - 1; memcpy(stats_b, l, n); stats_b[n] = '\0'; }
    l = line("[game]");
    if (l) { size_t n = strcspn(l, "\n"); n = n < sizeof game_b - 1 ? n : sizeof game_b - 1; memcpy(game_b, l, n); game_b[n] = '\0'; }
    EXPECT(strcmp(stats_a, stats_b) == 0);
    EXPECT(strcmp(game_a, game_b) == 0);

    /* ---- S3: save / load through the real UI flows -----------------------
     * Run A writes slot 0 via the top-bar SAV button (800px UI centred in
     * the render size; coords pinned by this gate — layout drift is app
     * behaviour). Run B LOADS that slot in a FRESH process through the
     * load-menu flow — the loaded game enters INGAME, while run C (same
     * flow, EMPTY slot directory) proves an empty slot is a no-op that
     * stays in the menu: the discriminator is real, not a default.       */
    snprintf(script, sizeof script, "%s/s3_save.txt", scratch);
    write_file(script,
        "# ARC-17 S3 run A: ESC -> Options -> Save Game (Slot 1)\n"
        "100 key_down escape\n"
        "116 key_up escape\n"
        "200 key_down down\n"
        "216 key_up down\n"
        "300 key_down right\n"
        "316 key_up right\n"
        "400 key_down return\n"
        "416 key_up return\n");
    const char *s3a[] = { "--data", data, "--game", "--start-state", "ingame",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s3a) == 0);
    EXPECT(dir_file_count(saves) > 0);         /* the slot hit the disk     */
    const char *g3a = line("[game]");
    EXPECT(g3a != NULL);
    if (g3a) {
        EXPECT(field_long(g3a, "screen") == PIN_SCREEN_INGAME);
    }

    snprintf(script, sizeof script, "%s/s3_load.txt", scratch);
    write_file(script,
        "# ARC-17 S3 run B: load-menu ENTER on slot 0\n"
        "200 key_down return\n"
        "216 key_up return\n");
    const char *s3b[] = { "--data", data, "--game", "--start-state", "loadmenu",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s3b) == 0);
    const char *g3b = line("[game]");
    EXPECT(g3b != NULL);
    if (g3b) {
        /* occupied slot: the load runs and the game is entered */
        EXPECT(field_long(g3b, "screen") == PIN_SCREEN_INGAME);
        /* ARC-20: no instance weapon was equipped before the save, so the
         * load must clear equipment identity (eqw=0) — the legacy dagger
         * display never carries a combat bonus (fail-closed reader). */
        EXPECT(field_long(g3b, "eqw") == 0);
    }

    /* control: identical flow against an EMPTY slot directory — the empty
     * slot must be a no-op (menu stays), proving run B's screen pin        */
    char saves2[512];
    snprintf(saves2, sizeof saves2, "%s/saves_empty", scratch);
    if (mkdir(saves2, 0700) != 0) {
        fprintf(stderr, "FAIL: control save directory not exclusively creatable\n");
        return 1;
    }
    const char *s3c[] = { "--data", data, "--game", "--start-state", "loadmenu",
                          "--save-dir", saves2, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s3c) == 0);
    const char *g3c = line("[game]");
    EXPECT(g3c != NULL);
    if (g3c) {
        EXPECT(field_long(g3c, "screen") == PIN_SCREEN_LOAD_MENU);
    }

    /* ---- S4: world map (travel UI) --------------------------------------- */
    snprintf(script, sizeof script, "%s/s4_worldmap.txt", scratch);
    write_file(script,
        "# ARC-17 S4: world map opens via start-state, M closes it\n"
        "300 key_down m\n"
        "316 key_up m\n");
    const char *s4[] = { "--data", data, "--game", "--start-state", "worldmap",
                         "--save-dir", saves, "--stats", "--input-script", script, NULL };
    int rc4 = run_arcport(s4);
    EXPECT(rc4 == 0);
    const char *g4 = line("[game]");
    EXPECT(g4 != NULL);
    if (g4) {
        EXPECT(field_long(g4, "world_map") == 0);  /* M closed the map      */
    }
    /* sanity: same start state with a no-op script keeps the map open
     * (proves the S4 assertion tests the M key path, not a default)        */
    snprintf(script, sizeof script, "%s/s4_open.txt", scratch);
    write_file(script, "# ARC-17 S4: no-op (map stays open)\n");
    const char *s4b[] = { "--data", data, "--game", "--start-state", "worldmap",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    int rc4b = run_arcport(s4b);
    EXPECT(rc4b == 0);
    const char *g4b = line("[game]");
    EXPECT(g4b != NULL);
    if (g4b) {
        EXPECT(field_long(g4b, "world_map") == 1);
    }


    /* ---- S5: item use dispatches on IDENTITY, not names (ARC-20) --------
     * Run A pins the baseline ([game] hp/inv of an untouched ingame run).
     * Run B opens the inventory overlay, moves the cursor onto a legacy
     * name-only row ("Healing Salve (x2)" — a HEAL-flavoured name) and one
     * onto the engraved-ring row, and USES both: with ARC-20 a uid-0 row has
     * NO identity, so NOTHING may fire — no restore, no consumption, no
     * name-keyed story easter egg (the status must read "Readied", hp and
     * inv must equal the baseline).                                             */
    snprintf(script, sizeof script, "%s/s5_baseline.txt", scratch);
    write_file(script, "# ARC-20 S5 run A: no-op baseline\n");
    const char *s5a[] = { "--data", data, "--game", "--start-state", "ingame",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s5a) == 0);
    const char *g5a = line("[game]");
    EXPECT(g5a != NULL);
    long hp0 = g5a ? field_long(g5a, "hp") : LONG_MIN;
    long inv0 = g5a ? field_long(g5a, "inv") : LONG_MIN;

    snprintf(script, sizeof script, "%s/s5_useitems.txt", scratch);
    write_file(script,
        "# ARC-20 S5 run B: open inventory, use rows 0 and 3\n"
        "300 key_down i\n"
        "316 key_up i\n"
        "500 key_down return\n"      /* row 0: engraved ring (name-keyed    */
        "516 key_up return\n"        /* story egg must NOT fire)            */
        "600 key_down down\n"
        "616 key_up down\n"
        "700 key_down down\n"
        "716 key_up down\n"
        "800 key_down down\n"
        "816 key_up down\n"
        "900 key_down return\n"      /* row 3: heal-flavoured name must NOT */
        "916 key_up return\n"        /* restore or consume without identity */
        "1200 key_down i\n"
        "1216 key_up i\n");
    const char *s5b[] = { "--data", data, "--game", "--start-state", "ingame",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s5b) == 0);
    const char *g5b = line("[game]");
    EXPECT(g5b != NULL);
    if (g5b) {
        EXPECT(field_long(g5b, "hp") == hp0);    /* no name-keyed restore  */
        EXPECT(field_long(g5b, "inv") == inv0);  /* no uid-0 consumption   */
        /* ARC-27: [game] carries lengths only — names and free text cannot
         * appear at all; the neutral identity fail shows as a non-empty
         * status on top of the untouched hp/inv baseline above. */
        EXPECT(field_long(g5b, "status_len") > 0);
        /* ARC-27: no quoted text fields IN the [game] line — the check is
         * line-LOCAL on purpose (a bare strstr on the `out` pointer would
         * scan past the newline into every later [mob]/[inv] line; the
         * ARC-28 mob fixture first exposed that leak-blind spot AND the
         * quoted mob name field it was hiding — both fixed).            */
        {
            char gl[2048] = "";
            size_t gn = (size_t)strcspn(g5b, "\n");
            gn = gn < sizeof gl - 1 ? gn : sizeof gl - 1;
            memcpy(gl, g5b, gn); gl[gn] = '\0';
            EXPECT(strstr(gl, "=\"") == NULL);
        }
    }
    /* ---- S6: combat engagement through the real interact path (ARC-28) --
     * The synthetic crash-site map carries ONE living NPC .mob adjacent
     * to the pinned spawn tile. Run A pins the untouched baseline; run B
     * interacts repeatedly (E): the ARC-03 exchange (initiative, to-hit,
     * damage vs DR, counter damage, XP on death, .pro-resolved HP) must
     * leave a real trace — PC damage taken and/or XP booked — a silent
     * no-op is a gate failure. Determinism-pinned by a byte-identical
     * replay (same fixed clock as S2; combat RNG is seeded fixed).     */
    snprintf(script, sizeof script, "%s/s6_base.txt", scratch);
    write_file(script, "# ARC-28 S6 run A: no-op baseline\n");
    const char *s6a[] = { "--data", data, "--game", "--start-state", "ingame",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s6a) == 0);
    const char *g6a = line("[game]");
    EXPECT(g6a != NULL);
    long hp60 = g6a ? field_long(g6a, "hp") : LONG_MIN;
    long xp60 = g6a ? field_long(g6a, "xp") : LONG_MIN;
    long fat60 = g6a ? field_long(g6a, "fat") : LONG_MIN;
    long gold60 = g6a ? field_long(g6a, "gold") : LONG_MIN;
    long fate60 = g6a ? field_long(g6a, "fate") : LONG_MIN;
    EXPECT(fate60 == 0);

    snprintf(script, sizeof script, "%s/s6_fight.txt", scratch);
    write_file(script,
        "# ARC-28 S6 run B: E interacts with the adjacent living NPC\n"
        "300 key_down e\n316 key_up e\n"
        "900 key_down e\n916 key_up e\n"
        "1500 key_down e\n1516 key_up e\n"
        "2100 key_down e\n2116 key_up e\n"
        "2700 key_down e\n2716 key_up e\n");
    const char *s6b[] = { "--data", data, "--game", "--start-state", "ingame",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s6b) == 0);
    const char *g6b = line("[game]");
    EXPECT(g6b != NULL);
    char game6[2048] = "";
    if (g6b) {
        size_t n6 = strcspn(g6b, "\n");
        n6 = n6 < sizeof game6 - 1 ? n6 : sizeof game6 - 1;
        memcpy(game6, g6b, n6); game6[n6] = '\0';
        long hp6 = field_long(g6b, "hp");
        long xp6 = field_long(g6b, "xp");
        /* damage taken and/or XP booked — a silent no-op fails the gate */
        EXPECT(hp6 < hp60 || xp6 > xp60);
        EXPECT(field_long(g6b, "status_len") > 0);   /* the fight is reported */
        EXPECT(field_long(g6b, "fate") == fate60);   /* combat burns no fate  */
    }
    EXPECT(run_arcport(s6b) == 0);                   /* determinism replay    */
    g6b = line("[game]");
    EXPECT(g6b != NULL);
    if (g6b) {
        char game6b[2048] = "";
        size_t n6 = strcspn(g6b, "\n");
        n6 = n6 < sizeof game6b - 1 ? n6 : sizeof game6b - 1;
        memcpy(game6b, g6b, n6); game6b[n6] = '\0';
        EXPECT(strcmp(game6, game6b) == 0);
    }

    /* ---- S7: fate choices store or refuse on the real fate UI (ARC-21) --
     * Run A: cursor 1 (good reaction) has no consumer subsystem — the
     * purchase is refused WITHOUT spending the point (fate stays 1, no
     * pending bit). Run B: cursor 2 (next attack crits) is modelled —
     * the point is spent (fate 1 -> 0) and the effect is STORED as the
     * pending bit 2 (pend = 1u<<2 = 4) instead of evaporating.          */
    snprintf(script, sizeof script, "%s/s7_fate_refuse.txt", scratch);
    write_file(script,
        "# ARC-28 S7 run A: refused fate purchase (not modelled)\n"
        "300 key_down down\n316 key_up down\n"
        "500 key_down return\n516 key_up return\n");
    const char *s7a[] = { "--data", data, "--game", "--start-state", "fate",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s7a) == 0);
    const char *g7a = line("[game]");
    EXPECT(g7a != NULL);
    if (g7a) {
        EXPECT(field_long(g7a, "fate") == 1);     /* NO point spent on refuse */
        EXPECT(field_long(g7a, "pend") == 0);
        EXPECT(field_long(g7a, "status_len") > 0);
    }

    snprintf(script, sizeof script, "%s/s7_fate_store.txt", scratch);
    write_file(script,
        "# ARC-28 S7 run B: real fate purchase stores the pending bit\n"
        "300 key_down down\n316 key_up down\n"
        "500 key_down down\n516 key_up down\n"
        "700 key_down return\n716 key_up return\n");
    const char *s7b[] = { "--data", data, "--game", "--start-state", "fate",
                          "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s7b) == 0);
    const char *g7b = line("[game]");
    EXPECT(g7b != NULL);
    if (g7b) {
        EXPECT(field_long(g7b, "fate") == 0);     /* the point WAS spent   */
        EXPECT(field_long(g7b, "pend") == 4);     /* pending bit 2 stored  */
        EXPECT(field_long(g7b, "status_len") > 0);
    }

    /* ---- S8: unlearned spell cast is refused fail-closed (ARC-21) -------
     * Rank-0 cast on the spell rollout: rejected with the dedicated
     * message, NO fatigue cost, NO hp side effect, no fate consumption. */
    snprintf(script, sizeof script, "%s/s8_spell.txt", scratch);
    write_file(script,
        "# ARC-28 S8: cast unlearned spell slot 0 (must be refused)\n"
        "400 key_down return\n416 key_up return\n");
    const char *s8[] = { "--data", data, "--game", "--start-state", "spellrollout",
                         "--save-dir", saves, "--stats", "--input-script", script, NULL };
    EXPECT(run_arcport(s8) == 0);
    const char *g8 = line("[game]");
    EXPECT(g8 != NULL);
    if (g8) {
        EXPECT(field_long(g8, "status_len") > 0);   /* the refuse is reported */
        EXPECT(field_long(g8, "fat") == fat60);     /* no fatigue spent       */
        EXPECT(field_long(g8, "hp") == hp60);       /* no side effect         */
        EXPECT(field_long(g8, "fate") == fate60);   /* no fate burned         */
    }

    /* ARC-28 / ARC-38 (S11): sector script (SAP_NEW_SECTOR) lazy loader
     * bootstrap + fail-closed SFO_ATTACHEE VM operands (adjust_gold & heal).
     * Starts directly in-game at (32,32) on a dedicated synthetic script site
     * (sec script 700 grants +100 gold to SFO_PLAYER; tile (32,32) script 701
     * attempts AdjustGold(SFO_ATTACHEE, +500); adjacent neighbor scripts 702
     * attempt HealHp(SFO_ATTACHEE, -25) after 1 walk step). */
    {
        char data11[512], saves11[512], script11[512];
        snprintf(data11, sizeof data11, "%s/data_s11", scratch);
        snprintf(saves11, sizeof saves11, "%s/saves_s11", scratch);
        snprintf(script11, sizeof script11, "%s/s11_walk.txt", scratch);
        synth_make_dir(scratch, "data_s11");
        synth_make_dir(scratch, "saves_s11");
        EXPECT(build_synthetic_install(data11) == 0);
        EXPECT(build_synthetic_script_site(data11) == 0);
        write_file(script11,
            "# ARC-38 S11: step to adjacent tile to exercise sector + tile scripts\n"
            "300 key_down w\n380 key_up w\n");
        const char *s11[] = { "--data", data11, "--game", "--start-state", "ingame",
                              "--center", "32,32", "--save-dir", saves11,
                              "--stats", "--input-script", script11, NULL };
        EXPECT(run_arcport(s11) == 0);
        const char *g11 = line("[game]");
        EXPECT(g11 != NULL);
        char game11[2048] = "";
        if (g11) {
            size_t n11 = strcspn(g11, "\n");
            n11 = n11 < sizeof game11 - 1 ? n11 : sizeof game11 - 1;
            memcpy(game11, g11, n11); game11[n11] = '\0';
            EXPECT(field_long(g11, "gold") == gold60 + 100);
            EXPECT(field_long(g11, "hp") == hp60);
            EXPECT(field_long(g11, "fat") == fat60);
        }
        EXPECT(run_arcport(s11) == 0); /* determinism replay */
        const char *g11b = line("[game]");
        EXPECT(g11b != NULL);
        if (g11b) {
            char game11b[2048] = "";
            size_t n11b = strcspn(g11b, "\n");
            n11b = n11b < sizeof game11b - 1 ? n11b : sizeof game11b - 1;
            memcpy(game11b, g11b, n11b); game11b[n11b] = '\0';
            EXPECT(strcmp(game11, game11b) == 0);
        }
    }

    /* ARC-28 (S9/S10 deferred — honest coverage boundary):
     * - ARC-24 follower COMMAND UI pin (Wait Here via followermenu) is NOT
     *   scripted here yet: the menu key routing under --input-script needs
     *   its own investigation (walk inputs reach the walk handler while the
     *   menu is open; AI Register/Tick/Apply ARE app-pinned by S2's
     *   companion step booking and S6's NPC engagement, and the command
     *   host contract is pinned by tests/test_campaign.c
     *   test_campaign_ai_host_integration_arc24).
     * - ARC-23 original-save restore pin needs a synthetic .tfai/.tfaf
     *   alongside the GSI (a GSI-only slot is fail-closed rejected by the
     *   slot reader) — deferred with the format work, unit coverage stays
     *   in tests/test_savestate.c (detection, XP floor, reporting).     */

    if (fails) {
        fprintf(stderr, "game_gate: %d failure(s)\n", fails);
        return 1;   /* keep the scratch dir for debugging */
    }
    rm_rf(scratch);
    return 0;
}
