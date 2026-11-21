// OpenGL ES 1.1 (the fixed-function pipeline) as libgame.so sees it, built on the GLES2 layer
// in gles.c.  The game is 2D: vertex/colour/texcoord arrays, ortho and loaded matrices,
// MODULATE texturing (it imports no glTexEnv), alpha test and blending.  Two programs
// (shaders/ff, embedded by tools/embed_ff.py and packed into shaders.pak) cover every draw.
// Lighting, materials and normals are accepted and ignored.
#include "port/gles_backend.h"
#include "port/gl_shim.h"
#include "ff_shaders.h"
#include "port/heap_probe.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The GLES2 layer (gles.c).
void shim_glActiveTexture(uint32_t unit);
void shim_glAttachShader(uint32_t p, uint32_t s);
void shim_glBindAttribLocation(uint32_t p, uint32_t index, const char *name);
void shim_glBindBuffer(uint32_t target, uint32_t id);
void shim_glBindFramebuffer(uint32_t t, uint32_t id);
void shim_glBindTexture(uint32_t target, uint32_t id);
void shim_glBlendFuncSeparate(uint32_t a, uint32_t b, uint32_t c, uint32_t d);
void shim_glBlendEquationSeparate(uint32_t a, uint32_t b);
void shim_glBufferData(uint32_t target, intptr_t size, const void *data, uint32_t usage);
void shim_glBufferSubData(uint32_t target, intptr_t offset, intptr_t size, const void *data);
uint32_t shim_glCheckFramebufferStatus(uint32_t t);
void shim_glClear(uint32_t mask);
void shim_glClearColor(float r, float g, float b, float a);
void shim_glColorMask(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void shim_glCompileShader(uint32_t id);
uint32_t shim_glCreateProgram(void);
uint32_t shim_glCreateShader(uint32_t type);
void shim_glDeleteFramebuffers(int n, const uint32_t *ids);
void shim_glDeleteTextures(int n, const uint32_t *ids);
void shim_glDepthMask(uint8_t m);
void shim_glDisable(uint32_t c);
void shim_glDisableVertexAttribArray(uint32_t i);
void shim_glDrawArrays(uint32_t mode, int first, int count);
void shim_glDrawElements(uint32_t mode, int count, uint32_t type, const void *indices);
void shim_glEnable(uint32_t c);
void shim_glEnableVertexAttribArray(uint32_t i);
void shim_glFramebufferTexture2D(uint32_t t, uint32_t a, uint32_t tt, uint32_t id, int l);
void shim_glFrontFace(uint32_t m);
void shim_glGenBuffers(int n, uint32_t *out);
void shim_glGenFramebuffers(int n, uint32_t *out);
void shim_glGenTextures(int n, uint32_t *out);
uint32_t shim_glGetError(void);
void shim_glGetIntegerv(uint32_t name, int *v);
int shim_glGetUniformLocation(uint32_t id, const char *name);
void shim_glLinkProgram(uint32_t id);
void shim_glPixelStorei(uint32_t name, int value);
void shim_glReadPixels(int x, int y, int w, int h, uint32_t f, uint32_t t, void *p);
void shim_glScissor(int x, int y, int w, int h);
void shim_glShaderSource(uint32_t id, int count, const char *const *strings, const int *lengths);
void shim_glTexImage2D(uint32_t target, int level, int internal, int w, int h, int border, uint32_t format,
                       uint32_t type, const void *pixels);
void shim_glTexParameteri(uint32_t target, uint32_t name, int value);
void shim_glTexSubImage2D(uint32_t target, int level, int x, int y, int w, int h, uint32_t format, uint32_t type,
                          const void *pixels);
void shim_glUniform1i(int l, int v);
void shim_glUniform4fv(int l, int c, const float *v);
void shim_glUniformMatrix4fv(int l, int c, uint8_t t, const float *v);
void shim_glUseProgram(uint32_t id);
void shim_glVertexAttribPointer(uint32_t i, int size, uint32_t type, uint8_t normalized, int stride, const void *p);
void shim_glViewport(int x, int y, int w, int h);

#define GL_TEXTURE_2D 0x0DE1
#define GL_ALPHA_TEST 0x0BC0
#define GL_BLEND 0x0BE2
#define GL_DEPTH_TEST 0x0B71
#define GL_CULL_FACE 0x0B44
#define GL_SCISSOR_TEST 0x0C11
#define GL_STENCIL_TEST 0x0B90
#define GL_VERTEX_ARRAY 0x8074
#define GL_NORMAL_ARRAY 0x8075
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078
#define GL_MODELVIEW 0x1700
#define GL_PROJECTION 0x1701
#define GL_TEXTURE 0x1702
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_FLOAT 0x1406
#define GL_UNSIGNED_BYTE 0x1401

#define STACK_DEPTH 32

enum { ARR_VERTEX, ARR_COLOR, ARR_TEXCOORD, ARR_NORMAL, ARR_COUNT };
enum { LOC_POSITION, LOC_COLOR, LOC_TEXCOORD };

struct client_array {
    int enabled, size, stride;
    uint32_t type, buffer;
    const void *pointer;
};

struct ff_program {
    uint32_t id;
    int mvp, texmat, color, flags, alpha, tex;
};

static struct {
    int ready;
    float stack[3][STACK_DEPTH][16];
    int depth[3];
    int mode; // 0 modelview, 1 projection, 2 texture
    struct client_array arrays[ARR_COUNT];
    uint32_t array_buffer, element_buffer;
    int texture_2d, alpha_test, lighting;
    int caps_blend, caps_depth, caps_cull, caps_scissor, caps_stencil;
    uint32_t alpha_func;
    float alpha_ref;
    float color[4];
    uint32_t bound_2d, framebuffer;
    int viewport[4], scissor[4];
    float clear_color[4];
    uint32_t blend_src, blend_dst;
    struct ff_program tex, plain;
    uint64_t draws;
} s;

static int g_buffer_log = 200;

static float *top(void) { return s.stack[s.mode][s.depth[s.mode]]; }

static void identity(float *m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

// Column-major, as GL stores them: out = a * b.
static void multiply(float *out, const float *a, const float *b)
{
    float r[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++)
            r[c * 4 + row] = a[0 * 4 + row] * b[c * 4 + 0] + a[1 * 4 + row] * b[c * 4 + 1] +
                             a[2 * 4 + row] * b[c * 4 + 2] + a[3 * 4 + row] * b[c * 4 + 3];
    memcpy(out, r, sizeof r);
}

static uint32_t compile(uint32_t type, const char *text)
{
    uint32_t id = shim_glCreateShader(type);
    shim_glShaderSource(id, 1, &text, NULL);
    shim_glCompileShader(id);
    return id;
}

static void build(struct ff_program *p, const char *vs, const char *fs, int textured)
{
    p->id = shim_glCreateProgram();
    shim_glAttachShader(p->id, compile(0x8B31, vs));
    shim_glAttachShader(p->id, compile(0x8B30, fs));
    shim_glBindAttribLocation(p->id, LOC_POSITION, "a_position");
    shim_glBindAttribLocation(p->id, LOC_COLOR, "a_color");
    if (textured)
        shim_glBindAttribLocation(p->id, LOC_TEXCOORD, "a_texcoord");
    shim_glLinkProgram(p->id);
    p->mvp = shim_glGetUniformLocation(p->id, "u_mvp");
    p->texmat = textured ? shim_glGetUniformLocation(p->id, "u_texmat") : -1;
    p->color = shim_glGetUniformLocation(p->id, "u_color");
    p->flags = shim_glGetUniformLocation(p->id, "u_flags");
    p->alpha = shim_glGetUniformLocation(p->id, "u_alpha");
    p->tex = textured ? shim_glGetUniformLocation(p->id, "u_tex") : -1;
    shim_glUseProgram(p->id);
    if (p->tex >= 0)
        shim_glUniform1i(p->tex, 0);
    fprintf(stderr, "gles1: program %u (%s) mvp=%d color=%d flags=%d alpha=%d tex=%d\n", (unsigned)p->id,
            textured ? "textured" : "plain", p->mvp, p->color, p->flags, p->alpha, p->tex);
}

// After eglMakeCurrent: the shader pack is loaded then.
void gles1_init(void)
{
    if (s.ready)
        return;
    s.ready = 1;
    for (int m = 0; m < 3; m++)
        identity(s.stack[m][0]);
    s.color[0] = s.color[1] = s.color[2] = s.color[3] = 1.0f;
    s.alpha_func = 0x0207; // ALWAYS
    s.blend_src = 1;
    s.blend_dst = 0;
    build(&s.tex, FF_TEX_VS, FF_TEX_FS, 1);
    build(&s.plain, FF_COLOR_VS, FF_COLOR_FS, 0);
    shim_glUseProgram(0);
}

// ---- matrices ------------------------------------------------------------------

static void gl1_MatrixMode(uint32_t mode)
{
    s.mode = mode == GL_PROJECTION ? 1 : mode == GL_TEXTURE ? 2 : 0;
}

static void gl1_LoadIdentity(void) { identity(top()); }
static void gl1_LoadMatrixf(const float *m) {
memcpy(top(), m, 16 * sizeof(float)); }

static void gl1_PushMatrix(void)
{
    if (s.depth[s.mode] + 1 >= STACK_DEPTH)
        return;
    memcpy(s.stack[s.mode][s.depth[s.mode] + 1], top(), 16 * sizeof(float));
    s.depth[s.mode]++;
}

static void gl1_PopMatrix(void)
{
    if (s.depth[s.mode] > 0)
        s.depth[s.mode]--;
}

static void gl1_Orthof(float l, float r, float b, float t, float n, float f)
{
    float o[16];
    identity(o);
    o[0] = 2.0f / (r - l);
    o[5] = 2.0f / (t - b);
    o[10] = -2.0f / (f - n);
    o[12] = -(r + l) / (r - l);
    o[13] = -(t + b) / (t - b);
    o[14] = -(f + n) / (f - n);
    multiply(top(), top(), o);
}

// ---- client arrays --------------------------------------------------------------

static void set_array(int which, int size, uint32_t type, int stride, const void *p)
{
    struct client_array *a = &s.arrays[which];
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->pointer = p;
    a->buffer = s.array_buffer;
}

static void gl1_VertexPointer(int size, uint32_t type, int stride, const void *p) { set_array(ARR_VERTEX, size, type, stride, p); }
static void gl1_ColorPointer(int size, uint32_t type, int stride, const void *p) { set_array(ARR_COLOR, size, type, stride, p); }
static void gl1_TexCoordPointer(int size, uint32_t type, int stride, const void *p) { set_array(ARR_TEXCOORD, size, type, stride, p); }
static void gl1_NormalPointer(uint32_t type, int stride, const void *p) { set_array(ARR_NORMAL, 3, type, stride, p); }

static int array_index(uint32_t cap)
{
    switch (cap) {
    case GL_VERTEX_ARRAY: return ARR_VERTEX;
    case GL_COLOR_ARRAY: return ARR_COLOR;
    case GL_TEXTURE_COORD_ARRAY: return ARR_TEXCOORD;
    case GL_NORMAL_ARRAY: return ARR_NORMAL;
    default: return -1;
    }
}

static void gl1_EnableClientState(uint32_t cap)
{
    int i = array_index(cap);
    if (i >= 0)
        s.arrays[i].enabled = 1;
}

static void gl1_DisableClientState(uint32_t cap)
{
    int i = array_index(cap);
    if (i >= 0)
        s.arrays[i].enabled = 0;
}


static void gl1_GenBuffers(int n, uint32_t *out)
{
    shim_glGenBuffers(n, out);
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: GenBuffers %d -> %u\n", n, n > 0 ? (unsigned)out[0] : 0u);
}

static void gl1_BufferData(uint32_t target, intptr_t size, const void *data, uint32_t usage)
{
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: BufferData 0x%x buffer %u size %d data %p\n", (unsigned)target,
                (unsigned)(target == GL_ARRAY_BUFFER ? s.array_buffer : s.element_buffer), (int)size, data);
    shim_glBufferData(target, size, data, usage);
}

static void gl1_BufferSubData(uint32_t target, intptr_t offset, intptr_t size, const void *data)
{
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: BufferSubData 0x%x buffer %u +%d size %d\n", (unsigned)target,
                (unsigned)(target == GL_ARRAY_BUFFER ? s.array_buffer : s.element_buffer), (int)offset, (int)size);
    shim_glBufferSubData(target, offset, size, data);
}

static void gl1_BindBuffer(uint32_t target, uint32_t id)
{
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: BindBuffer 0x%x %u\n", (unsigned)target, (unsigned)id);
    if (target == GL_ARRAY_BUFFER)
        s.array_buffer = id;
    else if (target == GL_ELEMENT_ARRAY_BUFFER)
        s.element_buffer = id;
    shim_glBindBuffer(target, id);
}

// ---- state ----------------------------------------------------------------------

static int *cap_flag(uint32_t cap)
{
    switch (cap) {
    case GL_TEXTURE_2D: return &s.texture_2d;
    case GL_ALPHA_TEST: return &s.alpha_test;
    case 0x0B50: return &s.lighting;
    case GL_BLEND: return &s.caps_blend;
    case GL_DEPTH_TEST: return &s.caps_depth;
    case GL_CULL_FACE: return &s.caps_cull;
    case GL_SCISSOR_TEST: return &s.caps_scissor;
    case GL_STENCIL_TEST: return &s.caps_stencil;
    default: return NULL;
    }
}

static void gl1_Enable(uint32_t cap)
{
    int *f = cap_flag(cap);
    if (f)
        *f = 1;
    shim_glEnable(cap);
}

static void gl1_Disable(uint32_t cap)
{
    int *f = cap_flag(cap);
    if (f)
        *f = 0;
    shim_glDisable(cap);
}

static uint8_t gl1_IsEnabled(uint32_t cap)
{
    int *f = cap_flag(cap);
    if (f)
        return (uint8_t)*f;
    int i = array_index(cap);
    return i >= 0 ? (uint8_t)s.arrays[i].enabled : 0;
}

static void gl1_AlphaFunc(uint32_t func, float ref)
{
    s.alpha_func = func;
    s.alpha_ref = ref;
}

static void gl1_Color4ub(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    s.color[0] = r / 255.0f;
    s.color[1] = g / 255.0f;
    s.color[2] = b / 255.0f;
    s.color[3] = a / 255.0f;
}

static void gl1_BlendFunc(uint32_t src, uint32_t dst)
{
    s.blend_src = src;
    s.blend_dst = dst;
    shim_glBlendFuncSeparate(src, dst, src, dst);
}

static void gl1_BindTexture(uint32_t target, uint32_t id)
{
    if (target == GL_TEXTURE_2D)
        s.bound_2d = id;
    shim_glBindTexture(target, id);
}

static void gl1_Viewport(int x, int y, int w, int h)
{
    HEAP_PROBE_GL("glViewport");
    s.viewport[0] = x;
    s.viewport[1] = y;
    s.viewport[2] = w;
    s.viewport[3] = h;
    shim_glViewport(x, y, w, h);
}

static void gl1_Scissor(int x, int y, int w, int h)
{
    s.scissor[0] = x;
    s.scissor[1] = y;
    s.scissor[2] = w;
    s.scissor[3] = h;
    shim_glScissor(x, y, w, h);
}

static void gl1_ClearColor(float r, float g, float b, float a)
{
    s.clear_color[0] = r;
    s.clear_color[1] = g;
    s.clear_color[2] = b;
    s.clear_color[3] = a;
    shim_glClearColor(r, g, b, a);
}

static void gl1_ignore(void) {}
static void gl1_ShadeModel(uint32_t m) { (void)m; }

static void gl1_BindFramebufferOES(uint32_t t, uint32_t id)
{
    s.framebuffer = id;
    shim_glBindFramebuffer(t, id);
}

// ---- queries --------------------------------------------------------------------

static const char *gl1_GetString(uint32_t name)
{
    switch (name) {
    case 0x1F00: return "NVIDIA Corporation";
    case 0x1F01: return "NVIDIA Tegra";
    case 0x1F02: return "OpenGL ES-CM 1.1";
    case 0x1F03:
        return "GL_OES_framebuffer_object GL_OES_texture_npot GL_ARB_texture_non_power_of_two "
               "GL_OES_rgb8_rgba8 GL_EXT_texture_format_BGRA8888 GL_OES_blend_subtract "
               "GL_OES_vertex_buffer_object";
    default: return "";
    }
}

static void gl1_GetIntegerv(uint32_t name, int *v)
{
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: GetIntegerv 0x%x\n", (unsigned)name);
    switch (name) {
    case 0x0BA2: memcpy(v, s.viewport, sizeof s.viewport); return;  // VIEWPORT
    case 0x0C10: memcpy(v, s.scissor, sizeof s.scissor); return;    // SCISSOR_BOX
    case 0x8069: *v = (int)s.bound_2d; return;                      // TEXTURE_BINDING_2D
    case 0x8894: *v = (int)s.array_buffer; return;                  // ARRAY_BUFFER_BINDING
    case 0x8895: *v = (int)s.element_buffer; return;                // ELEMENT_ARRAY_BUFFER_BINDING
    case 0x0BA0: *v = s.mode == 1 ? GL_PROJECTION : s.mode == 2 ? GL_TEXTURE : GL_MODELVIEW; return;
    case 0x8CA6: *v = (int)s.framebuffer; return;                   // FRAMEBUFFER_BINDING_OES
    case 0x0D36: *v = STACK_DEPTH; return;                          // MAX_MODELVIEW_STACK_DEPTH
    case 0x0D38: *v = STACK_DEPTH; return;                          // MAX_PROJECTION_STACK_DEPTH
    case 0x84E2: *v = 2; return;                                    // MAX_TEXTURE_UNITS
    case 0x0BC1: *v = (int)s.alpha_func; return;
    case 0x0BE1: *v = (int)s.blend_dst; return; // BLEND_DST
    case 0x0BE0: *v = (int)s.blend_src; return; // BLEND_SRC
    case 0x0D31: *v = 8; return;                // MAX_LIGHTS
    case 0x0D32: *v = 6; return;                // MAX_CLIP_PLANES
    default: shim_glGetIntegerv(name, v); return;
    }
}

static void gl1_GetFloatv(uint32_t name, float *v)
{
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: GetFloatv 0x%x\n", (unsigned)name);
    switch (name) {
    case 0x0BA6: memcpy(v, s.stack[0][s.depth[0]], 64); return; // MODELVIEW_MATRIX
    case 0x0BA7: memcpy(v, s.stack[1][s.depth[1]], 64); return; // PROJECTION_MATRIX
    case 0x0BA8: memcpy(v, s.stack[2][s.depth[2]], 64); return; // TEXTURE_MATRIX
    case 0x0B00: memcpy(v, s.color, sizeof s.color); return;    // CURRENT_COLOR
    case 0x0C22: memcpy(v, s.clear_color, sizeof s.clear_color); return;
    case 0x0BC2: *v = s.alpha_ref; return;
    default: {
        int iv[4] = {0, 0, 0, 0};
        gl1_GetIntegerv(name, iv);
        v[0] = (float)iv[0];
        return;
    }
    }
}

static void gl1_GetBooleanv(uint32_t name, uint8_t *v)
{
    int f = gl1_IsEnabled(name);
    if (f || cap_flag(name) || array_index(name) >= 0) {
        *v = (uint8_t)f;
        return;
    }
    int iv[4] = {0, 0, 0, 0};
    gl1_GetIntegerv(name, iv);
    *v = iv[0] != 0;
}

static void gl1_GetPointerv(uint32_t name, void **v)
{
    switch (name) {
    case 0x808E: *v = (void *)s.arrays[ARR_VERTEX].pointer; break;
    case 0x808F: *v = (void *)s.arrays[ARR_NORMAL].pointer; break;
    case 0x8090: *v = (void *)s.arrays[ARR_COLOR].pointer; break;
    case 0x8092: *v = (void *)s.arrays[ARR_TEXCOORD].pointer; break;
    default: *v = NULL; break;
    }
}

// ---- drawing --------------------------------------------------------------------

static void feed(int loc, const struct client_array *a, int normalized)
{
    if (!a->enabled) {
        shim_glDisableVertexAttribArray((uint32_t)loc);
        return;
    }
    shim_glBindBuffer(GL_ARRAY_BUFFER, a->buffer);
    shim_glVertexAttribPointer((uint32_t)loc, a->size, a->type, (uint8_t)normalized, a->stride, a->pointer);
    shim_glEnableVertexAttribArray((uint32_t)loc);
}

int heap_probe_gl;

int gles1_trace_draws; // > 0: log that many draws' matrices and first vertex (calibration)

static void trace_draw(void)
{
    const float *mv = s.stack[0][s.depth[0]], *pj = s.stack[1][s.depth[1]];
    const struct client_array *a = &s.arrays[ARR_VERTEX];
    float vx = 0, vy = 0;
    if (a->enabled && !a->buffer && a->pointer) {
        if (a->type == 0x1406) {
            vx = ((const float *)a->pointer)[0];
            vy = ((const float *)a->pointer)[1];
        } else if (a->type == 0x1402) {
            vx = ((const short *)a->pointer)[0];
            vy = ((const short *)a->pointer)[1];
        }
    }
    fprintf(stderr, "gles1 trace: vp %d,%d %dx%d mv %g %g %g %g pj %g %g %g %g v0 %g,%g type 0x%x\n",
            s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3], mv[0], mv[5], mv[12], mv[13], pj[0], pj[5], pj[12],
            pj[13], vx, vy, (unsigned)a->type);
}

static void prepare(void)
{
    HEAP_PROBE_GL("gl prepare");
    if (gles1_trace_draws > 0) {
        gles1_trace_draws--;
        trace_draw();
    }
    if (!s.ready)
        gles1_init();
    int textured = s.texture_2d && s.arrays[ARR_TEXCOORD].enabled && s.bound_2d;
    const struct ff_program *p = textured ? &s.tex : &s.plain;
    shim_glUseProgram(p->id);

    float mvp[16];
    multiply(mvp, s.stack[1][s.depth[1]], s.stack[0][s.depth[0]]);
    shim_glUniformMatrix4fv(p->mvp, 1, 0, mvp);
    if (p->texmat >= 0)
        shim_glUniformMatrix4fv(p->texmat, 1, 0, s.stack[2][s.depth[2]]);
    shim_glUniform4fv(p->color, 1, s.color);
    float flags[4] = {s.arrays[ARR_COLOR].enabled ? 1.0f : 0.0f, 0, 0, 0};
    shim_glUniform4fv(p->flags, 1, flags);
    // GL's compare functions are 0x0200 NEVER .. 0x0207 ALWAYS; the shader takes 0..7.
    float alpha[4] = {s.alpha_test ? 1.0f : 0.0f, s.alpha_ref, (float)(s.alpha_func - 0x0200), 0};
    shim_glUniform4fv(p->alpha, 1, alpha);
    if (textured) {
        shim_glActiveTexture(0x84C0);
        shim_glBindTexture(GL_TEXTURE_2D, s.bound_2d);
    }

    feed(LOC_POSITION, &s.arrays[ARR_VERTEX], 0);
    // Colours are normalized when they are bytes: GL ES 1 says so for UNSIGNED_BYTE.
    feed(LOC_COLOR, &s.arrays[ARR_COLOR], s.arrays[ARR_COLOR].type == GL_UNSIGNED_BYTE);
    if (textured)
        feed(LOC_TEXCOORD, &s.arrays[ARR_TEXCOORD], 0);
    else
        shim_glDisableVertexAttribArray(LOC_TEXCOORD);
    shim_glBindBuffer(GL_ARRAY_BUFFER, s.array_buffer);
    s.draws++;
}

static void gl1_DrawArrays(uint32_t mode, int first, int count)
{
    prepare();
    shim_glDrawArrays(mode, first, count);
    HEAP_PROBE_GL("gl after DrawArrays");
}

static void gl1_DrawElements(uint32_t mode, int count, uint32_t type, const void *indices)
{
    prepare();
    shim_glDrawElements(mode, count, type, indices);
    HEAP_PROBE_GL("gl after DrawElements");
}

uint64_t gles1_draw_count(void) { return s.draws; }
void gles1_viewport(int *v) { memcpy(v, s.viewport, sizeof s.viewport); }
void gles1_matrices(float *modelview, float *projection)
{
    memcpy(modelview, s.stack[0][s.depth[0]], 64);
    memcpy(projection, s.stack[1][s.depth[1]], 64);
}

static void gl1_TexImage2D(uint32_t target, int level, int internal, int w, int h, int border, uint32_t format,
                           uint32_t type, const void *pixels)
{
    HEAP_PROBE_GL("glTexImage2D");
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: TexImage2D tex %u level %d %dx%d internal 0x%x format 0x%x type 0x%x %p\n",
                (unsigned)s.bound_2d, level, w, h, (unsigned)internal, (unsigned)format, (unsigned)type, pixels);
    shim_glTexImage2D(target, level, internal, w, h, border, format, type, pixels);
}

static void gl1_TexSubImage2D(uint32_t target, int level, int x, int y, int w, int h, uint32_t format, uint32_t type,
                              const void *pixels)
{
    HEAP_PROBE_GL("glTexSubImage2D");
    if (g_buffer_log > 0 && g_buffer_log--)
        fprintf(stderr, "gles1: TexSubImage2D tex %u %d,%d %dx%d format 0x%x type 0x%x\n", (unsigned)s.bound_2d, x, y,
                w, h, (unsigned)format, (unsigned)type);
    shim_glTexSubImage2D(target, level, x, y, w, h, format, type, pixels);
}

static void gl1_ReadPixels(int x, int y, int w, int h, uint32_t f, uint32_t t, void *p)
{
    HEAP_PROBE_GL("glReadPixels");
    fprintf(stderr, "gles1: ReadPixels %d,%d %dx%d 0x%x 0x%x %p\n", x, y, w, h, (unsigned)f, (unsigned)t, p);
    shim_glReadPixels(x, y, w, h, f, t, p);
}

static void gl1_Clear(uint32_t mask)
{
    HEAP_PROBE_GL("glClear");
    shim_glClear(mask);
}

// ---- binding table --------------------------------------------------------------

#define E(name, fn) {name, (gl_fn)(fn)}
static const struct gl_import g_gl1[] = {
    E("glAlphaFunc", gl1_AlphaFunc),
    E("glBindBuffer", gl1_BindBuffer),
    E("glBindFramebufferOES", gl1_BindFramebufferOES),
    E("glBindTexture", gl1_BindTexture),
    E("glBlendFunc", gl1_BlendFunc),
    E("glBufferData", gl1_BufferData),
    E("glBufferSubData", gl1_BufferSubData),
    E("glCheckFramebufferStatusOES", shim_glCheckFramebufferStatus),
    E("glClear", gl1_Clear),
    E("glClearColor", gl1_ClearColor),
    E("glColor4ub", gl1_Color4ub),
    E("glColorMask", shim_glColorMask),
    E("glColorPointer", gl1_ColorPointer),
    E("glDeleteFramebuffersOES", shim_glDeleteFramebuffers),
    E("glDeleteTextures", shim_glDeleteTextures),
    E("glDepthMask", shim_glDepthMask),
    E("glDisable", gl1_Disable),
    E("glDisableClientState", gl1_DisableClientState),
    E("glDrawArrays", gl1_DrawArrays),
    E("glDrawElements", gl1_DrawElements),
    E("glEnable", gl1_Enable),
    E("glEnableClientState", gl1_EnableClientState),
    E("glFramebufferTexture2DOES", shim_glFramebufferTexture2D),
    E("glFrontFace", shim_glFrontFace),
    E("glGenBuffers", gl1_GenBuffers),
    E("glGenFramebuffersOES", shim_glGenFramebuffers),
    E("glGenTextures", shim_glGenTextures),
    E("glGetBooleanv", gl1_GetBooleanv),
    E("glGetError", shim_glGetError),
    E("glGetFloatv", gl1_GetFloatv),
    E("glGetIntegerv", gl1_GetIntegerv),
    E("glGetPointerv", gl1_GetPointerv),
    E("glGetString", gl1_GetString),
    E("glIsEnabled", gl1_IsEnabled),
    E("glLightModelfv", gl1_ignore),
    E("glLightfv", gl1_ignore),
    E("glLoadIdentity", gl1_LoadIdentity),
    E("glLoadMatrixf", gl1_LoadMatrixf),
    E("glMaterialfv", gl1_ignore),
    E("glMatrixMode", gl1_MatrixMode),
    E("glNormalPointer", gl1_NormalPointer),
    E("glOrthof", gl1_Orthof),
    E("glPixelStorei", shim_glPixelStorei),
    E("glPopMatrix", gl1_PopMatrix),
    E("glPushMatrix", gl1_PushMatrix),
    E("glReadPixels", gl1_ReadPixels),
    E("glScissor", gl1_Scissor),
    E("glShadeModel", gl1_ShadeModel),
    E("glTexCoordPointer", gl1_TexCoordPointer),
    E("glTexImage2D", gl1_TexImage2D),
    E("glTexParameteri", shim_glTexParameteri),
    E("glTexSubImage2D", gl1_TexSubImage2D),
    E("glVertexPointer", gl1_VertexPointer),
    E("glViewport", gl1_Viewport),
};

void *gles1_lookup(const char *name)
{
    for (size_t i = 0; i < sizeof g_gl1 / sizeof *g_gl1; i++)
        if (strcmp(g_gl1[i].name, name) == 0)
            return (void *)g_gl1[i].fn;
    return NULL;
}
