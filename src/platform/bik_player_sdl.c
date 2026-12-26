/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "platform/bik_player_sdl.h"
#include <string.h>

#if defined(__unix__) || defined(__APPLE__)
#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include "fmt/bik.h"
#include "fmt/fmt.h"

enum { RING_FRAMES = 44100, POLL_MS = 20 };

struct arc_bik_player {
    arc_bik_info info;
    SDL_mutex *mu;
    SDL_cond *cv;
    SDL_Thread *video, *audio;
    SDL_atomic_t stop;
    pid_t video_pid, audio_pid;
    int video_fd, audio_fd, out_rate;
    int has_frame, video_eof, video_failed, audio_eof;
    int audio_started;
    uint32_t start_ticks;
    uint64_t frames_decoded, frames_rendered, audio_skip_frames;
    size_t frame_bytes, ring_read, ring_count;
    uint8_t *stage, *cur_frame;
    int16_t *ring;
    char *tmp_path;
};

static int has_ffmpeg_in_path(void)
{
    const char *dir = getenv("PATH");
    if (!dir) { return 0; }
    char *candidate = malloc(strlen(dir) + sizeof "./ffmpeg");
    if (!candidate) { return 0; }
    int found = 0;
    for (;;) {
        size_t len = strcspn(dir, ":");
        memcpy(candidate, dir, len);
        memcpy(candidate + len, len ? "/ffmpeg" : "ffmpeg", len ? 8u : 7u);
        found = access(candidate, X_OK) == 0;
        if (found || !dir[len]) { break; }
        dir += len + 1u;
    }
    free(candidate);
    return found;
}

static int write_temp(arc_bik_player *p, const uint8_t *data, size_t len)
{
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir) { dir = "/tmp"; }
    char *path = malloc(strlen(dir) + sizeof ".//arcbik_XXXXXX");
    if (!path) { return -1; }
    snprintf(path, strlen(dir) + sizeof ".//arcbik_XXXXXX", "%s%s/arcbik_XXXXXX",
             dir[0] == '/' ? "" : "./", dir);
    int fd = mkstemp(path);
    if (fd < 0) { free(path); return -1; }
    p->tmp_path = path;
    while (len) {
        ssize_t n = write(fd, data, len > 65536u ? 65536u : len);
        if (n < 0 && errno == EINTR) { continue; }
        if (n <= 0) { break; }
        data += (size_t)n;
        len -= (size_t)n;
    }
    int rc = close(fd);
    return len ? -1 : rc;
}

static int spawn_ffmpeg(char *const argv[], pid_t *pid_out, int *fd_out)
{
    int fds[2];
    if (pipe(fds) < 0) { return -1; }
    for (int i = 0; i < 2; ++i) {
        if (fds[i] <= STDERR_FILENO) {
            int fd = fcntl(fds[i], F_DUPFD, STDERR_FILENO + 1);
            if (fd < 0) { goto fail; }
            close(fds[i]);
            fds[i] = fd;
        }
        if (fcntl(fds[i], F_SETFD, FD_CLOEXEC) < 0) { goto fail; }
    }
    pid_t pid = fork();
    if (pid < 0) { goto fail; }
    if (pid == 0) {
        int null_fd = open("/dev/null", O_RDWR);
        if (null_fd < 0 || dup2(null_fd, STDERR_FILENO) < 0 ||
            dup2(null_fd, STDIN_FILENO) < 0 ||
            dup2(fds[1], STDOUT_FILENO) < 0) { _exit(127); }
        if (null_fd > STDERR_FILENO) { close(null_fd); }
        close(fds[0]);
        close(fds[1]);
        execvp("ffmpeg", argv);
        _exit(127);
    }
    close(fds[1]);
    *pid_out = pid;
    *fd_out = fds[0];
    return 0;
fail:
    close(fds[0]);
    close(fds[1]);
    return -1;
}

static ssize_t read_pipe(arc_bik_player *p, int fd, void *buf, size_t len)
{
    struct pollfd ready = { .fd = fd, .events = POLLIN };
    while (!SDL_AtomicGet(&p->stop)) {
        int rc = poll(&ready, 1, POLL_MS);
        if (rc == 0 || (rc < 0 && errno == EINTR)) { continue; }
        if (rc < 0) { break; }
        ssize_t n = read(fd, buf, len);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) { continue; }
        return n;
    }
    return -1;
}

static uint32_t elapsed_locked(const arc_bik_player *p)
{
    return (uint32_t)(SDL_GetTicks() - p->start_ticks);
}

static int video_worker(void *arg)
{
    arc_bik_player *p = arg;
    size_t used = 0;
    ssize_t n;
    int read_err = 0, partial = 0, exit_zero = 0;
    while ((n = read_pipe(p, p->video_fd, p->stage + used,
                          p->frame_bytes - used)) > 0) {
        used += (size_t)n;
        if (used < p->frame_bytes) { continue; }
        uint64_t ticks = p->frames_decoded * 1000u;
        uint64_t target = ticks > UINT64_MAX / p->info.fps_den ? UINT64_MAX :
                          ticks * p->info.fps_den / p->info.fps_num;
        SDL_LockMutex(p->mu);
        while (!SDL_AtomicGet(&p->stop) && elapsed_locked(p) < target) {
            SDL_CondWaitTimeout(p->cv, p->mu, POLL_MS);
        }
        if (!SDL_AtomicGet(&p->stop)) {
            memcpy(p->cur_frame, p->stage, p->frame_bytes);
            p->has_frame = 1;
            ++p->frames_decoded;
        }
        SDL_UnlockMutex(p->mu);
        used = 0;
    }
    if (!SDL_AtomicGet(&p->stop)) {
        if (n < 0) { read_err = 1; }
        if (n == 0 && used > 0) { partial = 1; }
        while (!SDL_AtomicGet(&p->stop)) {
            int st;
            pid_t rc = waitpid(p->video_pid, &st, WNOHANG);
            if (rc == p->video_pid) {
                p->video_pid = -1;
                exit_zero = WIFEXITED(st) && WEXITSTATUS(st) == 0;
                break;
            }
            if (rc < 0 && errno != EINTR) { break; }
            SDL_Delay(10);
        }
    }
    SDL_LockMutex(p->mu);
    if (!SDL_AtomicGet(&p->stop) &&
        (read_err || partial || p->frames_decoded == 0 || !exit_zero)) {
        p->video_failed = 1;
    }
    if (!p->video_failed && p->frames_decoded > 0) {
        uint64_t ticks = p->frames_decoded * 1000u;
        uint64_t target = ticks > UINT64_MAX / p->info.fps_den ? UINT64_MAX :
                          ticks * p->info.fps_den / p->info.fps_num;
        while (!SDL_AtomicGet(&p->stop) && elapsed_locked(p) < target) {
            SDL_CondWaitTimeout(p->cv, p->mu, POLL_MS);
        }
    }
    p->video_eof = 1;
    SDL_UnlockMutex(p->mu);
    return 0;
}

static int audio_worker(void *arg)
{
    arc_bik_player *p = arg;
    char rate[12];
    snprintf(rate, sizeof rate, "%d", p->out_rate);
    char *argv[] = { "ffmpeg", "-nostdin", "-f", "bink", "-i", p->tmp_path,
                    "-vn", "-f", "s16le", "-ac", "2", "-ar", rate, "-", NULL };
    uint8_t tmp[4096];
    size_t used = 0;
    if (spawn_ffmpeg(argv, &p->audio_pid, &p->audio_fd) == 0) {
        ssize_t n;
        while ((n = read_pipe(p, p->audio_fd, tmp + used, sizeof tmp - used)) > 0) {
            used += (size_t)n;
            size_t i = 0;
            SDL_LockMutex(p->mu);
            while (used - i >= 4u && !SDL_AtomicGet(&p->stop)) {
                if (!p->audio_started) {
                    uint64_t el_frames = ((uint64_t)elapsed_locked(p) *
                                          (uint64_t)p->out_rate) / 1000u;
                    if (el_frames > p->audio_skip_frames) {
                        p->audio_skip_frames = el_frames;
                    }
                    p->audio_started = 1;
                }
                if (p->audio_skip_frames) {
                    --p->audio_skip_frames;
                    i += 4u;
                    continue;
                }
                if (p->ring_count == RING_FRAMES) {
                    SDL_CondWaitTimeout(p->cv, p->mu, POLL_MS);
                    continue;
                }
                size_t pos = (p->ring_read + p->ring_count) % RING_FRAMES;
                for (size_t ch = 0; ch < 2u; ++ch, i += 2u) {
                    int sample = tmp[i] | ((int)tmp[i + 1u] << 8);
                    p->ring[pos * 2u + ch] = (int16_t)(sample < 32768 ? sample : sample - 65536);
                }
                ++p->ring_count;
            }
            SDL_UnlockMutex(p->mu);
            used -= i;
            memmove(tmp, tmp + i, used);
        }
    }
    SDL_LockMutex(p->mu);
    p->audio_eof = 1;
    SDL_UnlockMutex(p->mu);
    return 0;
}

arc_bik_player *arc_bik_player_open_mem(const uint8_t *data, size_t len, int rate)
{
    if (!has_ffmpeg_in_path()) { return NULL; }
    if (rate <= 0) { rate = 44100; }
    if (rate < 8000 || rate > 96000) { return NULL; }
    arc_bik *bk;
    arc_bik_info bi;
    if (arc_bik_open(data, len, &bk) != ARC_FMT_OK) { return NULL; }
    int rc = arc_bik_get_info(bk, &bi);
    arc_bik_free(bk);
    if (rc != ARC_FMT_OK || !bi.width || !bi.height || bi.width > 1920 ||
        bi.height > 1080 || !bi.fps_num || !bi.fps_den) { return NULL; }

    arc_bik_player *p = calloc(1, sizeof *p);
    if (!p) { return NULL; }
    p->info = bi;
    p->out_rate = rate;
    p->video_fd = p->audio_fd = -1;
    p->mu = SDL_CreateMutex();
    p->cv = SDL_CreateCond();
    p->frame_bytes = (size_t)bi.width * bi.height * 4u;
    p->stage = malloc(p->frame_bytes);
    p->cur_frame = malloc(p->frame_bytes);
    if (bi.audio_track_count) { p->ring = malloc(RING_FRAMES * 2u * sizeof *p->ring); }
    if (!p->mu || !p->cv || !p->stage || !p->cur_frame ||
        (bi.audio_track_count && !p->ring) || write_temp(p, data, len) < 0) {
        goto fail;
    }
    char *argv[] = { "ffmpeg", "-nostdin", "-f", "bink", "-i", p->tmp_path,
                    "-an", "-vsync", "0", "-f", "rawvideo", "-pix_fmt", "bgra", "-", NULL };
    if (spawn_ffmpeg(argv, &p->video_pid, &p->video_fd) < 0) { goto fail; }
    p->start_ticks = SDL_GetTicks();
    p->video = SDL_CreateThread(video_worker, "arc-bik-video", p);
    if (!p->video) { goto fail; }
    if (bi.audio_track_count) {
        p->audio = SDL_CreateThread(audio_worker, "arc-bik-audio", p);
        if (!p->audio) { goto fail; }
    }
    return p;
fail:
    arc_bik_player_close(p);
    return NULL;
}

size_t arc_bik_player_audio_src(void *ctx, int16_t *out, size_t frames)
{
    arc_bik_player *p = ctx;
    if (!p || !out || !frames || frames > SIZE_MAX / (2u * sizeof *out)) { return 0; }
    SDL_LockMutex(p->mu);
    size_t count = frames < p->ring_count ? frames : p->ring_count;
    for (size_t i = 0; i < count; ++i) {
        out[2u * i] = p->ring[2u * p->ring_read];
        out[2u * i + 1u] = p->ring[2u * p->ring_read + 1u];
        p->ring_read = (p->ring_read + 1u) % RING_FRAMES;
    }
    p->ring_count -= count;
    memset(out + count * 2u, 0, (frames - count) * 2u * sizeof *out);
    if (p->audio_started) { p->audio_skip_frames += (uint64_t)(frames - count); }
    SDL_CondBroadcast(p->cv);
    SDL_UnlockMutex(p->mu);
    return frames;
}

uint32_t arc_bik_player_elapsed_ms(const arc_bik_player *p)
{
    if (!p) { return 0; }
    SDL_LockMutex(p->mu);
    uint32_t elapsed = elapsed_locked(p);
    SDL_UnlockMutex(p->mu);
    return elapsed;
}

int arc_bik_player_has_audio(const arc_bik_player *p)
{
    return p && p->info.audio_track_count != 0;
}

int arc_bik_player_done(const arc_bik_player *p)
{
    if (!p) { return 1; }
    SDL_LockMutex(p->mu);
    uint64_t ticks = p->frames_decoded * 1000u;
    uint64_t target = ticks > UINT64_MAX / p->info.fps_den ? UINT64_MAX :
                      ticks * p->info.fps_den / p->info.fps_num;
    int done = p->video_failed || (p->video_eof &&
               (SDL_AtomicGet((SDL_atomic_t *)&p->stop) || !p->frames_decoded ||
                elapsed_locked(p) >= target) &&
               (!p->info.audio_track_count || (p->audio_eof && !p->ring_count)));
    SDL_UnlockMutex(p->mu);
    return done;
}

int arc_bik_player_failed(const arc_bik_player *p)
{
    if (!p) { return 1; }
    SDL_LockMutex(p->mu);
    int failed = p->video_failed != 0;
    SDL_UnlockMutex(p->mu);
    return failed;
}

int arc_bik_player_presented(const arc_bik_player *p)
{
    if (!p) { return 1; }
    SDL_LockMutex(p->mu);
    int presented = p->video_failed ||
                    SDL_AtomicGet((SDL_atomic_t *)&p->stop) ||
                    !p->frames_decoded || p->frames_rendered >= p->frames_decoded;
    SDL_UnlockMutex(p->mu);
    return presented;
}

int arc_bik_player_render_argb(arc_bik_player *p, uint32_t *dst, int w, int h, int stride)
{
    if (!p || !dst || w <= 0 || h <= 0 || stride < w) { return -1; }
    SDL_LockMutex(p->mu);
    if (p->video_failed || !p->has_frame) {
        int rc = p->video_failed ? -1 : 1;
        SDL_UnlockMutex(p->mu);
        return rc;
    }
    uint64_t sw = p->info.width, sh = p->info.height;
    int fw = w, fh = h;
    if ((uint64_t)w * sh > (uint64_t)h * sw) { fw = (int)((uint64_t)h * sw / sh); }
    else { fh = (int)((uint64_t)w * sh / sw); }
    if (!fw) { fw = 1; }
    if (!fh) { fh = 1; }
    int left = (w - fw) / 2, top = (h - fh) / 2;
    for (int y = 0; y < h; ++y) {
        uint32_t *row = dst + (size_t)y * (size_t)stride;
        for (int x = 0; x < w; ++x) { row[x] = 0xFF000000u; }
        if (y < top || y - top >= fh) { continue; }
        const uint8_t *src = p->cur_frame + (uint64_t)(y - top) * sh / (unsigned)fh * sw * 4u;
        for (int x = 0; x < fw; ++x) {
            const uint8_t *bgra = src + (uint64_t)x * sw / (unsigned)fw * 4u;
            row[left + x] = 0xFF000000u | ((uint32_t)bgra[2] << 16) |
                            ((uint32_t)bgra[1] << 8) | bgra[0];
        }
    }
    p->frames_rendered = p->frames_decoded;
    SDL_UnlockMutex(p->mu);
    return 0;
}

static void reap(pid_t *pid)
{
    if (*pid <= 0) { return; }
    kill(*pid, SIGTERM);
    int status;
    for (int i = 0; i < 50; ++i) {
        pid_t rc = waitpid(*pid, &status, WNOHANG);
        if (rc == *pid || (rc < 0 && errno != EINTR)) { *pid = -1; return; }
        if (rc == 0) { SDL_Delay(10); }
    }
    kill(*pid, SIGKILL);
    while (waitpid(*pid, &status, 0) < 0 && errno == EINTR) {}
    *pid = -1;
}

void arc_bik_player_close(arc_bik_player *p)
{
    if (!p) { return; }
    if (p->mu) {
        SDL_LockMutex(p->mu);
        SDL_AtomicSet(&p->stop, 1);
        if (p->cv) { SDL_CondBroadcast(p->cv); }
        SDL_UnlockMutex(p->mu);
    }
    if (p->video) { SDL_WaitThread(p->video, NULL); }
    if (p->audio) { SDL_WaitThread(p->audio, NULL); }
    if (p->video_fd >= 0) { close(p->video_fd); }
    if (p->audio_fd >= 0) { close(p->audio_fd); }
    reap(&p->video_pid);
    reap(&p->audio_pid);
    if (p->tmp_path) { unlink(p->tmp_path); }
    if (p->cv) { SDL_DestroyCond(p->cv); }
    if (p->mu) { SDL_DestroyMutex(p->mu); }
    free(p->tmp_path);
    free(p->stage);
    free(p->cur_frame);
    free(p->ring);
    free(p);
}

#else
arc_bik_player *arc_bik_player_open_mem(const uint8_t *data, size_t len, int rate)
{
    (void)data; (void)len; (void)rate;
    return NULL;
}

int arc_bik_player_render_argb(arc_bik_player *p, uint32_t *dst, int w, int h, int stride)
{
    (void)p; (void)dst; (void)w; (void)h; (void)stride;
    return -1;
}

size_t arc_bik_player_audio_src(void *ctx, int16_t *out, size_t frames)
{
    (void)ctx;
    if (out && frames <= SIZE_MAX / (2u * sizeof *out)) {
        memset(out, 0, frames * 2u * sizeof *out);
    }
    return frames;
}

uint32_t arc_bik_player_elapsed_ms(const arc_bik_player *p) { (void)p; return 0; }
int arc_bik_player_has_audio(const arc_bik_player *p) { (void)p; return 0; }
int arc_bik_player_done(const arc_bik_player *p) { (void)p; return 1; }
int arc_bik_player_failed(const arc_bik_player *p) { (void)p; return 1; }
int arc_bik_player_presented(const arc_bik_player *p) { (void)p; return 1; }
void arc_bik_player_close(arc_bik_player *p) { (void)p; }
#endif
