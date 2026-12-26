/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gpu_shader.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned GLenum, GLuint;
typedef int GLint, GLsizei;
typedef unsigned char GLboolean;
enum {
    GL_VERTEX_SHADER = 0x8B31, GL_FRAGMENT_SHADER = 0x8B30, GL_COMPILE_STATUS = 0x8B81,
    GL_LINK_STATUS = 0x8B82, GL_CURRENT_PROGRAM = 0x8B8D, GL_VIEWPORT = 0x0BA2,
    GL_ARRAY_BUFFER = 0x8892, GL_ARRAY_BUFFER_BINDING = 0x8894, GL_STATIC_DRAW = 0x88E4,
    GL_ATTR_ENABLED = 0x8622, GL_ATTR_SIZE = 0x8623, GL_ATTR_STRIDE = 0x8624,
    GL_ATTR_TYPE = 0x8625, GL_ATTR_POINTER = 0x8645, GL_ATTR_NORMALIZED = 0x886A,
    GL_ATTR_BUFFER = 0x889F, GL_FLOAT = 0x1406, GL_TRIANGLE_STRIP = 5,
    GL_ACTIVE_TEXTURE = 0x84E0, GL_TEXTURE0 = 0x84C0, GL_TEXTURE_2D = 0x0DE1,
    GL_TEXTURE_BINDING_2D = 0x8069, GL_TEXTURE_RECTANGLE = 0x84F5, GL_RECT_BINDING = 0x84F6,
    GL_BLEND = 0x0BE2, GL_SCISSOR_TEST = 0x0C11, GL_DEPTH_TEST = 0x0B71,
    GL_STENCIL_TEST = 0x0B90, GL_CULL_FACE = 0x0B44
};

#if defined(_WIN32) && !defined(__CYGWIN__)
#define ARC_GL_APIENTRY __stdcall
#else
#define ARC_GL_APIENTRY
#endif

#define GL_PROCS(X) \
    X(GLuint, CreateShader, (GLenum)) X(void, DeleteShader, (GLuint)) \
    X(void, ShaderSource, (GLuint, GLsizei, const char *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(GLuint, CreateProgram, (void)) X(void, DeleteProgram, (GLuint)) \
    X(void, AttachShader, (GLuint, GLuint)) X(void, BindAttribLocation, (GLuint, GLuint, const char *)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) X(void, UseProgram, (GLuint)) \
    X(GLint, GetAttribLocation, (GLuint, const char *)) X(GLint, GetUniformLocation, (GLuint, const char *)) \
    X(void, Uniform1i, (GLint, GLint)) X(void, Uniform4fv, (GLint, GLsizei, const float *)) \
    X(void, GetIntegerv, (GLenum, GLint *)) X(GLenum, GetError, (void)) \
    X(GLboolean, IsEnabled, (GLenum)) X(void, Enable, (GLenum)) X(void, Disable, (GLenum)) \
    X(void, ActiveTexture, (GLenum)) X(void, BindTexture, (GLenum, GLuint)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) X(void, DeleteBuffers, (GLsizei, const GLuint *)) \
    X(void, BindBuffer, (GLenum, GLuint)) X(void, BufferData, (GLenum, ptrdiff_t, const void *, GLenum)) \
    X(void, GetVertexAttribiv, (GLuint, GLenum, GLint *)) \
    X(void, GetVertexAttribPointerv, (GLuint, GLenum, void **)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, EnableVertexAttribArray, (GLuint)) X(void, DisableVertexAttribArray, (GLuint)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) X(void, DrawArrays, (GLenum, GLint, GLsizei))

struct arc_gpu_shader {
#define DECLARE(ret, name, args) ret (ARC_GL_APIENTRY *name) args;
    GL_PROCS(DECLARE)
#undef DECLARE
    SDL_Renderer *renderer;
    SDL_GLContext context;
    GLuint program, quad;
    GLint position, scene, config, points, colors;
    int failed, es, rectangle, has_bgra_ext;
};

static const char vertex_gl[] =
    "attribute vec2 pos; varying vec2 uv;\n"
    "void main(){ uv=pos*vec2(.5,-.5)+.5; gl_Position=vec4(pos,0.,1.); }\n";

static const char vertex_es[] =
    "attribute vec2 pos; uniform vec4 cfg[5]; varying vec2 uv,v0,vd;\n"
    "void main(){\n"
    " vec2 u=pos*vec2(.5,-.5)+.5;\n"
    " uv=vec2(u.x,mix(u.y,1.-u.y,cfg[4].y));\n"
    " v0=uv*cfg[3].zw;\n"
    " vd=v0+cfg[3].xy;\n"
    " gl_Position=vec4(pos,0.,1.);\n"
    "}\n";

/* Clamp v0 and vd per fragment by half a texel to protect padded textures while
 * keeping a uniform 1-texel offset across the screen. */
static const char fragment_es[] =
    "precision mediump float;\n"
    "varying vec2 uv,v0,vd; uniform sampler2D scene;\n"
    "uniform vec4 cfg[5];\n"
    "void main(){\n"
    " vec2 h=.5*cfg[3].xy; vec2 hi=max(cfg[3].zw-h,h);\n"
    " vec3 c=texture2D(scene,clamp(v0,h,hi)).rgb;\n"
    " vec3 d=texture2D(scene,clamp(vd,h,hi)).rgb;\n"
    " c=mix(c,c.bgr,cfg[4].x); d=mix(d,d.bgr,cfg[4].x);\n"
    " vec3 lum=vec3(.21,.72,.07);\n"
    " float g=dot(c-d,lum);\n"
    " vec3 bl=max(c-.68,0.);\n"
    " c=max(c+mix(.26,.40,cfg[2].w)*(c-d),0.);\n"
    " float wet=cfg[0].y;\n"
    " float sdiff=clamp(cfg[1].z+g*(cfg[1].x+cfg[1].y)*2.2,0.,1.5);\n"
    " float snh=clamp(.5+.5*cfg[1].z+g*1.8,0.,1.);\n"
    " float ssp=snh*snh; ssp*=ssp; ssp*=ssp;\n"
    " c=c*(1.+cfg[2].rgb*(.42*sdiff+(.08+.55*wet)*ssp))+mix(.22,.34,cfg[2].w)*bl;\n"
    " vec3 x=min(c,1.35);\n"
    " c=x*(1.24-.36*x);\n"
    " c=mix(vec3(dot(c,lum)),c,1.15);\n"
    " c*=1.+cfg[0].z*vec3(.14,.04,-.10)+cfg[0].w*vec3(-.10,.02,.14);\n"
    " vec2 vg=uv-.5;\n"
    " c*=1.-cfg[1].w*clamp((dot(vg,vg)-.15)*2.5,0.,1.);\n"
    " gl_FragColor=vec4(clamp(c,0.,1.),1.);\n"
    "}\n";

static const char fragment_gl[] =
    "varying vec2 uv; uniform sampler2D scene; uniform vec4 cfg[5],point[4],color[4];\n"
    "vec3 tap(vec2 p){ vec2 h=.5*cfg[3].xy; vec3 c=texture2D(scene,clamp(p*cfg[3].zw,h,cfg[3].zw-h)).rgb;"
    " return mix(c,c.bgr,cfg[4].x); }\n"
    "float lum(vec3 c){ return dot(c,vec3(.2126,.7152,.0722)); }\n"
    "vec3 light(vec3 n,vec3 l,vec3 c,float wet){"
    " float nh=max(dot(n,normalize(l+vec3(0.,0.,1.))),0.);"
    " float s2=nh*nh,s4=s2*s2,s8=s4*s4; float spec=mix(s8,s8*s8,wet);"
    " return c*(.45*max(dot(n,l),0.)+(.06+.55*wet)*spec); }\n"
    "void main(){ vec2 puv=vec2(uv.x,mix(uv.y,1.-uv.y,cfg[4].y)); vec2 p=puv; float t=cfg[0].x,wet=clamp(cfg[0].y,0.,1.);\n"
    " for(int i=0;i<4;i++){\n"
    "  if(color[i].a>.5 && point[i].w>.001){\n"
    "   vec2 d=(puv-point[i].xy)*cfg[4].zw; float r=point[i].z;\n"
    "   if(abs(d.x)<r && d.y<0. && d.y>-2.*r){\n"
    "    float heat=(1.-smoothstep(0.,r,abs(d.x)))*smoothstep(-2.*r,-.2*r,d.y)*(1.-smoothstep(-.2*r,0.,d.y));"
    "    p.x+=.003*heat*color[i].a*clamp(point[i].w,0.,1.)*sin(d.y*115.+t*9.);\n"
    "   }\n"
    "  }\n"
    " }\n"
    " vec2 s=cfg[3].xy/cfg[3].zw; vec3 c=tap(p),l=tap(p-vec2(s.x,0.)),r=tap(p+vec2(s.x,0.)),"
    " a=tap(p-vec2(0.,s.y)),b=tap(p+vec2(0.,s.y));\n"
    " vec3 n=normalize(vec3(2.*vec2(lum(l)-lum(r),lum(a)-lum(b)),1.));"
    " vec3 lit=light(n,cfg[1].xyz,cfg[2].rgb,wet);\n"
    " for(int i=0;i<4;i++){\n"
    "  if(point[i].w>.001){\n"
    "   vec2 d=(point[i].xy-p)*cfg[4].zw; float r0=point[i].z;"
    "   float d2=dot(d,d), r2=r0*r0;\n"
    "   if(d2<r2){\n"
    "    float att=1.-d2/r2;"
    "    lit+=light(n,normalize(vec3(d,.35*r0)),color[i].rgb,wet)*point[i].w*att*att;\n"
    "   }\n"
    "  }\n"
    " }\n"
    " vec3 lo=min(c,min(min(l,r),min(a,b))), hi=max(c,max(max(l,r),max(a,b)));"
    " vec3 w=-mix(.12,.20,cfg[2].w)*clamp(min(lo,1.-hi)*2.,0.,1.);"
    " vec3 bloom=max(c-.68,0.)+max(l-.68,0.)+max(r-.68,0.)+max(a-.68,0.)+max(b-.68,0.);\n"
    " c=max((c+w*(l+r+a+b))/(1.+4.*w),0.)*(1.+lit)+mix(.09,.15,cfg[2].w)*bloom;\n"
    " c=clamp((c*(2.51*c+.03))/(c*(2.43*c+.59)+.14),0.,1.);"
    " c=mix(vec3(lum(c)),c,1.+.18*(1.-max(c.r,max(c.g,c.b))+min(c.r,min(c.g,c.b))));"
    " c*=1.+cfg[0].z*vec3(.14,.04,-.10)+cfg[0].w*vec3(-.10,.02,.14);"
    " c*=1.-cfg[1].w*smoothstep(.15,.55,dot(puv-.5,puv-.5));\n"
    " float noise=fract(52.9829189*fract(dot(fract(gl_FragCoord.xy*.0625)*16.,vec2(.06711056,.00583715))));"
    " gl_FragColor=vec4(clamp(c+(noise-.5)/255.,0.,1.),1.); }\n";

static GLuint compile(arc_gpu_shader *s, GLenum type, const char *source)
{
    GLuint id = s->CreateShader(type);
    const char *parts[] = {s->es ? "#version 100\n" : "#version 120\n",
        s->es ? "precision mediump float;\n" : "",
        source};
    GLint ok = 0;
    if (!id) { return 0; }
    s->ShaderSource(id, 3, parts, NULL);
    s->CompileShader(id);
    s->GetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) { s->DeleteShader(id); return 0; }
    return id;
}

arc_gpu_shader *arc_gpu_shader_create(void) { return calloc(1, sizeof(arc_gpu_shader)); }

int arc_gpu_shader_is_es(const arc_gpu_shader *s) { return s && s->program && s->es; }

void arc_gpu_shader_destroy(arc_gpu_shader *s)
{
    if (s && s->context == SDL_GL_GetCurrentContext()) {
        if (s->quad) { s->DeleteBuffers(1, &s->quad); }
        if (s->program) { s->DeleteProgram(s->program); }
    }
    free(s);
}

int arc_gpu_shader_ready(arc_gpu_shader *s, SDL_Renderer *ren)
{
    if (!s || s->failed) { return -1; }
    if (!ren || SDL_RenderFlush(ren) < 0 || !SDL_GL_GetCurrentContext()) { goto fail; }
    if (s->program) {
        if (s->renderer != ren || s->context != SDL_GL_GetCurrentContext()) { goto fail; }
        return 1;
    }
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(ren, &info) < 0) { goto fail; }
    s->es = strcmp(info.name, "opengles2") == 0;
    if (!s->es && strcmp(info.name, "opengl") != 0) { goto fail; }
    s->context = SDL_GL_GetCurrentContext();
    s->renderer = ren;
    s->has_bgra_ext = SDL_GL_ExtensionSupported("GL_EXT_texture_format_BGRA8888");
    s->rectangle = !s->es && (SDL_GL_ExtensionSupported("GL_ARB_texture_rectangle") ||
                              SDL_GL_ExtensionSupported("GL_EXT_texture_rectangle") ||
                              SDL_GL_ExtensionSupported("GL_NV_texture_rectangle"));
#define LOAD(ret, name, args) do { \
        void *proc = SDL_GL_GetProcAddress("gl" #name); \
        _Static_assert(sizeof(s->name) == sizeof(proc), "GL pointer size"); \
        if (!proc) { goto fail; } \
        memcpy(&s->name, &proc, sizeof(proc)); \
    } while (0);
    GL_PROCS(LOAD)
#undef LOAD
    if (s->GetError()) { goto fail; }
    GLuint vs = compile(s, GL_VERTEX_SHADER, s->es ? vertex_es : vertex_gl);
    GLuint fs = compile(s, GL_FRAGMENT_SHADER, s->es ? fragment_es : fragment_gl);
    GLint linked = 0, buffer;
    if (vs && fs && (s->program = s->CreateProgram())) {
        s->AttachShader(s->program, vs); s->AttachShader(s->program, fs);
        s->BindAttribLocation(s->program, 3u, "pos");
        s->LinkProgram(s->program); s->GetProgramiv(s->program, GL_LINK_STATUS, &linked);
    }
    if (vs) { s->DeleteShader(vs); }
    if (fs) { s->DeleteShader(fs); }
    if (!linked) { goto fail; }
    s->position = s->GetAttribLocation(s->program, "pos");
    s->scene = s->GetUniformLocation(s->program, "scene");
    s->config = s->GetUniformLocation(s->program, "cfg[0]");
    s->points = s->GetUniformLocation(s->program, "point[0]");
    s->colors = s->GetUniformLocation(s->program, "color[0]");
    if (s->position != 3 || s->scene < 0 || s->config < 0 ||
        (!s->es && (s->points < 0 || s->colors < 0))) { goto fail; }
    static const float quad[] = {-1,-1, 1,-1, -1,1, 1,1};
    s->GetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
    s->GenBuffers(1, &s->quad);
    if (!s->quad) { goto fail; }
    s->BindBuffer(GL_ARRAY_BUFFER, s->quad);
    s->BufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    s->BindBuffer(GL_ARRAY_BUFFER, (GLuint)buffer);
    if (!s->GetError()) { return 1; }
fail:
    if (s->context && s->context == SDL_GL_GetCurrentContext()) {
        if (s->quad) { s->DeleteBuffers(1, &s->quad); s->quad = 0; }
        if (s->program) { s->DeleteProgram(s->program); s->program = 0; }
    }
    s->failed = 1;
    return -1;
}

int arc_gpu_shader_present_world(arc_gpu_shader *s, SDL_Renderer *ren, SDL_Texture *world_tex,
                                 int dst_w, int dst_h, const arc_gpu_shader_params *p)
{
    static const GLenum caps[] = {GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_CULL_FACE};
    static const GLenum attrs[] = {GL_ATTR_ENABLED, GL_ATTR_SIZE, GL_ATTR_TYPE, GL_ATTR_NORMALIZED, GL_ATTR_STRIDE, GL_ATTR_BUFFER};
    GLboolean enabled[SDL_arraysize(caps)], tex_enabled = 0, rect_enabled = 0;
    GLint attr[SDL_arraysize(attrs)], viewport[4], program, active, tex, rect = 0, buffer, bound_tex;
    void *pointer;
    int w, h, out_w, out_h, rc = -1;
    Uint32 format;
    float u, v;
    if (arc_gpu_shader_ready(s, ren) < 0) { return -1; }
    SDL_Texture *tgt = SDL_GetRenderTarget(ren);
    if (!p || !world_tex || dst_w <= 0 || dst_h <= 0 ||
        SDL_QueryTexture(world_tex, &format, NULL, &w, &h) < 0 || w <= 0 || h <= 0 ||
        (tgt ? SDL_QueryTexture(tgt, NULL, NULL, &out_w, &out_h) :
               SDL_GetRendererOutputSize(ren, &out_w, &out_h)) < 0 || dst_w > out_w || dst_h > out_h ||
        (format != SDL_PIXELFORMAT_ARGB8888 && format != SDL_PIXELFORMAT_ABGR8888 &&
         format != SDL_PIXELFORMAT_RGB888 && format != SDL_PIXELFORMAT_BGR888) || s->GetError()) { goto fail; }

    GLuint pos = (GLuint)s->position;
    s->GetIntegerv(GL_CURRENT_PROGRAM, &program); s->GetIntegerv(GL_VIEWPORT, viewport);
    s->GetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer); s->GetIntegerv(GL_ACTIVE_TEXTURE, &active);
    for (size_t i = 0; i < SDL_arraysize(attrs); ++i) { s->GetVertexAttribiv(pos, attrs[i], &attr[i]); }
    s->GetVertexAttribPointerv(pos, GL_ATTR_POINTER, &pointer);
    for (size_t i = 0; i < SDL_arraysize(caps); ++i) { enabled[i] = s->IsEnabled(caps[i]); }
    s->ActiveTexture(GL_TEXTURE0); s->GetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    if (!s->es) { tex_enabled = s->IsEnabled(GL_TEXTURE_2D); }
    if (s->rectangle) { s->GetIntegerv(GL_RECT_BINDING, &rect); rect_enabled = s->IsEnabled(GL_TEXTURE_RECTANGLE); }
    s->BindTexture(GL_TEXTURE_2D, 0);
    if (SDL_GL_BindTexture(world_tex, &u, &v) == 0) {
        s->GetIntegerv(GL_TEXTURE_BINDING_2D, &bound_tex);
        if (bound_tex && u > 0 && v > 0) {
            float max_dim = (float)(dst_w > dst_h ? dst_w : dst_h);
            float sx = p->sun_x, sy = p->sun_y, sz = p->sun_z;
            float sl = sqrtf(sx*sx + sy*sy + sz*sz);
            if (sl > 1e-4f) {
                sx /= sl;
                sy /= sl;
                sz /= sl;
            } else {
                sx = sy = 0.0f;
                sz = 1.0f;
            }
            float time = s->es ? 0.0f : p->time_s;
            float wetness = fminf(fmaxf(p->wetness, 0.0f), 1.0f);
            const float cfg[5][4] = {{time,wetness,p->grade_warm,p->grade_cool},
                {sx,sy,sz,p->vignette}, {p->sun_r,p->sun_g,p->sun_b,p->ultra != 0},
                {u/w,v/h,u,v}, {s->es && (format == SDL_PIXELFORMAT_ARGB8888 || format == SDL_PIXELFORMAT_RGB888) &&
                                !s->has_bgra_ext, tgt ? 1.0f : 0.0f,
                                (float)dst_w / max_dim, (float)dst_h / max_dim}};
            float points[4][4] = {{0}}, colors[4][4] = {{0}};
            int light_count = p->light_count < 4 ? p->light_count : 4;
            if (!s->es) {
                for (int i = 0; i < light_count; ++i) {
                    const arc_gpu_shader_light *l = &p->lights[i];
                    memcpy(points[i], (float[]){l->u,l->v,l->radius_uv,l->intensity}, sizeof(points[i]));
                    memcpy(colors[i], (float[]){l->r,l->g,l->b,l->is_fire}, sizeof(colors[i]));
                }
            }
            for (size_t i = 0; i < SDL_arraysize(caps); ++i) { s->Disable(caps[i]); }
            if (tgt) { s->Viewport(0, 0, dst_w, dst_h); }
            else { s->Viewport((out_w-dst_w)/2, (out_h-dst_h+1)/2, dst_w, dst_h); }
            s->UseProgram(s->program); s->Uniform1i(s->scene, 0);
            s->Uniform4fv(s->config, 5, cfg[0]);
            if (!s->es) {
                s->Uniform4fv(s->points, 4, points[0]);
                s->Uniform4fv(s->colors, 4, colors[0]);
            }
            s->BindBuffer(GL_ARRAY_BUFFER, s->quad); s->EnableVertexAttribArray(pos);
            s->VertexAttribPointer(pos, 2, GL_FLOAT, 0, 0, NULL);
            s->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            rc = s->GetError() ? -1 : 0;
            s->BindBuffer(GL_ARRAY_BUFFER, (GLuint)attr[5]);
            s->VertexAttribPointer(pos, attr[1], (GLenum)attr[2], (GLboolean)attr[3], attr[4], pointer);
            if (!attr[0]) { s->DisableVertexAttribArray(pos); }
            s->BindBuffer(GL_ARRAY_BUFFER, (GLuint)buffer);
            s->UseProgram((GLuint)program); s->Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            for (size_t i = 0; i < SDL_arraysize(caps); ++i) { if (enabled[i]) { s->Enable(caps[i]); } }
        }
        if (SDL_GL_UnbindTexture(world_tex) < 0) { rc = -1; }
    }
    s->BindTexture(GL_TEXTURE_2D, (GLuint)tex);
    if (!s->es) { (tex_enabled ? s->Enable : s->Disable)(GL_TEXTURE_2D); }
    if (s->rectangle) {
        s->BindTexture(GL_TEXTURE_RECTANGLE, (GLuint)rect);
        (rect_enabled ? s->Enable : s->Disable)(GL_TEXTURE_RECTANGLE);
    }
    s->ActiveTexture((GLenum)active);
    if (!s->GetError() && rc == 0) { return 0; }
fail:
    s->failed = 1;
    return -1;
}
