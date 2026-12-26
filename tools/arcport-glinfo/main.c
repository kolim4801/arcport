/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arcport-glinfo (B-045 spike aid) — a tiny GLES2 probe.
 *
 * Prints the SDL video driver, the chosen SDL render driver, and (when a GLES2
 * context can be created) GL_VENDOR / GL_RENDERER / GL_VERSION, the max texture
 * size and whether non-power-of-two textures are supported. If no GLES2 context
 * is available (headless/dummy driver, no GL, etc.) it prints a "no GLES2" line
 * and still exits 0 — it is a diagnostic, never a gate.
 *
 * GL entry points are loaded via SDL_GL_GetProcAddress and the handful of GL
 * enums/typedefs we need are declared locally, so the tool needs no GLES2
 * headers and builds wherever SDL2 does (D-033: SDL-only). */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal GL declarations (avoid a GLES2 header dependency). */
typedef unsigned int GL_enum;
typedef int          GL_int;
typedef unsigned char GL_ubyte;
#define GL_VENDOR            0x1F00
#define GL_RENDERER          0x1F01
#define GL_VERSION           0x1F02
#define GL_MAX_TEXTURE_SIZE  0x0D33

typedef const GL_ubyte *(SDLCALL *pfn_glGetString)(GL_enum);
typedef void (SDLCALL *pfn_glGetIntegerv)(GL_enum, GL_int *);

/* ISO C forbids a direct object->function pointer cast; copy the bits instead.
 * SDL_GL_GetProcAddress returns a void* that is really a function address. */
static void *gl_proc(const char *name)
{
    return SDL_GL_GetProcAddress(name);
}

/* True when GL_VERSION reports an OpenGL ES 3.0-or-newer context, where NPOT
 * textures are core (no extension needed). GLES version strings look like
 * "OpenGL ES 3.2 v1.r..."; parse the major number after the "ES " token. */
static int is_gles3_or_newer(const char *version)
{
    if (!version) return 0;
    const char *es = strstr(version, "ES ");
    return es && atoi(es + 3) >= 3;
}

/* Request an OpenGL ES 2.0 context. Must be re-asserted after any renderer is
 * created (that can reset GL attributes to desktop-GL defaults). */
static void request_gles2(void)
{
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
}

/* Report the active SDL video driver and the render driver SDL would choose
 * (via a throwaway renderer); harmless if it can't be created. */
static void report_drivers(SDL_Window *win)
{
    const char *vd = SDL_GetCurrentVideoDriver();
    printf("sdl_video_driver: %s\n", vd ? vd : "(none)");

    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
    SDL_Renderer *r = SDL_CreateRenderer(win, -1, 0);
    if (r) {
        SDL_RendererInfo info;
        if (SDL_GetRendererInfo(r, &info) == 0)
            printf("sdl_render_driver: %s%s\n", info.name,
                   (info.flags & SDL_RENDERER_ACCELERATED) ? " (accelerated)" : " (software)");
        SDL_DestroyRenderer(r);
    } else {
        printf("sdl_render_driver: (none: %s)\n", SDL_GetError());
    }
}

int main(void)
{
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("no GLES2: SDL_Init failed (%s)\n", SDL_GetError());
        return 0;
    }

    /* Ask for an OpenGL ES 2.0 context. */
    request_gles2();

    SDL_Window *win = SDL_CreateWindow("arcport-glinfo",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       64, 64, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!win) {
        printf("no GLES2: SDL_CreateWindow failed (%s)\n", SDL_GetError());
        SDL_Quit();
        return 0;
    }

    report_drivers(win);

    /* report_drivers created (and destroyed) a throwaway renderer, which can
     * reset the GL attributes to desktop-GL defaults; re-assert ES 2.0 so the
     * probe context below isn't accidentally a desktop-GL context. */
    request_gles2();

    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    if (!ctx) {
        printf("no GLES2: SDL_GL_CreateContext failed (%s)\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 0;
    }
    SDL_GL_MakeCurrent(win, ctx);

    int major = 0, minor = 0, profile = 0;
    SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &major);
    SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &minor);
    SDL_GL_GetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, &profile);
    printf("gl_context: %d.%d%s\n", major, minor,
           (profile & SDL_GL_CONTEXT_PROFILE_ES) ? " ES" : "");

    pfn_glGetString   get_string   = NULL;
    pfn_glGetIntegerv get_integerv = NULL;
    void *p_string   = gl_proc("glGetString");
    void *p_integerv = gl_proc("glGetIntegerv");
    memcpy(&get_string, &p_string, sizeof get_string);
    memcpy(&get_integerv, &p_integerv, sizeof get_integerv);
    if (!get_string || !get_integerv) {
        printf("no GLES2: glGetString/glGetIntegerv unavailable\n");
        SDL_GL_DeleteContext(ctx);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 0;
    }

    const GL_ubyte *vendor   = get_string(GL_VENDOR);
    const GL_ubyte *renderer = get_string(GL_RENDERER);
    const GL_ubyte *version  = get_string(GL_VERSION);
    printf("gl_vendor:   %s\n", vendor   ? (const char *)vendor   : "(null)");
    printf("gl_renderer: %s\n", renderer ? (const char *)renderer : "(null)");
    printf("gl_version:  %s\n", version  ? (const char *)version  : "(null)");

    GL_int max_tex = 0;
    get_integerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    printf("gl_max_texture_size: %d\n", (int)max_tex);

    /* NPOT: core in GLES3; in GLES2 it rides on GL_OES_texture_npot. The
     * 960x600 upload texture is NPOT, so this matters on Mali. Report full
     * support when the extension is advertised OR the context is GLES3+. */
    SDL_bool npot_ext = SDL_GL_ExtensionSupported("GL_OES_texture_npot");
    int gles3 = is_gles3_or_newer((const char *)version);
    if (npot_ext || gles3)
        printf("npot_textures: yes (%s)\n",
               gles3 ? "GLES3 core" : "GL_OES_texture_npot");
    else
        printf("npot_textures: limited/none (GLES2 base: clamp + no mipmap)\n");

    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
