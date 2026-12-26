/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ============================================================================
 * arcport — Graphical SDL2 Setup Wizard (Linux x86_64 & ARM64, Pure C11)
 * Requires the user's own copy of Arcanum (GOG or original CD install).
 * ============================================================================ */
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif

#include <SDL2/SDL.h>
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#ifndef ARCANUM_SETUP_VERSION
#define ARCANUM_SETUP_VERSION "2.0.0"
#endif

enum {
    WIN_W       = 860,
    WIN_H       = 520,
    MAX_PATH_SZ = 1024,
    MAX_ENTRIES = 1024,
    MAX_LOGS    = 12,
};

static const uint64_t FONT8X8[95] = {
    0x0000000000000000ULL, 0x18180018183c3c18ULL, 0x0000000000246666ULL, 0x36367f36367f3636ULL,
    0x18187c063c603e18ULL, 0x006333180c666300ULL, 0x6e333b6e1c36361cULL, 0x00000000000c1818ULL,
    0x30180c0c0c0c1830ULL, 0x0c1830303030180cULL, 0x00663cff3c660000ULL, 0x0018187e18180000ULL,
    0x000c181800000000ULL, 0x0000007e00000000ULL, 0x0018180000000000ULL, 0x03060c183060c080ULL,
    0x3c66666e76663c00ULL, 0x7e181818181c1800ULL, 0x7e060c3060663c00ULL, 0x3c66603860663c00ULL,
    0x30307f33363c3000ULL, 0x3c6660603e067e00ULL, 0x3c66663e06663c00ULL, 0x1818183030667e00ULL,
    0x3c66663c66663c00ULL, 0x3c66607c66663c00ULL, 0x0018180000181800ULL, 0x0c18180000181800ULL,
    0x30180c060c183000ULL, 0x00007e00007e0000ULL, 0x060c1830180c0600ULL, 0x1818001830663c00ULL,
    0x3c067b7b7b663c00ULL, 0x66667e66663c1800ULL, 0x3e66663e66663e00ULL, 0x3c66060606663c00ULL,
    0x3e66666666663e00ULL, 0x7e06063e06067e00ULL, 0x0606063e06067e00ULL, 0x7c66760606663c00ULL,
    0x6666667e66666600ULL, 0x3c18181818183c00ULL, 0x1e33333030307800ULL, 0x66361e1e36666600ULL,
    0x7e06060606060600ULL, 0x6363636b7f776300ULL, 0x6363737b6f676300ULL, 0x3c66666666663c00ULL,
    0x06063e6666663e00ULL, 0x603c766666663c00ULL, 0x66361e3e66663e00ULL, 0x3c66603c06663c00ULL,
    0x1818181818187e00ULL, 0x3c66666666666600ULL, 0x183c666666666600ULL, 0x63777f6b63636300ULL,
    0x63663c183c666600ULL, 0x1818183c66666600ULL, 0x7e060c1830607e00ULL, 0x3c0c0c0c0c0c3c00ULL,
    0xc06030180c060300ULL, 0x3c30303030303c00ULL, 0x0000000063361c08ULL, 0xff00000000000000ULL,
    0x0000000000180c0cULL, 0x7c667c603c000000ULL, 0x3e66663e06060600ULL, 0x3c6606663c000000ULL,
    0x7c66667c60606000ULL, 0x3c067e663c000000ULL, 0x0c0c3e0c0c6c3800ULL, 0x3c607c663c000000ULL,
    0x6666663e06060600ULL, 0x3c18181800180000ULL, 0x1c36363030003000ULL, 0x66361e3666060600ULL,
    0x3c18181818181c00ULL, 0x636b7f6b36000000ULL, 0x666666663e000000ULL, 0x3c6666663c000000ULL,
    0x063e66663e000000ULL, 0x607c66663c000000ULL, 0x060666663e000000ULL, 0x3e603c067c000000ULL,
    0x380c0c3e0c0c0000ULL, 0x7c66666666000000ULL, 0x183c666666000000ULL, 0x367f6b6363000000ULL,
    0x663c183c66000000ULL, 0x3c607c6666000000ULL, 0x7e0c18307e000000ULL, 0x380c0c070c0c3800ULL,
    0x1818180018181800ULL, 0x070c0c380c0c0700ULL, 0x0000003b6e000000ULL
};

typedef struct {
    int x, y, w, h;
    const char *label;
    int primary;
    int enabled;
} ui_button;

typedef struct {
    char name[256];
    int  is_dir;
} dir_entry_t;

typedef struct {
    int         active;
    int         pick_dir;
    int         target_uap;
    char        cur_dir[MAX_PATH_SZ];
    dir_entry_t entries[MAX_ENTRIES];
    int         count;
    int         scroll;
} file_browser_t;

typedef struct {
    int             step; /* 0=Welcome, 1=Files, 2=Options, 3=Installing, 4=Done */
    char            gog_path[MAX_PATH_SZ];
    char            uap_path[MAX_PATH_SZ];
    int             gog_is_exe;
    int             opt_widescreen;
    int             opt_coop;
    int             opt_fullscreen;
    int             opt_compact;
    int             opt_shortcuts;
    int             opt_launch_now;

    pthread_mutex_t mtx;
    int             progress_pct;
    int             install_running;
    int             install_ok;
    char            logs[MAX_LOGS][120];
    int             log_count;
    char            status_line[120];
    file_browser_t  browser;
} wizard_state_t;

static void fill_rect(SDL_Renderer *r, int x, int y, int w, int h,
                      uint8_t cr, uint8_t cg, uint8_t cb)
{
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderFillRect(r, &rc);
}

static void draw_rect(SDL_Renderer *r, int x, int y, int w, int h,
                      uint8_t cr, uint8_t cg, uint8_t cb)
{
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderDrawRect(r, &rc);
}

static void draw_char(SDL_Renderer *r, int x, int y, char c, int scale,
                      uint8_t cr, uint8_t cg, uint8_t cb)
{
    unsigned char uc = (unsigned char)c;
    if (uc < 32 || uc > 126) uc = '?';
    uint64_t glyph = FONT8X8[uc - 32];
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    for (int row = 0; row < 8; row++) {
        uint8_t bits = (uint8_t)((glyph >> (row * 8)) & 0xFFu);
        for (int col = 0; col < 8; col++) {
            if (bits & (1u << col)) {
                SDL_Rect px = { x + col * scale, y + row * scale, scale, scale };
                SDL_RenderFillRect(r, &px);
            }
        }
    }
}

static void draw_text(SDL_Renderer *r, int x, int y, const char *s, int scale,
                      uint8_t cr, uint8_t cg, uint8_t cb, int max_chars)
{
    if (!s) return;
    int cx = x;
    int count = 0;
    for (size_t i = 0; s[i] != '\0' && count < max_chars; i++) {
        unsigned char uc = (unsigned char)s[i];
        char ch = (uc >= 32 && uc <= 126) ? (char)uc : '?';
        draw_char(r, cx, y, ch, scale, cr, cg, cb);
        cx += 8 * scale + 1;
        count++;
    }
}

static int hit_box(int mx, int my, int x, int y, int w, int h)
{
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

static void draw_button(SDL_Renderer *r, const ui_button *b, int mx, int my)
{
    int hov = b->enabled && hit_box(mx, my, b->x, b->y, b->w, b->h);
    if (!b->enabled) {
        fill_rect(r, b->x, b->y, b->w, b->h, 40, 36, 32);
        draw_rect(r, b->x, b->y, b->w, b->h, 74, 66, 56);
        int tw = (int)strlen(b->label) * 9;
        draw_text(r, b->x + (b->w - tw) / 2, b->y + (b->h - 8) / 2,
                  b->label, 1, 120, 112, 100, 64);
        return;
    }
    if (b->primary) {
        fill_rect(r, b->x, b->y, b->w, b->h,
                  hov ? 172 : 144, hov ? 122 : 96, hov ? 54 : 40);
        draw_rect(r, b->x, b->y, b->w, b->h, 232, 198, 122);
    } else {
        fill_rect(r, b->x, b->y, b->w, b->h,
                  hov ? 68 : 50, hov ? 58 : 44, hov ? 48 : 38);
        draw_rect(r, b->x, b->y, b->w, b->h, 130, 110, 82);
    }
    int tw = (int)strlen(b->label) * 9;
    draw_text(r, b->x + (b->w - tw) / 2, b->y + (b->h - 8) / 2,
              b->label, 1, 248, 244, 232, 64);
}

static void draw_checkbox(SDL_Renderer *r, int x, int y, int checked,
                          const char *label, int mx, int my)
{
    int hov = hit_box(mx, my, x, y - 2, 580, 20);
    fill_rect(r, x, y, 16, 16, hov ? 50 : 34, hov ? 44 : 30, hov ? 36 : 24);
    draw_rect(r, x, y, 16, 16,
              checked ? 212 : 120, checked ? 174 : 104, checked ? 102 : 84);
    if (checked) {
        fill_rect(r, x + 3, y + 3, 10, 10, 218, 172, 86);
    }
    draw_text(r, x + 24, y + 4, label, 1, 238, 232, 220, 72);
}

static int file_exists(const char *p)
{
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int dir_exists(const char *p)
{
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static void ascii_lower_copy(char *dst, size_t dst_sz, const char *src)
{
    size_t i = 0;
    while (src && src[i] != '\0' && i + 1 < dst_sz) {
        dst[i] = (char)tolower((unsigned char)src[i]);
        i++;
    }
    dst[i] = '\0';
}

static int ends_with_ci(const char *s, const char *suf)
{
    size_t ls = strlen(s), lsf = strlen(suf);
    if (ls < lsf) return 0;
    const char *p = s + (ls - lsf);
    for (size_t i = 0; i < lsf; i++) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)suf[i])) {
            return 0;
        }
    }
    return 1;
}

static int has_arcanum_dat(const char *dir)
{
    if (!dir_exists(dir)) return 0;
    const char *check_dirs[2] = { dir, NULL };
    char app_dir[MAX_PATH_SZ + 8];
    if (strlen(dir) + 4 < sizeof app_dir) {
        snprintf(app_dir, sizeof app_dir, "%s/app", dir);
        if (dir_exists(app_dir)) check_dirs[1] = app_dir;
    }
    for (int di = 0; di < 2; di++) {
        if (!check_dirs[di]) continue;
        DIR *dp = opendir(check_dirs[di]);
        if (!dp) continue;
        struct dirent *ep;
        int found = 0;
        while ((ep = readdir(dp)) != NULL) {
            char low[256];
            ascii_lower_copy(low, sizeof low, ep->d_name);
            if (strcmp(low, "arcanum1.dat") == 0 || strcmp(low, "arcanum.dat") == 0) {
                found = 1;
                break;
            }
        }
        closedir(dp);
        if (found) return 1;
    }
    return 0;
}

static int wizard_source_ok(const wizard_state_t *st)
{
    if (!st || st->gog_path[0] == '\0') return 0;
    return (st->gog_is_exe && file_exists(st->gog_path)) ||
           has_arcanum_dat(st->gog_path);
}

static const char *detect_host_arch(void)
{
    struct utsname uts;
    if (uname(&uts) != 0) return "x86_64";
    if (strcmp(uts.machine, "arm64") == 0 || strcmp(uts.machine, "aarch64") == 0) {
        return "aarch64";
    }
    return "x86_64";
}

static void shell_quote(const char *src, char *dst, size_t dst_sz)
{
    size_t o = 0;
    if (o + 2 >= dst_sz) { dst[0] = '\0'; return; }
    dst[o++] = '\'';
    for (size_t i = 0; src[i] != '\0'; i++) {
        if (src[i] == '\'') {
            if (o + 5 >= dst_sz) break;
            dst[o++] = '\''; dst[o++] = '\\'; dst[o++] = '\''; dst[o++] = '\'';
        } else {
            if (o + 2 >= dst_sz) break;
            dst[o++] = src[i];
        }
    }
    dst[o++] = '\'';
    dst[o] = '\0';
}

static int entry_cmp(const void *a, const void *b)
{
    const dir_entry_t *ea = (const dir_entry_t *)a;
    const dir_entry_t *eb = (const dir_entry_t *)b;
    if (ea->is_dir != eb->is_dir) return eb->is_dir - ea->is_dir;
    return strcmp(ea->name, eb->name);
}

static void browser_refresh(file_browser_t *fb)
{
    fb->count = 0;
    fb->scroll = 0;
    snprintf(fb->entries[fb->count].name, sizeof fb->entries[fb->count].name,
             ".. (Parent Folder)");
    fb->entries[fb->count].is_dir = 1;
    fb->count++;

    DIR *dp = opendir(fb->cur_dir);
    if (!dp) return;
    struct dirent *ep;
    int start_idx = fb->count;
    while ((ep = readdir(dp)) != NULL && fb->count < MAX_ENTRIES) {
        if (ep->d_name[0] == '.') continue;
        char full[MAX_PATH_SZ * 2];
        snprintf(full, sizeof full, "%s/%s", fb->cur_dir, ep->d_name);
        int is_d = dir_exists(full);
        if (is_d || (!fb->pick_dir && file_exists(full))) {
            snprintf(fb->entries[fb->count].name,
                     sizeof fb->entries[fb->count].name, "%s", ep->d_name);
            fb->entries[fb->count].is_dir = is_d;
            fb->count++;
        }
    }
    closedir(dp);
    if (fb->count > start_idx + 1) {
        qsort(fb->entries + start_idx, (size_t)(fb->count - start_idx),
              sizeof fb->entries[0], entry_cmp);
    }
}

static void browser_open(file_browser_t *fb, const char *start_dir,
                         int pick_dir, int target_uap)
{
    fb->active = 1;
    fb->pick_dir = pick_dir;
    fb->target_uap = target_uap;
    const char *home = getenv("HOME");
    if (start_dir && dir_exists(start_dir)) {
        snprintf(fb->cur_dir, sizeof fb->cur_dir, "%s", start_dir);
    } else if (home && dir_exists(home)) {
        snprintf(fb->cur_dir, sizeof fb->cur_dir, "%s", home);
    } else {
        snprintf(fb->cur_dir, sizeof fb->cur_dir, "/");
    }
    browser_refresh(fb);
}

static void wizard_add_log(wizard_state_t *st, const char *line)
{
    pthread_mutex_lock(&st->mtx);
    if (st->log_count == MAX_LOGS) {
        for (int i = 1; i < MAX_LOGS; i++) {
            memcpy(st->logs[i - 1], st->logs[i], sizeof st->logs[0]);
        }
        st->log_count = MAX_LOGS - 1;
    }
    snprintf(st->logs[st->log_count], sizeof st->logs[0], "%s", line);
    st->log_count++;
    snprintf(st->status_line, sizeof st->status_line, "%s", line);
    pthread_mutex_unlock(&st->mtx);
}

static void wizard_auto_detect(wizard_state_t *st)
{
    const char *home_c = getenv("HOME");
    const char *home = home_c ? home_c : ".";
    const char *scan_dirs[4] = { NULL, NULL, ".", NULL };
    char d1[MAX_PATH_SZ], d2[MAX_PATH_SZ];
    snprintf(d1, sizeof d1, "%s/Downloads", home);
    snprintf(d2, sizeof d2, "%s/Desktop", home);
    scan_dirs[0] = d1;
    scan_dirs[1] = d2;
    scan_dirs[3] = home;

    for (int i = 0; i < 4 && st->gog_path[0] == '\0'; i++) {
        DIR *dp = opendir(scan_dirs[i]);
        if (!dp) continue;
        struct dirent *ep;
        while ((ep = readdir(dp)) != NULL) {
            char low[256];
            ascii_lower_copy(low, sizeof low, ep->d_name);
            if (ends_with_ci(low, ".exe") &&
                strncmp(low, "setup_arcanum", 13) == 0) {
                snprintf(st->gog_path, sizeof st->gog_path, "%s/%s",
                         scan_dirs[i], ep->d_name);
                st->gog_is_exe = 1;
                break;
            }
        }
        closedir(dp);
    }

    if (st->gog_path[0] == '\0') {
        char gdirs[6][MAX_PATH_SZ];
        snprintf(gdirs[0], sizeof gdirs[0], "%s/Games/GOG/Arcanum", home);
        snprintf(gdirs[1], sizeof gdirs[1], "%s/GOG Games/Arcanum", home);
        snprintf(gdirs[2], sizeof gdirs[2], "%s/Games/Arcanum", home);
        snprintf(gdirs[3], sizeof gdirs[3],
                 "%s/.local/share/Steam/steamapps/common/Arcanum", home);
        snprintf(gdirs[4], sizeof gdirs[4], "/mnt/games/games/Arcanum");
        snprintf(gdirs[5], sizeof gdirs[5], "/mnt/sd/games/Arcanum");
        for (int i = 0; i < 6; i++) {
            if (has_arcanum_dat(gdirs[i])) {
                snprintf(st->gog_path, sizeof st->gog_path, "%.*s",
                         (int)(sizeof st->gog_path - 1), gdirs[i]);
                st->gog_is_exe = 0;
                break;
            }
        }
    }
}

static void *install_worker(void *arg)
{
    wizard_state_t *st = (wizard_state_t *)arg;
    pthread_mutex_lock(&st->mtx);
    st->install_running = 1;
    st->install_ok = 0;
    st->progress_pct = 10;
    pthread_mutex_unlock(&st->mtx);

    const char *arch = detect_host_arch();
    const char *embedded = getenv("ARCANUM_PKG_DIR");
    char pkg_dir[MAX_PATH_SZ];
    char work_dir[MAX_PATH_SZ] = "";
    pkg_dir[0] = '\0';

    char emb_inst[MAX_PATH_SZ + 16];
    if (embedded && *embedded) {
        snprintf(emb_inst, sizeof emb_inst, "%s/install", embedded);
    } else {
        emb_inst[0] = '\0';
    }

    if (embedded && dir_exists(embedded) && file_exists(emb_inst)) {
        snprintf(pkg_dir, sizeof pkg_dir, "%s", embedded);
        char msg[120];
        snprintf(msg, sizeof msg, "Using embedded native 64-bit package (%s)...", arch);
        wizard_add_log(st, msg);
        pthread_mutex_lock(&st->mtx); st->progress_pct = 55; pthread_mutex_unlock(&st->mtx);
    } else {
        const char *tmp_base = getenv("TMPDIR");
        char tpl[MAX_PATH_SZ];
        snprintf(tpl, sizeof tpl, "%s/arcanum-online-setup-XXXXXX",
                 (tmp_base && dir_exists(tmp_base)) ? tmp_base : "/tmp");
        char *mk = mkdtemp(tpl);
        if (!mk) {
            wizard_add_log(st, "ERROR: Could not create temporary directory.");
            pthread_mutex_lock(&st->mtx); st->install_running = 0; pthread_mutex_unlock(&st->mtx);
            return NULL;
        }
        snprintf(work_dir, sizeof work_dir, "%s", mk);

        char tar_file[MAX_PATH_SZ + 64], sum_file[MAX_PATH_SZ + 64];
        char arc_name[128];
        snprintf(arc_name, sizeof arc_name,
                 "arcanum-native-port-" ARCANUM_SETUP_VERSION "-linux-%s.tar.gz", arch);
        snprintf(tar_file, sizeof tar_file, "%s/arcanum-port.tar.gz", work_dir);
        snprintf(sum_file, sizeof sum_file, "%s/SHA256SUMS.txt", work_dir);
        char url[512], sum_url[512];
        snprintf(url, sizeof url, "https://goodoldgames.dev/media/%s", arc_name);
        snprintf(sum_url, sizeof sum_url,
                 "https://goodoldgames.dev/media/arcanum-"
                 ARCANUM_SETUP_VERSION "-SHA256SUMS.txt");

        wizard_add_log(st, "Downloading arcport v" ARCANUM_SETUP_VERSION " from goodoldgames.dev...");
        pthread_mutex_lock(&st->mtx); st->progress_pct = 25; pthread_mutex_unlock(&st->mtx);

        char q_tar[MAX_PATH_SZ * 2], q_url[1024], q_work[MAX_PATH_SZ * 2];
        char q_sum[MAX_PATH_SZ * 2], q_sum_url[1024], q_name[256];
        shell_quote(tar_file, q_tar, sizeof q_tar);
        shell_quote(url, q_url, sizeof q_url);
        shell_quote(work_dir, q_work, sizeof q_work);
        shell_quote(sum_file, q_sum, sizeof q_sum);
        shell_quote(sum_url, q_sum_url, sizeof q_sum_url);
        shell_quote(arc_name, q_name, sizeof q_name);

        char dl_cmd[16384];
        snprintf(dl_cmd, sizeof dl_cmd,
                 "{ curl -fL -sS --connect-timeout 20 -o %s %s || "
                 "wget -q --timeout=20 -O %s %s; } >/dev/null 2>&1 && "
                 "{ curl -fL -sS --connect-timeout 20 -o %s %s || "
                 "wget -q --timeout=20 -O %s %s; } >/dev/null 2>&1",
                 q_tar, q_url, q_tar, q_url,
                 q_sum, q_sum_url, q_sum, q_sum_url);
        if (system(dl_cmd) != 0 || !file_exists(tar_file) || !file_exists(sum_file)) {
            wizard_add_log(st, "ERROR: Download failed. Check internet connection.");
            char rm_cmd[MAX_PATH_SZ * 2 + 64];
            snprintf(rm_cmd, sizeof rm_cmd, "rm -rf -- %s", q_work);
            (void)system(rm_cmd);
            pthread_mutex_lock(&st->mtx); st->install_running = 0; pthread_mutex_unlock(&st->mtx);
            return NULL;
        }

        wizard_add_log(st, "Verifying SHA-256 checksum of downloaded archive...");
        char vfy_cmd[8192];
        snprintf(vfy_cmd, sizeof vfy_cmd,
                 "want=$(awk -v f=%s '$2==f || $2==\"*\"f {print $1; exit}' %s); "
                 "[ -n \"$want\" ] && "
                 "{ got=$(sha256sum -- %s 2>/dev/null || shasum -a 256 -- %s 2>/dev/null) || exit 1; "
                 "got=${got%%%% *}; [ \"$got\" = \"$want\" ]; } >/dev/null 2>&1",
                 q_name, q_sum, q_tar, q_tar);
        if (system(vfy_cmd) != 0) {
            wizard_add_log(st, "ERROR: SHA-256 verification failed for downloaded archive.");
            char rm_cmd[MAX_PATH_SZ * 2 + 64];
            snprintf(rm_cmd, sizeof rm_cmd, "rm -rf -- %s", q_work);
            (void)system(rm_cmd);
            pthread_mutex_lock(&st->mtx); st->install_running = 0; pthread_mutex_unlock(&st->mtx);
            return NULL;
        }

        pthread_mutex_lock(&st->mtx); st->progress_pct = 55; pthread_mutex_unlock(&st->mtx);
        wizard_add_log(st, "Download verified. Unpacking native 64-bit engine...");

        char untar_cmd[8192];
        snprintf(untar_cmd, sizeof untar_cmd, "tar xzf %s -C %s >/dev/null 2>&1", q_tar, q_work);
        if (system(untar_cmd) != 0) {
            wizard_add_log(st, "ERROR: Failed to unpack archive.");
            char rm_cmd[MAX_PATH_SZ * 2 + 64];
            snprintf(rm_cmd, sizeof rm_cmd, "rm -rf -- %s", q_work);
            (void)system(rm_cmd);
            pthread_mutex_lock(&st->mtx); st->install_running = 0; pthread_mutex_unlock(&st->mtx);
            return NULL;
        }
        snprintf(pkg_dir, sizeof pkg_dir,
                 "%s/arcanum-native-port-" ARCANUM_SETUP_VERSION "-linux-%s",
                 work_dir, arch);
    }

    pthread_mutex_lock(&st->mtx); st->progress_pct = 70; pthread_mutex_unlock(&st->mtx);
    wizard_add_log(st, "Verifying Arcanum data & configuring arcport...");

    char inst_script[MAX_PATH_SZ + 16];
    snprintf(inst_script, sizeof inst_script, "%s/install", pkg_dir);
    char q_inst[MAX_PATH_SZ * 2], q_src[MAX_PATH_SZ * 2], q_uap[MAX_PATH_SZ * 2];
    shell_quote(inst_script, q_inst, sizeof q_inst);
    shell_quote(st->gog_path, q_src, sizeof q_src);

    const char *src_flag = (st->gog_is_exe || ends_with_ci(st->gog_path, ".exe"))
                         ? "--gog-installer" : "--original";

    char uap_part[MAX_PATH_SZ * 2 + 16] = "";
    if (st->uap_path[0] != '\0') {
        shell_quote(st->uap_path, q_uap, sizeof q_uap);
        snprintf(uap_part, sizeof uap_part, " --uap %s", q_uap);
    }

    char cmd[8192];
    snprintf(cmd, sizeof cmd,
             "%s --yes --force %s %s%s --widescreen %s --coop %s "
             "--fullscreen %s --compact-ui %s%s 2>&1",
             q_inst, src_flag, q_src, uap_part,
             st->opt_widescreen ? "on" : "off",
             st->opt_coop ? "on" : "off",
             st->opt_fullscreen ? "on" : "off",
             st->opt_compact ? "on" : "off",
             st->opt_shortcuts ? "" : " --no-launcher");

    FILE *fp = popen(cmd, "r");
    if (!fp) {
        wizard_add_log(st, "ERROR: Could not launch installer backend.");
        if (work_dir[0] != '\0') {
            char q_w[MAX_PATH_SZ * 2], rm_c[MAX_PATH_SZ * 2 + 16];
            shell_quote(work_dir, q_w, sizeof q_w);
            snprintf(rm_c, sizeof rm_c, "rm -rf -- %s", q_w);
            (void)system(rm_c);
        }
        pthread_mutex_lock(&st->mtx); st->install_running = 0; pthread_mutex_unlock(&st->mtx);
        return NULL;
    }

    char line[256];
    while (fgets(line, sizeof line, fp) != NULL) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) {
            line[--l] = '\0';
        }
        if (l > 0) wizard_add_log(st, line);
    }
    int status = pclose(fp);

    if (work_dir[0] != '\0') {
        char q_w[MAX_PATH_SZ * 2], rm_c[MAX_PATH_SZ * 2 + 16];
        shell_quote(work_dir, q_w, sizeof q_w);
        snprintf(rm_c, sizeof rm_c, "rm -rf -- %s", q_w);
        (void)system(rm_c);
    }

    pthread_mutex_lock(&st->mtx);
    st->progress_pct = 100;
    st->install_ok = (status == 0);
    st->install_running = 0;
    pthread_mutex_unlock(&st->mtx);

    if (status == 0) {
        wizard_add_log(st, "Installation complete! Ready to launch.");
        pthread_mutex_lock(&st->mtx);
        st->step = 4;
        pthread_mutex_unlock(&st->mtx);
    } else {
        wizard_add_log(st, "ERROR: Installation failed. See log above.");
    }
    return NULL;
}

static void launch_installed_game(void)
{
    const char *home = getenv("HOME");
    char bin[MAX_PATH_SZ], q_bin[MAX_PATH_SZ * 2], cmd[MAX_PATH_SZ * 2 + 32];
    snprintf(bin, sizeof bin, "%s/.local/bin/arcanum-native-port", home ? home : ".");
    if (!file_exists(bin)) return;
    shell_quote(bin, q_bin, sizeof q_bin);
    snprintf(cmd, sizeof cmd, "nohup %s >/dev/null 2>&1 &", q_bin);
    (void)system(cmd);
}

int main(void)
{
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *win = SDL_CreateWindow(
        "Arcanum Native 64-Bit Port Setup (arcport v" ARCANUM_SETUP_VERSION ")",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        WIN_W, WIN_H, SDL_WINDOW_SHOWN);
    if (!win) {
        SDL_Quit();
        return 1;
    }

    SDL_Renderer *ren = SDL_CreateRenderer(
        win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);

    wizard_state_t st;
    memset(&st, 0, sizeof st);
    pthread_mutex_init(&st.mtx, NULL);
    st.opt_widescreen = 1;
    st.opt_coop       = 1;
    st.opt_fullscreen = 1;
    st.opt_compact    = 0;
    st.opt_shortcuts  = 1;
    st.opt_launch_now = 1;
    snprintf(st.status_line, sizeof st.status_line, "Ready to install.");
    wizard_auto_detect(&st);

    int quit = 0;
    int mx = 0, my = 0;
    SDL_Event ev;
    pthread_t worker;
    int worker_started = 0;

    while (!quit) {
        SDL_GetMouseState(&mx, &my);
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                if (!st.install_running) quit = 1;
            } else if (ev.type == SDL_MOUSEWHEEL && st.browser.active) {
                st.browser.scroll -= ev.wheel.y * 3;
                if (st.browser.scroll < 0) st.browser.scroll = 0;
                int max_s = st.browser.count > 11 ? st.browser.count - 11 : 0;
                if (st.browser.scroll > max_s) st.browser.scroll = max_s;
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                int cx = ev.button.x, cy = ev.button.y;

                if (st.browser.active) {
                    if (hit_box(cx, cy, 670, 420, 110, 32)) {
                        st.browser.active = 0;
                    } else if (st.browser.pick_dir && hit_box(cx, cy, 530, 420, 130, 32)) {
                        snprintf(st.gog_path, sizeof st.gog_path, "%s", st.browser.cur_dir);
                        st.gog_is_exe = 0;
                        st.browser.active = 0;
                    } else if (hit_box(cx, cy, 80, 115, 700, 290)) {
                        int idx = (cy - 115) / 26 + st.browser.scroll;
                        if (idx >= 0 && idx < st.browser.count) {
                            if (idx == 0) {
                                char *slash = strrchr(st.browser.cur_dir, '/');
                                if (slash && slash != st.browser.cur_dir) *slash = '\0';
                                else snprintf(st.browser.cur_dir, sizeof st.browser.cur_dir, "/");
                                browser_refresh(&st.browser);
                            } else {
                                char full[MAX_PATH_SZ * 2];
                                if (strcmp(st.browser.cur_dir, "/") == 0) {
                                    snprintf(full, sizeof full, "/%s", st.browser.entries[idx].name);
                                } else {
                                    snprintf(full, sizeof full, "%s/%s",
                                             st.browser.cur_dir, st.browser.entries[idx].name);
                                }
                                if (strlen(full) < MAX_PATH_SZ) {
                                    if (st.browser.entries[idx].is_dir) {
                                        snprintf(st.browser.cur_dir, sizeof st.browser.cur_dir,
                                                 "%.*s", MAX_PATH_SZ - 1, full);
                                        browser_refresh(&st.browser);
                                    } else if (!st.browser.pick_dir) {
                                        if (st.browser.target_uap) {
                                            snprintf(st.uap_path, sizeof st.uap_path,
                                                     "%.*s", MAX_PATH_SZ - 1, full);
                                        } else {
                                            snprintf(st.gog_path, sizeof st.gog_path,
                                                     "%.*s", MAX_PATH_SZ - 1, full);
                                            st.gog_is_exe = ends_with_ci(full, ".exe");
                                        }
                                        st.browser.active = 0;
                                    }
                                }
                            }
                        }
                    }
                    continue;
                }

                if (st.step == 0) {
                    if (hit_box(cx, cy, 620, 456, 100, 34)) quit = 1;
                    else if (hit_box(cx, cy, 730, 456, 110, 34)) st.step = 1;
                } else if (st.step == 1) {
                    if (hit_box(cx, cy, 510, 456, 100, 34)) st.step = 0;
                    else if (hit_box(cx, cy, 730, 456, 110, 34) && wizard_source_ok(&st)) {
                        st.step = 2;
                    } else if (hit_box(cx, cy, 224, 152, 165, 30)) {
                        const char *h = getenv("HOME");
                        char dl[MAX_PATH_SZ];
                        snprintf(dl, sizeof dl, "%s/Downloads", h ? h : "/");
                        browser_open(&st.browser, dir_exists(dl) ? dl : (h ? h : "/"), 0, 0);
                    } else if (hit_box(cx, cy, 399, 152, 195, 30)) {
                        const char *h = getenv("HOME");
                        browser_open(&st.browser, h ? h : "/", 1, 0);
                    } else if (hit_box(cx, cy, 224, 290, 175, 30)) {
                        const char *h = getenv("HOME");
                        char dl[MAX_PATH_SZ];
                        snprintf(dl, sizeof dl, "%s/Downloads", h ? h : "/");
                        browser_open(&st.browser, dir_exists(dl) ? dl : (h ? h : "/"), 0, 1);
                    } else if (hit_box(cx, cy, 409, 290, 96, 30)) {
                        st.uap_path[0] = '\0';
                    }
                } else if (st.step == 2) {
                    if (hit_box(cx, cy, 224, 130, 580, 22)) st.opt_widescreen = !st.opt_widescreen;
                    else if (hit_box(cx, cy, 224, 166, 580, 22)) st.opt_coop = !st.opt_coop;
                    else if (hit_box(cx, cy, 224, 202, 580, 22)) st.opt_fullscreen = !st.opt_fullscreen;
                    else if (hit_box(cx, cy, 224, 238, 580, 22)) st.opt_compact = !st.opt_compact;
                    else if (hit_box(cx, cy, 224, 274, 580, 22)) st.opt_shortcuts = !st.opt_shortcuts;
                    else if (hit_box(cx, cy, 224, 310, 580, 22)) st.opt_launch_now = !st.opt_launch_now;
                    else if (hit_box(cx, cy, 510, 456, 100, 34)) st.step = 1;
                    else if (hit_box(cx, cy, 730, 456, 110, 34)) {
                        st.step = 3;
                        if (pthread_create(&worker, NULL, install_worker, &st) == 0) {
                            worker_started = 1;
                        }
                    }
                } else if (st.step == 3 && !st.install_running && !st.install_ok) {
                    if (hit_box(cx, cy, 510, 456, 100, 34)) st.step = 2;
                    else if (hit_box(cx, cy, 730, 456, 110, 34)) quit = 1;
                } else if (st.step == 4) {
                    if (hit_box(cx, cy, 224, 200, 580, 22)) st.opt_launch_now = !st.opt_launch_now;
                    else if (hit_box(cx, cy, 730, 456, 110, 34)) {
                        if (st.opt_launch_now) launch_installed_game();
                        quit = 1;
                    }
                }
            }
        }

        /* Background & Victorian brass sidebar */
        fill_rect(ren, 0, 0, WIN_W, WIN_H, 24, 20, 16);
        fill_rect(ren, 0, 0, 198, WIN_H - 64, 34, 26, 18);
        fill_rect(ren, 198, 0, 2, WIN_H - 64, 152, 116, 62);
        fill_rect(ren, 0, WIN_H - 64, WIN_W, 64, 18, 15, 12);
        fill_rect(ren, 0, WIN_H - 64, WIN_W, 1, 120, 94, 54);

        /* Sidebar gear/arcane badge & title */
        fill_rect(ren, 22, 22, 154, 72, 22, 17, 13);
        draw_rect(ren, 22, 22, 154, 72, 196, 154, 82);
        draw_text(ren, 40, 36, "ARCANUM", 2, 238, 204, 126, 20);
        draw_text(ren, 44, 62, "arcport v" ARCANUM_SETUP_VERSION, 1, 188, 166, 132, 30);

        const char *steps[5] = {
            "1. Welcome", "2. Game Files", "3. Options", "4. Install", "5. Finish"
        };
        for (int i = 0; i < 5; i++) {
            int active = (i == st.step);
            if (active) {
                fill_rect(ren, 14, 118 + i * 38, 172, 28, 76, 56, 30);
                draw_rect(ren, 14, 118 + i * 38, 172, 28, 212, 174, 102);
            }
            draw_text(ren, 24, 128 + i * 38, steps[i], 1,
                      active ? 250 : 165, active ? 236 : 154, active ? 200 : 138, 30);
        }

        if (st.step == 0) {
            draw_text(ren, 224, 28, "Arcanum: Native 64-Bit Port Setup", 2, 248, 240, 222, 40);
            draw_text(ren, 224, 68, "Install native C11 & SDL2 arcport engine (Linux x86_64/ARM64).", 1, 214, 204, 186, 70);
            draw_text(ren, 224, 92, "Legal Note (GPLv3 / Clean-Room): Ships ZERO original game files.", 1, 218, 184, 112, 70);
            draw_text(ren, 224, 108, "Requires your own DRM-free GOG.com installer or Arcanum directory.", 1, 192, 184, 168, 70);
            draw_text(ren, 224, 122, "Unofficial fan port. Not affiliated with Troika, Sierra, Activision.", 1, 192, 184, 168, 70);

            fill_rect(ren, 224, 140, 610, 146, 32, 26, 20);
            draw_rect(ren, 224, 140, 610, 146, 132, 104, 64);
            draw_text(ren, 240, 158, "What arcport v" ARCANUM_SETUP_VERSION " includes:", 1, 242, 216, 156, 66);
            draw_text(ren, 248, 182, "- HighRes 16:10 (960x600) + classic 4:3 (800x600) pixel renderer", 1, 224, 218, 206, 66);
            draw_text(ren, 248, 202, "- 1P solo (--no-coop) or 1-2P Couch Co-op shared camera & vote", 1, 224, 218, 206, 66);
            draw_text(ren, 248, 222, "- Native .DAT/.ART/.SEC/.MOB/.PRO/.SCR/.DLG + UAP 2.0.2 WorldMap", 1, 224, 218, 206, 66);
            draw_text(ren, 248, 242, "- Steam Deck / MSI Claw / Khadas VIM1S handheld gamepad support", 1, 224, 218, 206, 66);
            draw_text(ren, 248, 262, "- Offline XDG shortcuts + ~/.local/bin/arcanum-native-port", 1, 224, 218, 206, 66);

            ui_button b_cancel = { 620, 456, 100, 34, "Cancel", 0, 1 };
            ui_button b_next   = { 730, 456, 110, 34, "Next >", 1, 1 };
            draw_button(ren, &b_cancel, mx, my);
            draw_button(ren, &b_next, mx, my);
        } else if (st.step == 1) {
            draw_text(ren, 224, 28, "Select Your Arcanum Game Files", 2, 248, 240, 222, 40);
            draw_text(ren, 224, 64, "Choose your GOG installer (.exe) OR an installed Arcanum folder:", 1, 208, 198, 182, 70);

            fill_rect(ren, 224, 96, 610, 42, 32, 26, 20);
            draw_rect(ren, 224, 96, 610, 42, 132, 104, 64);
            draw_text(ren, 234, 112,
                      st.gog_path[0] ? st.gog_path : "<None selected - click Browse below>",
                      1, st.gog_path[0] ? 160 : 210, st.gog_path[0] ? 236 : 160, 150, 64);

            ui_button b_exe = { 224, 152, 165, 30, "Browse GOG .exe...", 0, 1 };
            ui_button b_dir = { 399, 152, 195, 30, "Browse Game Folder...", 0, 1 };
            draw_button(ren, &b_exe, mx, my);
            draw_button(ren, &b_dir, mx, my);

            int ok = wizard_source_ok(&st);
            draw_text(ren, 224, 196,
                      ok ? "Verified: Arcanum source detected and ready."
                         : "Tip: Pick setup_arcanum_*.exe (requires 'innoextract') or game folder.",
                      1, ok ? 140 : 220, ok ? 230 : 185, ok ? 140 : 105, 68);

            draw_text(ren, 224, 232, "Optional: Unofficial Arcanum Patch 2.0.2 (.exe):", 1, 208, 198, 182, 68);
            fill_rect(ren, 224, 250, 610, 32, 32, 26, 20);
            draw_rect(ren, 224, 250, 610, 32, 110, 92, 62);
            draw_text(ren, 234, 262,
                      st.uap_path[0] ? st.uap_path : "<None (optional UAP 2.0.2 overlay)>",
                      1, 195, 190, 178, 64);

            ui_button b_uap = { 224, 290, 175, 30, "Browse UAP .exe...", 0, 1 };
            ui_button b_clr = { 409, 290, 96,  30, "Clear", 0, st.uap_path[0] != '\0' };
            draw_button(ren, &b_uap, mx, my);
            draw_button(ren, &b_clr, mx, my);

            ui_button b_back = { 510, 456, 100, 34, "< Back", 0, 1 };
            ui_button b_next = { 730, 456, 110, 34, "Next >", 1, ok };
            draw_button(ren, &b_back, mx, my);
            draw_button(ren, &b_next, mx, my);
        } else if (st.step == 2) {
            draw_text(ren, 224, 28, "Port & Co-op Configuration", 2, 248, 240, 222, 40);
            draw_text(ren, 224, 68, "Customize display, co-op and controller defaults:", 1, 208, 198, 182, 70);

            draw_checkbox(ren, 224, 130, st.opt_widescreen,
                          "Widescreen 16:10 (960x600 HighRes)  [off = 800x600 4:3]", mx, my);
            draw_checkbox(ren, 224, 166, st.opt_coop,
                          "Enable 1-2 Player Couch Co-op (shared camera + companion)", mx, my);
            draw_checkbox(ren, 224, 202, st.opt_fullscreen,
                          "Launch in Fullscreen Desktop mode (recommended for handhelds)", mx, my);
            draw_checkbox(ren, 224, 238, st.opt_compact,
                          "Compact F10 HUD layout (recommended for 7-inch screens)", mx, my);
            draw_checkbox(ren, 224, 274, st.opt_shortcuts,
                          "Create Desktop & Application Menu shortcuts", mx, my);
            draw_checkbox(ren, 224, 310, st.opt_launch_now,
                          "Launch Arcanum immediately after Setup finishes", mx, my);

            ui_button b_back = { 510, 456, 100, 34, "< Back", 0, 1 };
            ui_button b_inst = { 730, 456, 110, 34, "Install", 1, 1 };
            draw_button(ren, &b_back, mx, my);
            draw_button(ren, &b_inst, mx, my);
        } else if (st.step == 3) {
            draw_text(ren, 224, 28, "Installing Arcanum Port...", 2, 248, 240, 222, 40);

            pthread_mutex_lock(&st.mtx);
            int pct = st.progress_pct;
            char sline[120];
            snprintf(sline, sizeof sline, "%s", st.status_line);
            char log_copy[MAX_LOGS][120];
            int lcnt = st.log_count;
            for (int i = 0; i < lcnt; i++) {
                memcpy(log_copy[i], st.logs[i], sizeof log_copy[0]);
            }
            pthread_mutex_unlock(&st.mtx);

            draw_text(ren, 224, 72, sline, 1, 212, 180, 116, 66);
            fill_rect(ren, 224, 100, 610, 22, 34, 28, 22);
            fill_rect(ren, 226, 102, (606 * pct) / 100, 18, 178, 130, 56);
            draw_rect(ren, 224, 100, 610, 22, 212, 174, 102);

            fill_rect(ren, 224, 140, 610, 280, 18, 15, 12);
            draw_rect(ren, 224, 140, 610, 280, 110, 90, 58);
            for (int i = 0; i < lcnt; i++) {
                draw_text(ren, 234, 150 + i * 21, log_copy[i], 1, 200, 198, 188, 64);
            }

            if (!st.install_running && !st.install_ok) {
                ui_button b_back  = { 510, 456, 100, 34, "< Back", 0, 1 };
                ui_button b_close = { 730, 456, 110, 34, "Close", 1, 1 };
                draw_button(ren, &b_back, mx, my);
                draw_button(ren, &b_close, mx, my);
            }
        } else {
            draw_text(ren, 224, 28, "Installation Complete", 2, 160, 236, 150, 40);
            draw_text(ren, 224, 76, "Arcanum Native 64-Bit Port (arcport v" ARCANUM_SETUP_VERSION ") is ready!", 1, 232, 226, 212, 68);
            draw_text(ren, 224, 106, "CLI Launcher: ~/.local/bin/arcanum-native-port", 1, 196, 186, 166, 68);
            draw_text(ren, 224, 128, "Save Data: ~/.local/share/arcport/saves", 1, 196, 186, 166, 68);
            draw_checkbox(ren, 224, 200, st.opt_launch_now,
                          "Launch Arcanum: Of Steamworks & Magick Obscura now", mx, my);

            ui_button b_fin = { 730, 456, 110, 34, "Finish", 1, 1 };
            draw_button(ren, &b_fin, mx, my);
        }

        if (st.browser.active) {
            fill_rect(ren, 60, 56, 740, 412, 26, 22, 17);
            draw_rect(ren, 60, 56, 740, 412, 212, 174, 102);
            draw_text(ren, 80, 72,
                      st.browser.pick_dir ? "Select Arcanum Game Folder"
                                          : "Select Installer File (.exe)",
                      1, 242, 218, 160, 64);
            draw_text(ren, 80, 92, st.browser.cur_dir, 1, 186, 176, 156, 74);

            fill_rect(ren, 80, 115, 700, 290, 18, 15, 12);
            draw_rect(ren, 80, 115, 700, 290, 120, 96, 58);

            for (int r = 0; r < 11; r++) {
                int idx = st.browser.scroll + r;
                if (idx >= st.browser.count) break;
                int ry = 115 + r * 26;
                if (hit_box(mx, my, 80, ry, 700, 26)) {
                    fill_rect(ren, 81, ry, 698, 25, 62, 48, 30);
                }
                char label[280];
                snprintf(label, sizeof label, "%s%s",
                         st.browser.entries[idx].is_dir ? "[DIR] " : "      ",
                         st.browser.entries[idx].name);
                draw_text(ren, 90, ry + 9, label, 1,
                          st.browser.entries[idx].is_dir ? 236 : 210,
                          st.browser.entries[idx].is_dir ? 202 : 210,
                          st.browser.entries[idx].is_dir ? 128 : 206, 74);
            }

            if (st.browser.pick_dir) {
                ui_button b_use = { 530, 420, 130, 32, "Use This Folder", 1, 1 };
                draw_button(ren, &b_use, mx, my);
            }
            ui_button b_cancel = { 670, 420, 110, 32, "Cancel", 0, 1 };
            draw_button(ren, &b_cancel, mx, my);
        }

        SDL_RenderPresent(ren);
        SDL_Delay(16);
    }

    if (worker_started) {
        pthread_join(worker, NULL);
    }
    pthread_mutex_destroy(&st.mtx);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
