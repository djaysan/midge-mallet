/*
 * rr_gl.c: the renderer (nativeshvc's rr.h) on OpenGL 4.3 through EGL: the Nintendo Switch's, and Linux's with no window
 * for tests. It follows rr_vulkan.c. With clip control set to depth 0 to 1 and the origin low, a target's first row in
 * memory is the picture's top, as in Vulkan, so the engine's shaders and sums hold as they are; only the window's own
 * surface has its first row at the foot, so the finished picture is copied into it upside down.
 *
 * With no window every picture is drawn into a texture that rr_read gives back.
 *   RR_SIZE=WxH     the size it is drawn at
 *   RR_SCALE=N      as on the Switch: drawn at N times the game's own size, then made as large as RR_SIZE (below, SCALE)
 *   RR_EVERY=N      only each Nth picture is drawn and read (what is drawn into textures always is)
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "rr.h"
#include "rr_window.h"
#include "gen/rr_glsl.h"

#define GL_FUNCS(X) \
    X(GETSTRING, GetString) X(GETINTEGERV, GetIntegerv) X(GETERROR, GetError) X(ENABLE, Enable) X(DISABLE, Disable) \
    X(CLIPCONTROL, ClipControl) X(VIEWPORT, Viewport) X(SCISSOR, Scissor) X(DEPTHRANGEF, DepthRangef) X(DEPTHFUNC, DepthFunc) \
    X(DEPTHMASK, DepthMask) X(COLORMASK, ColorMask) X(STENCILMASK, StencilMask) X(STENCILFUNC, StencilFunc) \
    X(STENCILOP, StencilOp) X(BLENDFUNC, BlendFunc) X(CULLFACE, CullFace) X(FRONTFACE, FrontFace) \
    X(POLYGONOFFSET, PolygonOffset) X(CLEARBUFFERFV, ClearBufferfv) X(CLEARBUFFERUIV, ClearBufferuiv) \
    X(CLEARBUFFERFI, ClearBufferfi) X(GENTEXTURES, GenTextures) X(DELETETEXTURES, DeleteTextures) X(BINDTEXTURE, BindTexture) \
    X(ACTIVETEXTURE, ActiveTexture) X(TEXSTORAGE2D, TexStorage2D) X(TEXSTORAGE3D, TexStorage3D) \
    X(TEXSUBIMAGE2D, TexSubImage2D) X(TEXSUBIMAGE3D, TexSubImage3D) X(TEXTUREVIEW, TextureView) X(PIXELSTOREI, PixelStorei) \
    X(GENSAMPLERS, GenSamplers) X(BINDSAMPLER, BindSampler) X(SAMPLERPARAMETERI, SamplerParameteri) \
    X(SAMPLERPARAMETERF, SamplerParameterf) X(SAMPLERPARAMETERFV, SamplerParameterfv) X(GENFRAMEBUFFERS, GenFramebuffers) \
    X(DELETEFRAMEBUFFERS, DeleteFramebuffers) X(BINDFRAMEBUFFER, BindFramebuffer) X(FRAMEBUFFERTEXTURE2D, FramebufferTexture2D) \
    X(FRAMEBUFFERTEXTURELAYER, FramebufferTextureLayer) X(FRAMEBUFFERRENDERBUFFER, FramebufferRenderbuffer) \
    X(CHECKFRAMEBUFFERSTATUS, CheckFramebufferStatus) X(BLITFRAMEBUFFER, BlitFramebuffer) \
    X(GENRENDERBUFFERS, GenRenderbuffers) X(DELETERENDERBUFFERS, DeleteRenderbuffers) X(BINDRENDERBUFFER, BindRenderbuffer) \
    X(RENDERBUFFERSTORAGEMULTISAMPLE, RenderbufferStorageMultisample) X(GENBUFFERS, GenBuffers) X(BINDBUFFER, BindBuffer) \
    X(BUFFERDATA, BufferData) X(BINDBUFFERBASE, BindBufferBase) X(BINDBUFFERRANGE, BindBufferRange) \
    X(GENVERTEXARRAYS, GenVertexArrays) X(BINDVERTEXARRAY, BindVertexArray) X(DRAWARRAYSINSTANCED, DrawArraysInstanced) X(DRAWARRAYS, DrawArrays) \
    X(CREATESHADER, CreateShader) X(DELETESHADER, DeleteShader) X(SHADERSOURCE, ShaderSource) X(COMPILESHADER, CompileShader) \
    X(GETSHADERIV, GetShaderiv) X(GETSHADERINFOLOG, GetShaderInfoLog) X(CREATEPROGRAM, CreateProgram) \
    X(ATTACHSHADER, AttachShader) X(LINKPROGRAM, LinkProgram) X(GETPROGRAMIV, GetProgramiv) \
    X(GETPROGRAMINFOLOG, GetProgramInfoLog) X(USEPROGRAM, UseProgram) X(READPIXELS, ReadPixels) X(UNIFORM2F, Uniform2f) X(UNIFORM4F, Uniform4f) X(UNIFORM1I, Uniform1i) X(TEXBUFFER, TexBuffer) \
    X(GENQUERIES, GenQueries) X(BEGINQUERY, BeginQuery) X(ENDQUERY, EndQuery) X(GETQUERYOBJECTUIV, GetQueryObjectuiv)
#define X(up, name) static PFNGL##up##PROC gl##name;
GL_FUNCS(X)
#undef X

static const struct { const char *vs, *fs; } sources[RR_PROGRAMS] = { RR_PROGRAM_TABLE }, sources_many[RR_PROGRAMS] = { RR_MANY_TABLE };

#define MAX_TEXTURES 16384
#define MAX_SHADERS 256
#define BAND 16                         /* rows: a tile */
#define OVERLAY 11                      /* the engine's program of that number, P_OVERLAY */
#define UNUSED_FRAMES 120               /* a target unused this many frames is let go */
#define WORDS_UNIT 13
#define FIRST_UNIT 2                    /* binding 2 is texture slot 0 */

typedef struct {
    GLuint t;
    GLuint *fb;                         /* a target's framebuffers: layer * levels + level */
    GLuint *view;                       /* and what reads one level of one layer, made when needed */
    uint8_t *fresh;                     /* each layer: nothing in it yet */
    void *copy;                         /* one that is only written into: what it holds, and */
    struct band { int x0, x1; } *band;  /* which part of each BAND rows is still to be sent (writes_send) */
    int w, h, format, levels, layers, array, target, written, text, dressed;   /* text: the text layer's tiles; dressed: sent as `undressed` gives them */
} Texture;

/* a screen: drawn with samples, depth and stencil, then resolved into the texture `res` */
typedef struct {
    GLuint ms_fb, colour, depth;
    Texture res;
    int w, h, samples, own, sized;
    uint64_t used;
} Screen;

enum { SCREEN_SIDE0 = 3, SCREEN_WINDOW = SCREEN_SIDE0 + RR_SIDES, SCREENS };

#ifdef __SWITCH__
int host_switch_surface_height(void);   /* host_switch.c */
#endif

static EGLDisplay display = EGL_NO_DISPLAY;
static EGLContext context = EGL_NO_CONTEXT;
static EGLSurface surface = EGL_NO_SURFACE;
static GLuint vert[RR_PROGRAMS], frag[RR_PROGRAMS], game_frag[MAX_SHADERS];
static GLuint linked[RR_PROGRAMS][MAX_SHADERS];
static uint8_t link_failed[RR_PROGRAMS][MAX_SHADERS];
static GLuint exact, repeating, bordered;       /* the samplers */
static GLuint uniform_buffer, data_buffer, data_texture;      /* the frame's words: a storage buffer for the game's shaders, a texture for ours */
static Texture tex[MAX_TEXTURES], none_colour, none_index, none_array, picture, whole, evened;
static Screen screens[SCREENS];
static uint64_t frame_no, picture_used;
static int samples_most, window_samples;
/* SCALE: the Switch's GPU is too slow for the engine's shaders at the window's size. The screens are drawn at this many times
 * the game's own size, a sample a pixel, and the finished picture is made as large as the window (`whole`) with the same rule
 * for a pixel that an edge crosses as the engine's (common.glsl sharp_at). The overlays are drawn into that. 0: not so */
static int scale, scale_usual;
static GLuint enlarge, smooth_sampler, even;
static int has_text;                    /* this picture has a text layer */

/* The game's text boxes in new clothes, the port menu's choice (text_box_style). A box is found by the tiles of its frame in the text
 * layer's map (the game's menu/text_inside.h), at every step of its opening. Its frame, its pattern and the letters' black border are
 * then left out, so the picture shows what lies behind; the panel is drawn over the finished picture and the letters over that */
enum { BOX_NIGHT, BOX_MANA, BOX_GLASS, BOX_ORIGINAL };
enum { BOX_FRAME = 0x110, BOX_LETTERS = 0x122, BOX_TILES = 0x200, BOXES = 8 };
static volatile int box_asked;
static int box_style, nboxes;
static float boxes[BOXES][4], box_light;        /* x0 y0 x1 y1 in the picture, 0 to 1; how bright the picture is */
static Texture softened;                        /* what lies behind, blurred: BOX_GLASS */
static GLuint soften, dress;

/* Many draws as one. A picture whose colours or scroll change from line to line comes as hundreds of draws, a strip each, and
 * on the Switch each costs some 50 us. Tiles and rectangles that are drawn by depth, and write no stencil, may go in any order
 * (compose.c, screen_draws: no two layers share a depth, a layer's own strips do not overlap). So of such draws in a row, those
 * with the same program, textures and state are drawn together: their blocks side by side, and in the frame's words a map from
 * each instance to its draw and its place in it. */
enum { LIST_FIRST = 6, LIST_LAST = 7, LIST_MESH = 17, TILES = 1, MODE7 = 3, PLANE = 9, TINT = 10, TILES_SOLID = 13 };    /* the engine's programs that draw lists (rr.h's order) */
enum { MANY_MOST = 64, MANY_LEAST = 3, GROUPS = 32 };
typedef struct { const rr_cmd *c; uint32_t n, instances, block_at, map_at, cmd[MANY_MOST]; int layer; } Batch;   /* layer: drawn by port/layer.*, two rectangles a draw */
static Batch *batches;
static size_t nbatches, cap_batches;
static int32_t *role;                   /* each draw of the frame: its own (-1), drawn with an earlier one (-2), or the batch drawn in its place */
static size_t cap_role, calls, shapes;     /* shapes: what the draws' instances come to */
static int one_by_one;                  /* RR_MANY=0, for a test: no draws together */
static GLuint many_program[RR_PROGRAMS], layer_program;
static int read_w, read_h;                      /* the picture that rr_read gives; 0 none */
static GLuint bound[RR_TEX_SLOTS], program_used;

/* ---- the context ---- */

static void take_context(void)
{
    if (eglGetCurrentContext() != context && !eglMakeCurrent(display, surface, surface, context)) {
        fprintf(stderr, "rr: gl: the context could not be taken (0x%x)\n", (unsigned)eglGetError());
        exit(70);
    }
}

/* a thread that drew ends: another may take the context (host_switch.c) */
void rr_gl_leave(void)
{
    if (display != EGL_NO_DISPLAY && eglGetCurrentContext() == context)
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

static int open_context(void)
{
    const EGLint context_as[] = { EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                  EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    const EGLint config_as[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE,
                                 host_windowed() ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                 EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig config;
    EGLint n = 0;
#ifdef __SWITCH__
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
#else
    PFNEGLGETPLATFORMDISPLAYEXTPROC get = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    display = get ? get(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
#endif
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)
        || !eglChooseConfig(display, config_as, &config, 1, &n) || n < 1)
        return 0;
    if (host_windowed()) {
        surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)host_window_handle(), NULL);
        if (surface == EGL_NO_SURFACE)
            return 0;
    }
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_as);
    if (context == EGL_NO_CONTEXT || !eglMakeCurrent(display, surface, surface, context))
        return 0;
    if (host_windowed())
        eglSwapInterval(display, 1);
#define X(up, name) \
    if (!(gl##name = (PFNGL##up##PROC)eglGetProcAddress("gl" #name))) { \
        fprintf(stderr, "rr: gl: no gl" #name "\n"); \
        return 0; \
    }
    GL_FUNCS(X)
#undef X
    return 1;
}

/* ---- programs ---- */

static GLuint compile(GLenum stage, const char *text, size_t bytes, const char *what, int number)
{
    GLuint s = glCreateShader(stage);
    GLint length = (GLint)bytes, ok = 0;
    glShaderSource(s, 1, &text, &length);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "rr: gl: %s %d could not be compiled:\n%s\n", what, number, log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static uint64_t made_ns;                /* for the log: how long programs took to make, and how many */
static unsigned made_count;

/* an engine's program's own stage, compiled when first asked for; several share a text */
static GLuint stage_of(int program, int fragment)
{
    GLuint *own = fragment ? frag : vert;
    const char *text = fragment ? sources[program].fs : sources[program].vs;
    int k;
    for (k = 0; k < RR_PROGRAMS && text && !own[program]; k++)
        if (own[k] && !strcmp(fragment ? sources[k].fs : sources[k].vs, text))
            own[program] = own[k];
    if (text && !own[program])
        own[program] = compile(fragment ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER, text, strlen(text), fragment ? "fragment stage" : "vertex stage", program);
    return own[program];
}

/* a program with its own fragment stage (0) or a game's, made when first used */
static GLuint program_of(int program, int shader)
{
    GLuint p, fs;
    GLint ok = 0;
    uint64_t began;
    if (linked[program][shader] || link_failed[program][shader])
        return linked[program][shader];
    began = host_ticks_ns();
    fs = shader ? game_frag[shader] : stage_of(program, 1);
    link_failed[program][shader] = 1;
    if (!stage_of(program, 0) || !fs)
        return 0;
    p = glCreateProgram();
    glAttachShader(p, vert[program]);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = "";
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        fprintf(stderr, "rr: gl: program %d (game shader %d) could not be linked:\n%s\n", program, shader, log);
        return 0;
    }
    link_failed[program][shader] = 0;
    made_ns += host_ticks_ns() - began;
    made_count++;
    return linked[program][shader] = p;
}

/* ---- textures ---- */

static void *some(size_t n, size_t size)
{
    void *p = calloc(n ? n : 1, size);
    if (!p)
        exit(70);
    return p;
}

static int level_size(int full, int level) { return full >> level ? full >> level : 1; }

static GLenum internal_of(int f) { return f == RR_R8U ? GL_R8UI : f == RR_R32U ? GL_R32UI : GL_RGBA8; }
static GLenum layout_of(int f) { return f == RR_BGRA8 ? GL_BGRA : GL_RED_INTEGER; }
static GLenum type_of(int f) { return f == RR_R32U ? GL_UNSIGNED_INT : GL_UNSIGNED_BYTE; }

/* bound to be made or written; the draws' units are left alone */
static void bind_to_change(const Texture *t)
{
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(t->array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D, t->t);
}

static void texture_free(Texture *t)
{
    int n = t->layers * t->levels;
    if (t->t) {
        if (t->fb)
            glDeleteFramebuffers(n, t->fb);
        if (t->view)
            glDeleteTextures(n, t->view);
        glDeleteTextures(1, &t->t);
        memset(bound, 0, sizeof bound);         /* its number may be given to another */
    }
    free(t->fb);
    free(t->view);
    free(t->fresh);
    free(t->copy);
    free(t->band);
    memset(t, 0, sizeof *t);
}

/* a texture that reads 0 everywhere */
static void texture_make(Texture *t, int format, int w, int h, int flags, int layers)
{
    int k, ly, lv;
    void *zeros;
    texture_free(t);
    t->format = format;
    t->w = w;
    t->h = h;
    t->array = (flags & RR_TEX_ARRAY) != 0;
    t->target = (flags & RR_TEX_TARGET) != 0;
    t->layers = t->array && layers ? layers : 1;
    t->levels = 1;
    if (flags & RR_TEX_MIPS && format == RR_BGRA8)
        while (w >> t->levels || h >> t->levels)
            t->levels++;
    glGenTextures(1, &t->t);
    bind_to_change(t);
    zeros = some((size_t)w * (size_t)h, 4);
    if (t->array)
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, t->levels, internal_of(format), w, h, t->layers);
    else
        glTexStorage2D(GL_TEXTURE_2D, t->levels, internal_of(format), w, h);
    for (lv = 0; lv < t->levels; lv++)
        for (ly = 0; ly < t->layers; ly++) {
            if (t->array)
                glTexSubImage3D(GL_TEXTURE_2D_ARRAY, lv, 0, 0, ly, level_size(w, lv), level_size(h, lv), 1, layout_of(format),
                                type_of(format), zeros);
            else
                glTexSubImage2D(GL_TEXTURE_2D, lv, 0, 0, level_size(w, lv), level_size(h, lv), layout_of(format), type_of(format),
                                zeros);
        }
    if (t->array || t->target) {
        free(zeros);
    } else {
        t->copy = zeros;
        t->band = some((size_t)h / BAND + 1, sizeof *t->band);
    }
    t->fresh = some((size_t)t->layers, 1);
    memset(t->fresh, 1, (size_t)t->layers);
    if (!t->target)
        return;
    t->fb = some((size_t)(t->layers * t->levels), sizeof *t->fb);
    t->view = some((size_t)(t->layers * t->levels), sizeof *t->view);
    glGenFramebuffers(t->layers * t->levels, t->fb);
    for (k = 0; k < t->layers * t->levels; k++) {
        glBindFramebuffer(GL_FRAMEBUFFER, t->fb[k]);
        if (t->array)
            glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t->t, k % t->levels, k / t->levels);
        else
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->t, k);
    }
}

/* A write costs the Switch 0.4 ms however small it is, and a new scene brings thousands of tiles (0.1.0 stood still for 4.7
 * seconds): a picture's writes go into the texture's copy, and from there to the GPU in a few large pieces */
static unsigned writes_sent;            /* for the log */
static void write_keep(Texture *t, const rr_tex_op *o, const uint8_t *from)
{
    size_t dot = t->format == RR_R8U ? 1 : 4, y;
    for (y = o->y; y < (size_t)o->y + o->h; y++, from += o->w * dot) {
        struct band *b = &t->band[y / BAND];
        memcpy((uint8_t *)t->copy + (y * (size_t)t->w + o->x) * dot, from, o->w * dot);
        if (!b->x1 || (int)o->x < b->x0)
            b->x0 = (int)o->x;
        if ((int)(o->x + o->w) > b->x1)
            b->x1 = (int)(o->x + o->w);
    }
    t->written = 1;
}

/* The text boxes are a mesh: every other dot blue, the others left out, which a television of the time showed as one see-through
 * blue. The colour of the mesh in an 8 x 8 tile, whose rows may shift by one each or in pairs; 0: none. A tile with letters has it
 * around them: no dot of the colour lies where one is left out, nor the other way round */
static int mesh_of(const uint8_t *p, int w)
{
    int s, k, m, x, y;
    for (s = 0; s < 2; s++) {
        int n[2][4] = { { 0 } }, best = 0;
        for (y = 0; y < 8; y++)
            for (x = 0; x < 8; x++) {
                int c = p[y * w + x];
                if (c > 3)
                    return 0;
                n[(x + (y >> s)) & 1][c]++;
            }
        k = n[0][0] ? 0 : 1;
        if (n[k][0] < 2 || n[!k][0])
            continue;
        for (m = 1; m < 4; m++)
            if (n[!k][m] >= 2 && !n[k][m] && (!best || n[!k][m] > n[!k][best]))
                best = m;
        if (best)
            return best;
    }
    return 0;
}

/* the mesh's dots in some of the text layer's tiles marked, for its shaders (build-shaders.sh, meshed) */
static void mesh_mark(Texture *t, int x0, int y0, int x1, int y1)
{
    int x, y, k, m;
    for (y = y0 & ~7; y + 8 <= t->h && y < y1; y += 8)
        for (x = x0 & ~7; x + 8 <= t->w && x < x1; x += 8) {
            uint8_t *p = (uint8_t *)t->copy + (size_t)y * (size_t)t->w + x;
            if ((m = mesh_of(p, t->w)) != 0)
                for (k = 0; k < 64; k++)
                    if (p[(k >> 3) * t->w + (k & 7)] == m)
                        p[(k >> 3) * t->w + (k & 7)] = (uint8_t)(0xF0 | m);
        }
}

/* a text layer's tiles with what a dressed box does not show left out; to be freed */
static uint8_t *undressed(const Texture *t)
{
    uint8_t *to = some((size_t)t->w * (size_t)t->h, 1);
    const uint8_t *from = t->copy;
    int x, y;
    for (y = 0; y < t->h; y++)
        for (x = 0; x < t->w; x++, from++) {
            int tile = (y >> 3) * (t->w >> 3) + (x >> 3);
            to[y * t->w + x] = tile < BOX_FRAME || tile >= BOX_TILES ? *from : tile >= BOX_LETTERS && (*from & 3) == 3 ? 3 : 0;
        }
    return to;
}

static void writes_send(Texture *t)
{
    uint8_t *bare = t->dressed ? undressed(t) : NULL;
    size_t dot = t->format == RR_R8U ? 1 : 4;
    int bands = (t->h + BAND - 1) / BAND, b, last, n, x0, x1, y1;
    bind_to_change(t);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, t->w);
    for (b = 0; b < bands; b = last + 1) {
        last = b;
        if (!t->band[b].x1)
            continue;
        x0 = t->band[b].x0, x1 = t->band[b].x1;
        for (n = b + 1; n < bands && n <= last + 4; n++)        /* a few rows nothing was written in go along */
            if (t->band[n].x1) {
                last = n;
                x0 = t->band[n].x0 < x0 ? t->band[n].x0 : x0;
                x1 = t->band[n].x1 > x1 ? t->band[n].x1 : x1;
            }
        y1 = (last + 1) * BAND < t->h ? (last + 1) * BAND : t->h;
        if (t->text) {
            x0 &= ~7, x1 = (x1 + 7) & ~7;
            x1 = x1 < t->w ? x1 : t->w;
            if (!bare)
                mesh_mark(t, x0, b * BAND, x1, y1);
        }
        glTexSubImage2D(GL_TEXTURE_2D, 0, x0, b * BAND, x1 - x0, y1 - b * BAND, layout_of(t->format), type_of(t->format),
                        (bare ? bare : (uint8_t *)t->copy) + ((size_t)b * BAND * (size_t)t->w + (size_t)x0) * dot);
        writes_sent++;
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    memset(t->band, 0, (size_t)bands * sizeof *t->band);
    t->written = 0;
    free(bare);
}

/* The boxes in a map of the text layer, in tiles: what touches a tile of a frame, side by side or one below the other */
static int boxes_in(const Texture *t, int at[BOXES][4])
{
    static uint8_t *seen;
    static int *todo, cap;
    const uint32_t *map = t->copy;
    int k, n = 0, cells = t->w * t->h;
    if (cap < cells) {
        free(seen);
        free(todo);
        seen = some((size_t)cells, 1);
        todo = some((size_t)cells, sizeof *todo);
        cap = cells;
    }
    memset(seen, 0, (size_t)cells);
#define IN_BOX(c) ((map[c] & 0xFFFF) >= BOX_FRAME && (map[c] & 0xFFFF) < BOX_TILES)
    for (k = 0; k < cells && n < BOXES; k++) {
        int left = 1, *b = at[n];
        if (seen[k] || !IN_BOX(k) || (map[k] & 0xFFFF) >= BOX_LETTERS)
            continue;
        b[0] = b[2] = k % t->w;
        b[1] = b[3] = k / t->w;
        todo[0] = k;
        seen[k] = 1;
        while (left) {
            int c = todo[--left], x = c % t->w, y = c / t->w, d;
            b[0] = x < b[0] ? x : b[0];
            b[2] = x > b[2] ? x : b[2];
            b[3] = y > b[3] ? y : b[3];
            b[1] = y < b[1] ? y : b[1];
            for (d = 0; d < 4; d++) {
                int nx = x + (d == 0) - (d == 1), ny = y + (d == 2) - (d == 3), m = ny * t->w + nx;
                if (nx < 0 || ny < 0 || nx >= t->w || ny >= t->h || seen[m] || !IN_BOX(m))
                    continue;
                seen[m] = 1;
                todo[left++] = m;
            }
        }
        b[2]++;
        b[3]++;
        /* the same corner four times, the lower ones upside down: else the tiles are a piece of a map */
        n += (map[k] & 0xFFFF) == (map[b[1] * t->w + b[2] - 1] & 0xFFFF)
            && (map[k] ^ map[(b[3] - 1) * t->w + b[0]]) == 1u << 21 && b[0] == k % t->w;
    }
#undef IN_BOX
    return n;
}

/* and where the picture shows them; c: a draw of the text layer */
static void boxes_find(const rr_frame *f, const rr_cmd *c)
{
    const rr_uniform *u = &f->uniforms[c->uniform];
    const Texture *map = c->tex[4] > 0 && c->tex[4] < MAX_TEXTURES ? &tex[c->tex[4]] : NULL;
    int at[BOXES][4], n, k, light = (int)u->f[1][2];
    if (!map || !map->copy || map->format != RR_R32U || map->w != 128 || map->h != 128 || u->i[6][2] != BOX_TILES)
        return;                         /* not the game's map and tiles of texts (its video.c) but a menu's */
    n = boxes_in(map, at);
    for (k = 0; k < n && nboxes < BOXES; k++) {
        float b[4];
        int i;
        for (i = 0; i < 4; i++)         /* tiles.vert's place of a tile */
            b[i] = ((float)(at[k][i] * 8) - u->f[4][2 + (i & 1)]) / u->f[4][i & 1];
        if (b[2] <= u->f[2][0] || b[3] <= u->f[2][1] || b[0] >= u->f[2][2] || b[1] >= u->f[2][3])
            continue;                   /* outside what this draw shows: the map has the boxes twice */
        for (i = 0; i < 4; i++)
            b[i] /= u->f[1][i & 1];
        for (i = 0; i < nboxes && memcmp(boxes[i], b, sizeof b); i++) {}
        if (i == nboxes)                /* a layer in strips: once */
            memcpy(boxes[nboxes++], b, sizeof b);
    }
    box_light = ((float)(15 - (light >> 9 & 15)) + (float)(light >> 16 & 255) / 256.0f) / 15.0f;
}

/* the tiles of the text layer, if a draw is of that: the only one of two bits a dot */
static Texture *text_of(const rr_frame *f, const rr_cmd *c)
{
    Texture *t = (c->program == TILES || c->program == TILES_SOLID) && f->uniforms[c->uniform].i[3][0] == 2 && c->tex[3] > 0
        && c->tex[3] < MAX_TEXTURES ? &tex[c->tex[3]] : NULL;
    return t && t->copy && t->format == RR_R8U ? t : NULL;
}

static void run_texops(const rr_frame *f)
{
    size_t i;
    for (i = 0; i < f->ntexops; i++) {
        const rr_tex_op *o = &f->texops[i];
        Texture *t;
        if (o->id >= MAX_TEXTURES) {
            fprintf(stderr, "rr: gl: texture %u past the most\n", o->id);
            continue;
        }
        t = &tex[o->id];
        /* the planes in colour (lay_ground): nothing else of this game's is drawn into and has smaller levels */
        if (o->op == RR_TEX_CREATE && o->flags & RR_TEX_TARGET && o->flags & RR_TEX_MIPS) {
            texture_free(t);
            continue;
        }
        if (o->op == RR_TEX_CREATE) {
            texture_make(t, o->format, (int)o->w, (int)o->h, o->flags, (int)o->layers);
            continue;
        }
        if (!t->t || !o->w || !o->h || (uint64_t)o->x + o->w > (uint64_t)t->w || (uint64_t)o->y + o->h > (uint64_t)t->h) {
            if (t->t)
                fprintf(stderr, "rr: gl: a write past texture %u's edge left out\n", o->id);
            continue;
        }
        t->fresh[0] = 0;
        if (t->copy) {
            write_keep(t, o, f->upload + o->at);
            continue;
        }
        writes_sent++;
        bind_to_change(t);
        if (t->array)
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, (GLint)o->x, (GLint)o->y, 0, (GLsizei)o->w, (GLsizei)o->h, 1, layout_of(t->format),
                            type_of(t->format), f->upload + o->at);
        else
            glTexSubImage2D(GL_TEXTURE_2D, 0, (GLint)o->x, (GLint)o->y, (GLsizei)o->w, (GLsizei)o->h, layout_of(t->format),
                            type_of(t->format), f->upload + o->at);
    }
    has_text = nboxes = 0;
    box_style = getenv("RR_BOX") && *getenv("RR_BOX") ? atoi(getenv("RR_BOX")) : box_asked;
    if (box_style > BOX_ORIGINAL)       /* a test: one after the other */
        box_style = (int)(frame_no / 8 % 4);
    for (i = 0; i < f->ncmds; i++)
        if (text_of(f, &f->cmds[i])) {
            has_text = 1;
            if (box_style != BOX_ORIGINAL)
                boxes_find(f, &f->cmds[i]);
        }
    for (i = 0; i < f->ncmds; i++) {
        Texture *t = text_of(f, &f->cmds[i]);
        int b, dressed = nboxes > 0 && t && f->uniforms[f->cmds[i].uniform].i[6][2] == BOX_TILES;
        /* its first picture, or its boxes change clothes: all that it holds is looked at */
        if (t && (!t->text || t->dressed != dressed)) {
            for (b = 0; b * BAND < t->h; b++)
                t->band[b].x0 = 0, t->band[b].x1 = t->w;
            t->dressed = dressed;
            t->text = 1;
            writes_send(t);
        }
    }
    for (i = 0; i < f->ntexops; i++)
        if (f->texops[i].id < MAX_TEXTURES && tex[f->texops[i].id].written)
            writes_send(&tex[f->texops[i].id]);
}

/* what a slot reads: a texture of another kind than the slot's reads as none */
static const Texture *slot_texture(int32_t id, int slot)
{
    const Texture *t = NULL;
    if (id == RR_TEX_FRAME)
        t = &screens[0].res;
    else if (id == RR_TEX_EXTRA0 || id == RR_TEX_EXTRA1)
        t = &screens[id == RR_TEX_EXTRA0 ? 1 : 2].res;
    else if (id == RR_TEX_PICTURE)
        t = &picture;
    else if (id <= RR_TEX_SIDE0 && id > RR_TEX_SIDE0 - RR_SIDES)
        t = &screens[SCREEN_SIDE0 + (RR_TEX_SIDE0 - id)].res;
    else if (id > 0 && id < MAX_TEXTURES)
        t = &tex[id];
    if (t && t->t) {
        int integer = t->format != RR_BGRA8;
        if (slot < 3 || slot >= 9 ? !t->array && !integer : slot < 6 ? !t->array && integer : t->array && !integer)
            return t;
    }
    return slot < 3 || slot >= 9 ? &none_colour : slot >= 6 ? &none_array : &none_index;
}

static void bind_slot(int slot, GLuint t, int array)
{
    if (bound[slot] == t)
        return;
    bound[slot] = t;
    glActiveTexture((GLenum)(GL_TEXTURE0 + FIRST_UNIT + slot));
    glBindTexture(array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D, t);
}

/* ---- screens ---- */

static void screen_free(Screen *s)
{
    if (s->ms_fb)
        glDeleteFramebuffers(1, &s->ms_fb);
    if (s->colour)
        glDeleteRenderbuffers(1, &s->colour);
    if (s->depth)
        glDeleteRenderbuffers(1, &s->depth);
    texture_free(&s->res);
    memset(s, 0, sizeof *s);
}

static void screen_fit(Screen *s, int w, int h, int samples, int own)
{
    GLenum depth_at = own ? GL_DEPTH_ATTACHMENT : GL_DEPTH_STENCIL_ATTACHMENT;
    if (s->w == w && s->h == h && s->samples == samples && s->own == own)
        return;
    screen_free(s);
    texture_make(&s->res, RR_BGRA8, w, h, RR_TEX_TARGET, 1);
    glGenFramebuffers(1, &s->ms_fb);
    glBindFramebuffer(GL_FRAMEBUFFER, s->ms_fb);
    glGenRenderbuffers(1, &s->depth);
    glBindRenderbuffer(GL_RENDERBUFFER, s->depth);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples > 1 ? samples : 0, own ? GL_DEPTH_COMPONENT32F : GL_DEPTH32F_STENCIL8, w, h);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, depth_at, GL_RENDERBUFFER, s->depth);
    if (samples > 1) {
        glGenRenderbuffers(1, &s->colour);
        glBindRenderbuffer(GL_RENDERBUFFER, s->colour);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, w, h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, s->colour);
    } else {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->res.t, 0);
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        fprintf(stderr, "rr: gl: a screen of %d x %d, %d samples, cannot be drawn into\n", w, h, samples);
    s->w = w;
    s->h = h;
    s->samples = samples;
    s->own = own;
}

static int sized(const rr_pass *ps) { return ps->target == RR_TARGET_SIDE && ps->width && ps->height; }

/* the screen a pass draws into; NULL a texture or the picture */
static Screen *screen_of(const rr_pass *ps)
{
    return ps->target <= RR_TARGET_EXTRA1 ? &screens[ps->target] : ps->target == RR_TARGET_WINDOW ? &screens[SCREEN_WINDOW]
         : ps->target == RR_TARGET_SIDE ? &screens[SCREEN_SIDE0 + ps->layer % RR_SIDES] : NULL;
}

/* what is drawn into textures of the frame's is always drawn, the rest only in a picture that is seen */
static int left_out(const rr_pass *ps, int seen) { return getenv("RR_NONE") ? 1 : !seen && ps->target != RR_TARGET_TEXTURE && ps->target != RR_TARGET_PICTURE && (!sized(ps) || !host_windowed()); }     /* a test leaves out the small screens too, or it takes four times as long */

static void targets_fit(const rr_frame *f, int w, int h, int seen)
{
    size_t p;
    int k, pic = 0;
    for (p = 0; p < f->npasses; p++) {
        const rr_pass *ps = &f->passes[p];
        Screen *s = screen_of(ps);
        if (left_out(ps, seen))
            continue;
        if (s) {
            int own = sized(ps);
            screen_fit(s, own ? (int)ps->width : w, own ? (int)ps->height : h, ps->target == RR_TARGET_SIDE ? (int)ps->samples : window_samples,
                       ps->target == RR_TARGET_SIDE && ps->depth_own);
            s->sized = own;
            s->used = frame_no;
        } else if (ps->target == RR_TARGET_PICTURE) {
            pic = 1;
        }
    }
    for (k = 0; k < SCREENS; k++)
        if (screens[k].w && screens[k].used != frame_no
            && (frame_no - screens[k].used > UNUSED_FRAMES || (!screens[k].sized && (screens[k].w != w || screens[k].h != h))))
            screen_free(&screens[k]);
    if (pic) {
        if (!picture.t || picture.w != w || picture.h != h)
            texture_make(&picture, RR_BGRA8, w, h, RR_TEX_TARGET, 1);
        picture_used = frame_no;
    } else if (picture.t && frame_no - picture_used > UNUSED_FRAMES) {
        texture_free(&picture);
    }
}

/* ---- drawing ---- */

/* what clears and copies go by: all of the target */
static void open_masks(void)
{
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
}

static void use_program(GLuint p)
{
    if (program_used != p)
        glUseProgram(program_used = p);
}

static void stencil_state(const rr_cmd *c)
{
    if (c->stencil == RR_STENCIL_OFF) {
        glDisable(GL_STENCIL_TEST);
        return;
    }
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(c->stencil == RR_STENCIL_SET ? GL_ALWAYS : GL_EQUAL, c->ref, c->read_mask);
    glStencilMask(c->write_mask);
    switch (c->stencil) {
    case RR_STENCIL_EQUAL_INC: glStencilOp(GL_KEEP, GL_INCR, GL_INCR); break;
    case RR_STENCIL_SET: glStencilOp(GL_KEEP, GL_REPLACE, GL_REPLACE); break;
    case RR_STENCIL_MARK: glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE); break;
    default: glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP); break;
    }
}

/* depth, stencil, culling and bias: a screen's draws alone have them */
static void screen_state(const rr_pass *ps, const rr_cmd *c, int screen)
{
    if (!screen || c->depth == RR_DEPTH_OFF) {
        glDisable(GL_DEPTH_TEST);
    } else {
        glEnable(GL_DEPTH_TEST);
        glDepthMask(c->depth == RR_DEPTH_KEEP ? GL_FALSE : GL_TRUE);
        glDepthFunc(c->depth == RR_DEPTH_SET ? GL_ALWAYS : ps->depth_greater ? GL_GEQUAL : GL_LEQUAL);
    }
    if (!screen || (ps->target == RR_TARGET_SIDE && ps->depth_own))
        glDisable(GL_STENCIL_TEST);
    else
        stencil_state(c);
    if (!screen || c->cull == RR_CULL_NONE) {
        glDisable(GL_CULL_FACE);
    } else {
        /* OpenGL judges a winding with y up, the draw's view has it down: the other way round */
        glEnable(GL_CULL_FACE);
        glCullFace(c->cull == RR_CULL_FRONT ? GL_FRONT : GL_BACK);
        glFrontFace(c->front_ccw ? GL_CW : GL_CCW);
    }
    if (screen && (c->bias != 0.0f || c->slope != 0.0f)) {
        float nearer = ps->depth_greater ? 1.0f : -1.0f;
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(nearer * c->slope, nearer * c->bias);
    } else {
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
}

static void draw(const rr_frame *f, const rr_pass *ps, const rr_cmd *c, const Batch *b, int screen, int integer, int tw, int th, const int view[4])
{
    GLuint p = b ? b->layer ? layer_program : many_program[c->program] : program_of(c->program, c->shader < MAX_SHADERS ? c->shader : 0);
    int in_view = c->space == RR_SPACE_VIEW, k;
    if (!p || !c->vertices || !c->instances)
        return;
    /* A list is drawn once for each group of strips, and only the stencil keeps it to them: the GPU worked out all of it each
     * time (the map of the era: 32 times). Its rectangle holds its strips (compose.c, list_draws), so it is kept to that */
    if (c->scissor || (scale && screen && c->program >= LIST_FIRST && (c->program <= LIST_LAST || c->program == LIST_MESH))) {
        int x0, y0, x1, y1;
        rr_scissor(f->uniforms[c->uniform].f[2], in_view ? f->width : tw, in_view ? f->height : th, in_view ? view[0] : 0,
                   in_view ? view[1] : 0, in_view ? view[2] : tw, in_view ? view[3] : th, &x0, &y0, &x1, &y1);
        if (x1 <= x0 || y1 <= y0)
            return;
        glEnable(GL_SCISSOR_TEST);
        glScissor(x0, y0, x1 - x0, y1 - y0);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    if (in_view)
        glViewport(view[0], view[1], view[2], view[3]);
    else
        glViewport(0, 0, tw, th);
    glDepthRangef(0.0f, c->depth_max > 0.0f ? c->depth_max : 1.0f);
    screen_state(ps, c, screen);
    if (c->blend == RR_BLEND_NOCOLOUR)
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    else
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (c->blend == RR_BLEND_OVER && !integer)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    for (k = 0; k < RR_TEX_SLOTS; k++) {
        const Texture *t = slot_texture(c->tex[k], k);
        bind_slot(k, t->t, t->array);
    }
    if (b)
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, uniform_buffer, (GLintptr)b->block_at * 256, MANY_MOST * 256);
    else
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, uniform_buffer, (GLintptr)c->uniform * 256, 256);
    use_program(p);
    if (b)
        glUniform1i(0, (GLint)b->map_at);
    calls++;
    shapes += b ? b->instances : c->instances * c->vertices / 6;
    for (k = 0; k < 3; k++)
        if (c->program == RR_CLIP_PROGRAM)
            glEnable((GLenum)(GL_CLIP_DISTANCE0 + k));
        else
            glDisable((GLenum)(GL_CLIP_DISTANCE0 + k));
    /* Six vertices an instance, sent as plain triangles (build-shaders.sh, FLAT): the GPU starts each instance's vertices
     * anew, slow for the thousands of small squares that tiles are */
    if (c->program == LIST_MESH)
        glDrawArraysInstanced(GL_TRIANGLES, 0, (GLsizei)c->vertices, (GLsizei)c->instances);
    else
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(c->vertices * (b ? b->instances : c->instances)));
}

/* a texture's smaller levels, each from the one before, by the engine's own program */
static void make_levels(Texture *t, int layer, size_t block)
{
    GLuint p = program_of(t->array ? RR_MIPS_LAYER : RR_MIPS, 0);
    int lv, k;
    if (!p)
        return;
    open_masks();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDepthRangef(0.0f, 1.0f);
    for (k = 0; k < 3; k++)
        glDisable((GLenum)(GL_CLIP_DISTANCE0 + k));
    use_program(p);
    glBindBufferRange(GL_UNIFORM_BUFFER, 0, uniform_buffer, (GLintptr)block * 256, 256);
    for (lv = 1; lv < t->levels; lv++) {
        GLuint *view = &t->view[layer * t->levels + lv - 1];
        if (!*view) {
            glGenTextures(1, view);
            glTextureView(*view, t->array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D, t->t, GL_RGBA8, (GLuint)(lv - 1), 1, (GLuint)layer, 1);
        }
        bind_slot(0, *view, t->array);
        glBindFramebuffer(GL_FRAMEBUFFER, t->fb[layer * t->levels + lv]);
        glViewport(0, 0, level_size(t->w, lv), level_size(t->h, lv));
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6, 1);
    }
    /* an array was in a slot for plain textures: the next draw binds it anew */
    if (t->array) {
        glActiveTexture(GL_TEXTURE0 + FIRST_UNIT);
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
    }
    bound[0] = 0;
}

static void run_passes(const rr_frame *f, int w, int h, float aspect, int seen)
{
    size_t p, i;
    for (p = 0; p < f->npasses; p++) {
        const rr_pass *ps = &f->passes[p];
        Screen *s = screen_of(ps);
        Texture *t = NULL;
        int tw, th, view[4], integer = 0, layer = 0;
        if (left_out(ps, seen))
            continue;
        if (s) {
            tw = s->w;
            th = s->h;
            glBindFramebuffer(GL_FRAMEBUFFER, s->ms_fb);
            open_masks();
            glClearBufferfv(GL_COLOR, 0, ps->clear);
            if (s->own)
                glClearBufferfv(GL_DEPTH, 0, &ps->depth_clear);
            else
                glClearBufferfi(GL_DEPTH_STENCIL, 0, ps->depth_greater ? 0.0f : 1.0f, 0);
        } else {
            t = ps->target == RR_TARGET_PICTURE ? &picture : ps->texture < MAX_TEXTURES ? &tex[ps->texture] : NULL;
            layer = t && t->array ? (int)ps->layer : 0;
            if (!t || !t->target || layer >= t->layers) {
                if (ps->count)
                    fprintf(stderr, "rr: gl: a pass into no target (%u, texture %u, layer %u) left out\n", ps->target, ps->texture, ps->layer);
                continue;
            }
            tw = t->w;
            th = t->h;
            integer = t->format != RR_BGRA8;
            glBindFramebuffer(GL_FRAMEBUFFER, t->fb[layer * t->levels]);
            if (!ps->load || t->fresh[layer]) {
                open_masks();
                if (integer) {
                    GLuint clear[4] = { (GLuint)ps->clear[0], 0, 0, 0 };
                    glClearBufferuiv(GL_COLOR, 0, clear);
                } else {
                    glClearBufferfv(GL_COLOR, 0, ps->clear);
                }
            }
            t->fresh[layer] = 0;
        }
        rr_view(ps->target == RR_TARGET_TEXTURE || sized(ps) ? f->aspect : aspect, tw, th, &view[0], &view[1], &view[2], &view[3]);
        for (i = ps->first; i < ps->first + ps->count; i++)
            if ((!scale || f->cmds[i].program != OVERLAY) && role[i] != -2)
                draw(f, ps, &f->cmds[i], role[i] >= 0 ? &batches[role[i]] : NULL, s != NULL, integer, tw, th, view);
        if (s && s->samples > 1) {
            open_masks();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, s->ms_fb);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s->res.fb[0]);
            glBlitFramebuffer(0, 0, tw, th, 0, 0, tw, th, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        if (t && ps->mips && t->levels > 1)
            make_levels(t, layer, f->nuniforms);
    }
}

static int may_join(const rr_cmd *c)
{
    return many_program[c->program] && !c->shader && !c->scissor && c->depth == RR_DEPTH_LEQUAL && c->blend == RR_BLEND_REPLACE
        && (c->stencil == RR_STENCIL_OFF || c->stencil == RR_STENCIL_EQUAL) && (c->space == RR_SPACE_VIEW || c->space == RR_SPACE_TARGET) && c->cull == RR_CULL_NONE
        && c->bias == 0.0f && c->slope == 0.0f && c->vertices == 6 && c->instances > 0 && c->instances < 1u << 24;
}

static int joins(const rr_cmd *a, const rr_cmd *b)
{
    return a->program == b->program && a->space == b->space && a->stencil == b->stencil && a->read_mask == b->read_mask && a->ref == b->ref
        && a->depth_max == b->depth_max && !memcmp(a->tex, b->tex, sizeof a->tex);
}

/* no offset-per-tile: port/layer.* can draw it */
static int is_layer(const rr_frame *f, const rr_cmd *b)
{
    return layer_program && b->program == TILES && !f->uniforms[b->uniform].i[3][3];
}

/* A layer's solid tiles, a, and its mixed ones, b, that b's draw can do alone: where port/layer.* draws it, and in a strip
 * thinner than a tile, the same small squares worked out twice (tiles.vert, i[6].x 3) */
static int one_of_two(const rr_frame *f, const rr_cmd *a, const rr_cmd *b)
{
    const rr_uniform *u = &f->uniforms[a->uniform], *v = &f->uniforms[b->uniform];
    rr_uniform same = *u;
    if (a->program != TILES_SOLID || b->program != TILES || a->uniform == b->uniform || (!is_layer(f, b) && u->f[2][3] - u->f[2][1] >= 8.0f)
        || a->stencil != b->stencil || a->read_mask != b->read_mask || a->ref != b->ref || a->depth_max != b->depth_max
        || a->instances != b->instances || memcmp(a->tex, b->tex, sizeof a->tex))
        return 0;
    same.i[6][0] = v->i[6][0];
    return !memcmp(&same, v, sizeof same);
}

static void plan_batches(const rr_frame *f, int seen)
{
    size_t p, i, k, from;
    nbatches = 0;
    if (cap_role < f->ncmds) {
        free(role);
        role = some(cap_role = f->ncmds * 2, sizeof *role);
    }
    memset(role, 0xFF, f->ncmds * sizeof *role);
    if (!scale || one_by_one)
        return;
    for (p = 0; p < f->npasses; p++) {
        const rr_pass *ps = &f->passes[p];
        if (left_out(ps, seen) || !screen_of(ps))
            continue;
        from = nbatches;                /* the open ones: of this run of draws */
        for (i = ps->first; i < ps->first + ps->count; i++) {
            const rr_cmd *c = &f->cmds[i];
            Batch *b = NULL;
            int layer;
            if (!may_join(c)) {
                from = nbatches;
                continue;
            }
            if (i + 1 < ps->first + ps->count && may_join(c + 1) && one_of_two(f, c, c + 1)) {
                role[i] = -2;
                continue;
            }
            layer = i > ps->first && role[i - 1] == -2 && one_of_two(f, c - 1, c) && is_layer(f, c);
            for (k = nbatches > from + GROUPS ? nbatches - GROUPS : from; k < nbatches && !b; k++)
                if (batches[k].n < MANY_MOST && batches[k].layer == layer && joins(batches[k].c, c))
                    b = &batches[k];
            if (!b) {
                if (nbatches == cap_batches) {
                    cap_batches = cap_batches ? cap_batches * 2 : 64;
                    if (!(batches = realloc(batches, cap_batches * sizeof *batches)))
                        exit(70);
                }
                b = &batches[nbatches++];
                b->c = c;
                b->n = b->instances = 0;
                b->layer = layer;
            }
            b->cmd[b->n++] = (uint32_t)i;
            b->instances += layer ? 2 : c->instances;
        }
    }
    for (k = 0; k < nbatches; k++)
        for (i = 0; (batches[k].layer || batches[k].n >= MANY_LEAST) && i < batches[k].n; i++)
            role[batches[k].cmd[i]] = i ? -2 : (int32_t)k;
}

/* the boxes over the finished picture, each drawn anew with its letters (`dress` in rr_open) */
static void boxes_dress(const rr_frame *f, const Texture *from, const int view[4])
{
    float size = (float)view[3] / 720.0f;               /* the styles are made for a picture of 720 rows */
    int k, w = f->width / 2, h = f->height / 2;
    if (softened.w != w || softened.h != h)
        texture_make(&softened, RR_BGRA8, w, h, RR_TEX_TARGET, 1);
    glEnable(GL_SCISSOR_TEST);
    for (k = 0; k < nboxes; k++) {
        const float *b = boxes[k];
        float x0 = b[0] * (float)view[2], y0 = b[1] * (float)view[3], x1 = b[2] * (float)view[2], y1 = b[3] * (float)view[3];
        int room = (int)(24.0f * size), sx = view[0] + (int)x0 - room, sy = view[1] + (int)y0 - room;
        if (box_style == BOX_GLASS) {
            int bx = (int)(b[0] * (float)w) - 2, by = (int)(b[1] * (float)h) - 2;
            glBindFramebuffer(GL_FRAMEBUFFER, softened.fb[0]);
            glViewport(0, 0, w, h);
            glScissor(bx > 0 ? bx : 0, by > 0 ? by : 0, (int)((b[2] - b[0]) * (float)w) + 5, (int)((b[3] - b[1]) * (float)h) + 5);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, from->t);
            use_program(soften);
            glUniform1i(0, scale);
            glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, whole.fb[0]);
        glViewport(view[0], view[1], view[2], view[3]);
        glScissor(sx > 0 ? sx : 0, sy > 0 ? sy : 0, (int)(x1 - x0) + 2 * room + 1, (int)(y1 - y0) + 2 * room + 1);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, softened.t);
        glBindSampler(0, smooth_sampler);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, from->t);
        use_program(dress);
        glUniform2f(0, (float)view[2] / (float)from->w, (float)view[3] / (float)from->h);
        glUniform4f(1, (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, (x1 - x0) * 0.5f, (y1 - y0) * 0.5f);
        glUniform4f(2, size, box_light, (float)scale, 0.0f);
        glUniform1i(3, box_style);
        glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
    }
    glDisable(GL_SCISSOR_TEST);
}

/* the window's screen made as large as the window, and the overlays over it */
static void finish_whole(const rr_frame *f, int w, int h)
{
    static const float black[4] = { 0, 0, 0, 1 };
    const Texture *from = &screens[SCREEN_WINDOW].res;
    int view[4], k, text = has_text && !nboxes && even && from->w;
    size_t p, i;
    if (whole.w != w || whole.h != h)
        texture_make(&whole, RR_BGRA8, w, h, RR_TEX_TARGET, 1);
    if (text && (evened.w != from->w || evened.h != from->h))
        texture_make(&evened, RR_BGRA8, from->w, from->h, RR_TEX_TARGET, 1);
    rr_view(f->aspect, w, h, &view[0], &view[1], &view[2], &view[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, whole.fb[0]);
    open_masks();
    glClearBufferfv(GL_COLOR, 0, black);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDepthRangef(0.0f, 1.0f);
    for (k = 0; k < 3; k++)
        glDisable((GLenum)(GL_CLIP_DISTANCE0 + k));
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, from->t);
    glBindSampler(1, smooth_sampler);
    if (text) {
        glBindFramebuffer(GL_FRAMEBUFFER, evened.fb[0]);
        glViewport(0, 0, from->w, from->h);
        use_program(even);
        glUniform1i(0, scale);
        glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
        glBindFramebuffer(GL_FRAMEBUFFER, whole.fb[0]);
        from = &evened;
        glBindTexture(GL_TEXTURE_2D, from->t);
    }
    glViewport(view[0], view[1], view[2], view[3]);
    use_program(enlarge);
    glUniform2f(0, (float)view[2] / (float)from->w, (float)view[3] / (float)from->h);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 1);
    if (nboxes && dress && soften)
        boxes_dress(f, from, view);
    for (p = 0; p < f->npasses; p++) {
        const rr_pass *ps = &f->passes[p];
        for (i = ps->first; ps->target == RR_TARGET_WINDOW && i < ps->first + ps->count; i++)
            if (f->cmds[i].program == OVERLAY)
                draw(f, ps, &f->cmds[i], NULL, 0, 0, w, h, view);
    }
}

/* each draw's block given its target's size and samples; ow x oh: the window's */
static void send_buffers(const rr_frame *f, int w, int h, int ow, int oh, int seen)
{
    static rr_uniform *blocks;
    static uint32_t *data;
    static size_t cap, data_cap;
    size_t p, i, k, nblocks = f->nuniforms + 1, nwords = f->data_words;
    plan_batches(f, seen);
    for (k = 0; k < nbatches; k++)
        if (batches[k].layer || batches[k].n >= MANY_LEAST) {
            batches[k].block_at = (uint32_t)nblocks;
            batches[k].map_at = (uint32_t)nwords;
            nblocks += batches[k].n;
            nwords += batches[k].instances;
        }
    if (cap < nblocks + MANY_MOST) {    /* past the last: a batch's range is always whole */
        cap = (nblocks + MANY_MOST) * 2;
        free(blocks);
        blocks = some(cap, sizeof *blocks);
    }
    memcpy(blocks, f->uniforms, f->nuniforms * sizeof *blocks);
    for (p = 0; p < f->npasses; p++) {
        const rr_pass *ps = &f->passes[p];
        const Screen *s = screen_of(ps);
        const Texture *t = ps->target == RR_TARGET_TEXTURE && ps->texture < MAX_TEXTURES ? &tex[ps->texture] : NULL;
        if (left_out(ps, seen))
            continue;
        for (i = ps->first; i < ps->first + ps->count; i++) {
            /* a block that several draws share, in passes of different sizes, would need its own copies: as in rr_vulkan.c, it is
               taken that none does */
            float *at = blocks[f->cmds[i].uniform].f[0];
            at[0] = (float)(s ? s->w : t ? t->w : w);
            at[1] = (float)(s ? s->h : t ? t->h : h);
            at[2] = (float)(s ? s->samples : 1);
            at[3] = 1.0f;
            if (scale && f->cmds[i].program == OVERLAY) {
                at[0] = (float)ow;
                at[1] = (float)oh;
            }
        }
    }
    for (i = 0; scale && !one_by_one && i + 1 < f->ncmds; i++)
        if (role[i] == -2 && one_of_two(f, &f->cmds[i], &f->cmds[i + 1]))
            blocks[f->cmds[i + 1].uniform].i[6][0] = 3;
    /* A layer scrolled by a part of a pixel can have a pixel's centre right on the edge of two texels, taken by either as the
     * GPU rounds: moved by less than the finest scroll (1/256), it is always the same one's */
    for (i = 0; scale && i < f->ncmds; i++)
        if (f->cmds[i].program == TILES || f->cmds[i].program == TILES_SOLID)
            for (k = 2; k < 4; k++)
                blocks[f->cmds[i].uniform].f[4][k] = f->uniforms[f->cmds[i].uniform].f[4][k] + 1.0f / 1024.0f;
    /* the smaller levels' block, past the frame's */
    memset(&blocks[f->nuniforms], 0, sizeof *blocks);
    blocks[f->nuniforms].f[0][2] = 1.0f;
    blocks[f->nuniforms].f[0][3] = 1.0f;
    if (data_cap < nwords + 1) {
        data_cap = (nwords + 1) * 2;
        free(data);
        data = some(data_cap, sizeof *data);
    }
    if (f->data_words)
        memcpy(data, f->data, f->data_words * 4);
    /* a dressed box's tiles: those of its frame are not drawn, the letters' have see-through dots (`undressed`) */
    for (i = 0; nboxes && i < f->ncmds; i++) {
        const Texture *t = text_of(f, &f->cmds[i]);
        uint32_t *class = data + f->uniforms[f->cmds[i].uniform].i[6][1], tile;
        for (tile = BOX_FRAME; t && t->dressed && tile < BOX_TILES; tile++) {
            uint32_t *in = &class[tile >> 4], bits = 3u << (tile & 15) * 2;
            if (tile < BOX_LETTERS)
                *in &= ~bits;
            else if ((*in & bits) == (0x55555555u & bits))
                *in ^= bits;            /* solid (1) to mixed (2) */
        }
    }
    for (k = 0; k < nbatches; k++) {
        uint32_t *at = &data[batches[k].map_at], n;
        for (i = 0; (batches[k].layer || batches[k].n >= MANY_LEAST) && i < batches[k].n; i++) {
            const rr_cmd *c = &f->cmds[batches[k].cmd[i]];
            blocks[batches[k].block_at + i] = blocks[c->uniform];
            for (n = 0; n < (batches[k].layer ? 2 : c->instances); n++)
                *at++ = (uint32_t)i << 24 | n;
        }
    }
    glBindBuffer(GL_UNIFORM_BUFFER, uniform_buffer);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)((nblocks + MANY_MOST) * sizeof *blocks), blocks, GL_STREAM_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, data_buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(nwords ? nwords * 4 : 4), nwords ? data : NULL, GL_STREAM_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, data_buffer);
    glActiveTexture(GL_TEXTURE0 + WORDS_UNIT);
    glBindTexture(GL_TEXTURE_BUFFER, data_texture);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R32UI, data_buffer);
}

/* A list is drawn once for each group of strips, all of it, and the map of the era is a list of 224 shapes, one for each line,
 * with 32 strips: 7000 shapes for the 224 that are seen. Each draw keeps the shapes from the first to the last that reach
 * into its strip (list.vert: a vertex's place is y * f[6].y whatever its w is, if that is not behind the eye) */
static void lists_kept_short(rr_frame *f)
{
    size_t i;
    for (i = 0; scale && !one_by_one && i < f->ncmds; i++) {
        rr_cmd *c = &f->cmds[i];
        rr_uniform *u = &f->uniforms[c->uniform];
        const uint32_t *words = f->data + u->i[0][0];
        float top = u->f[2][1] - 1.0f, foot = u->f[2][3] + 1.0f;       /* a dot more, for the rounding to whole pixels */
        uint32_t v, first = c->vertices, end = 0;
        if (c->program != LIST_FIRST || c->instances != 1 || c->vertices < 12 || c->vertices % 6 || c->space != RR_SPACE_VIEW
            || foot - top >= (float)f->height)
            continue;
        for (v = 0; v < c->vertices; v += 6) {
            float least = 1e30f, most = -1e30f;
            uint32_t k;
            for (k = v; k < v + 6; k++) {
                float at[3];                    /* y, z, w */
                memcpy(at, &words[k * 7 + 1], sizeof at);
                if (!(at[2] >= 0.0f))
                    break;
                at[0] *= u->f[6][1];
                least = at[0] < least ? at[0] : least;
                most = at[0] > most ? at[0] : most;
            }
            if (k < v + 6)
                break;
            if (most >= top && least <= foot) {
                first = v < first ? v : first;
                end = v + 6;
            }
        }
        if (v < c->vertices || end <= first)
            continue;
        u->i[0][0] += (int32_t)(first * 7);
        c->vertices = end - first;
    }
}

static void load_shaders(rr_frame *f)
{
    uint32_t i;
    int k;
    for (i = 0; i < f->nshaders; i++) {
        uint32_t id = f->shaders[i].id;
        if (id && id < MAX_SHADERS) {
            game_frag[id] = compile(GL_FRAGMENT_SHADER, f->shaders[i].code, f->shaders[i].size, "game shader", (int)id);
            for (k = 0; k < RR_PROGRAMS; k++)
                linked[k][id] = link_failed[k][id] = 0;
        }
        free((void *)f->shaders[i].code);
        f->shaders[i].code = NULL;
    }
    f->nshaders = 0;
}

/* where a picture's time goes: a line in the log each 300 pictures, the averages in ms. Drawing waits
 * for the GPU where that is behind */
enum { T_FIT, T_TEXTURES, T_BUFFERS, T_DRAWS, T_SWAP, T_COUNT };
static uint64_t t_sum[T_COUNT], t_last;
/* the GPU's own time for a picture, asked for when it is long known, so that nothing waits */
static GLuint gpu_query[8];
static uint64_t gpu_sum, gpu_counted, gpu_most;
static struct { uint64_t ns; unsigned draws, calls, writes, sent; } slowest;
static void gpu_begin(void)
{
    static uint64_t n;
    GLuint ready = 0, ns = 0, *q = &gpu_query[n++ % 8];
    if (*q) {
        glGetQueryObjectuiv(*q, GL_QUERY_RESULT_AVAILABLE, &ready);
        if (ready) {
            glGetQueryObjectuiv(*q, GL_QUERY_RESULT, &ns);
            gpu_sum += ns;
            gpu_most = ns > gpu_most ? ns : gpu_most;
            gpu_counted++;
        }
    } else {
        glGenQueries(1, q);
    }
    glBeginQuery(GL_TIME_ELAPSED, *q);
}
static void time_to(int k)
{
    uint64_t now = host_ticks_ns();
    t_sum[k] += now - t_last;
    t_last = now;
}

static void times_say(const rr_frame *f, int w, int h)
{
    static uint64_t since, draws, words, upload, passes;
    static uint32_t kinds[RR_PROGRAMS + 1];     /* the draws of each program; the last: with a game's shader */
    uint64_t now = host_ticks_ns();
    int k;
    static uint64_t before;
    static size_t calls_before;
    if (before && now - before > slowest.ns) {
        slowest.ns = now - before;
        slowest.draws = (unsigned)f->ncmds;
        slowest.calls = (unsigned)(calls - calls_before);
        slowest.writes = (unsigned)f->ntexops;
        slowest.sent = writes_sent;
    }
    before = now;
    writes_sent = 0;
    calls_before = calls;
    draws += f->ncmds;
    for (k = 0; k < (int)f->ncmds; k++)
        kinds[f->cmds[k].shader ? RR_PROGRAMS : f->cmds[k].program]++;
    passes += f->npasses;
    words += f->data_words;
    for (k = 0; k < (int)f->ntexops; k++)
        if (f->texops[k].op != RR_TEX_CREATE)
            upload += (uint64_t)f->texops[k].w * f->texops[k].h;
    if (frame_no % 300)
        return;
    if (since)
        fprintf(stderr, "rr: gl: %.1f a second, %dx%d, %d samples: fit %.2f textures %.2f buffers %.2f draws %.2f swap %.2f, gpu %.2f ms; "
                "%u draws in %u calls of %u shapes %u passes %u KB data %u K texels\n", 300e9 / (double)(now - since), w, h, window_samples, t_sum[T_FIT] / 300e6,
                t_sum[T_TEXTURES] / 300e6, t_sum[T_BUFFERS] / 300e6, t_sum[T_DRAWS] / 300e6, t_sum[T_SWAP] / 300e6, gpu_counted ? (double)gpu_sum / 1e6 / (double)gpu_counted : 0.0,
                (unsigned)(draws / 300), (unsigned)(calls / 300), (unsigned)(shapes / 300), (unsigned)(passes / 300), (unsigned)(words / 300 / 256), (unsigned)(upload / 300 / 1024));
    fprintf(stderr, "rr: gl: programs:");
    for (k = 0; k <= RR_PROGRAMS; k++)
        if (kinds[k] >= 30)
            fprintf(stderr, " %d x%.1f", k, kinds[k] / 300.0);
    fprintf(stderr, "\nrr: gl: the slowest picture took %.1f ms (%u draws in %u calls, %u texture writes in %u), the GPU %.1f ms at most; %u programs made in %.0f ms\n",
            (double)slowest.ns / 1e6, slowest.draws, slowest.calls, slowest.writes, slowest.sent, (double)gpu_most / 1e6, made_count, (double)made_ns / 1e6);
    memset(&slowest, 0, sizeof slowest);
    gpu_most = made_ns = made_count = 0;
    calls_before = 0;
    memset(kinds, 0, sizeof kinds);
    memset(t_sum, 0, sizeof t_sum);
    gpu_sum = gpu_counted = 0;
    calls = shapes = 0;
    draws = words = upload = passes = 0;
    since = host_ticks_ns();
}

volatile int rr_gl_rate;                /* on Switch both sticks pressed turn it over (host_switch.c) */

/* the pictures a second, small, in the upper right corner of the bound target; up: its first row is at the foot, h rows high */
static void rate_show(int w, int h, int up, int dot)
{
    static const uint16_t digit[10] = { 0x7B6F, 0x2492, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF };   /* 3 x 5 */
    static const float white[4] = { 1, 1, 1, 1 }, black[4] = { 0, 0, 0, 1 };
    static uint64_t since;
    static int shown, count;
    uint64_t now = host_ticks_ns();
    int x = w - 16 * dot, y = 5 * dot, k, b, n;
    count++;
    if (!since || now - since >= 500000000) {
        shown = since ? (int)((double)count * 1e9 / (double)(now - since) + 0.5) : 0;
        shown = shown > 999 ? 999 : shown;
        since = now;
        count = 0;
    }
    open_masks();
    glEnable(GL_SCISSOR_TEST);
#define BOX(x0, y0, bw, bh, colour) (glScissor(x0, up ? h - (y0) - (bh) : (y0), bw, bh), glClearBufferfv(GL_COLOR, 0, colour))
    BOX(x - 2 * dot, y - 2 * dot, 15 * dot, 9 * dot, black);
    for (k = 2, n = shown; k >= 0 && (n || k == 2); k--, n /= 10)
        for (b = 0; b < 15; b++)
            if (digit[n % 10] >> (14 - b) & 1)
                BOX(x + (k * 4 + b % 3) * dot, y + b / 3 * dot, dot, dot, white);
#undef BOX
    glDisable(GL_SCISSOR_TEST);
}

/* The title's painting is made for the window's size, a pixel for a pixel (the game's video/painting.c, its only draw list) */
static int has_painting(const rr_frame *f)
{
    size_t i;
    for (i = 0; i < f->ncmds; i++)
        if (f->cmds[i].program >= LIST_FIRST && f->cmds[i].program <= LIST_LAST && f->cmds[i].vertices)
            return 1;
    return 0;
}

/* Mode 7's plane, and the plane in colour for each palette, are not made: its shader finds the texels by itself, from the map
 * (build-shaders.sh, plane). The engine tells the map only when the plane is to be made anew */
static void lay_ground(rr_frame *f)
{
    static int32_t map;
    size_t p, i, n = 0;
    for (p = 0; p < f->npasses; p++) {
        const rr_pass *ps = &f->passes[p];
        int program = ps->count ? (int)f->cmds[ps->first].program : -1;
        if (program == PLANE)
            map = f->cmds[ps->first].tex[3];
        if (program != PLANE && program != TINT)
            f->passes[n++] = *ps;
    }
    f->npasses = n;
    for (i = 0; i < f->ncmds; i++)
        if (f->cmds[i].program == MODE7) {
            int32_t *t = f->cmds[i].tex;
            t[1] = t[2] = t[6] = t[7] = t[8] = 0;
            t[5] = map;
        }
}

/* RR_ONLY=" 12 340 ", for a test: the only pictures that are drawn, by number. RR_ASKED=file: writes the numbers of those that are
 * read. RR_NONE=1: nothing is drawn, not even what pictures are made of */
static int is_asked(const char *only)
{
    char number[24];
    snprintf(number, sizeof number, " %llu ", (unsigned long long)frame_no);
    return strstr(only, number) != NULL;
}

int rr_draw(rr_frame *f)
{
    int w = f->width, h = f->height, ow, oh, has_window = 0, seen, window = host_windowed();
    float aspect = f->aspect;
    size_t p;
    GLenum e;
    take_context();
    frame_no++;
    for (p = 0; p < f->npasses; p++)
        has_window |= f->passes[p].target == RR_TARGET_WINDOW;
    if (window) {
        host_window_take(&w, &h);
        seen = has_window && w > 0 && h > 0;
    } else {
        const char *size = getenv("RR_SIZE"), *every = getenv("RR_EVERY");
        int n = every ? atoi(every) : 1;
        if (size)
            sscanf(size, "%dx%d", &w, &h);
        else
            aspect = 0;
        seen = has_window && (getenv("RR_ONLY") ? is_asked(getenv("RR_ONLY")) : frame_no % (uint64_t)(n > 0 ? n : 1) == 0);
    }
    if (w < 1 || h < 1)
        w = h = 1;
    ow = w;
    oh = h;
    if (window)
        scale_usual = h > 720 ? 3 : 2;
    scale = has_painting(f) ? 0 : scale_usual;
    if (scale) {
        w = f->width * scale;
        h = f->height * scale;
        aspect = 0;
    }
    t_last = host_ticks_ns();
    gpu_begin();
    load_shaders(f);
    lay_ground(f);
    targets_fit(f, w, h, seen);
    time_to(T_FIT);
    run_texops(f);
    time_to(T_TEXTURES);
    lists_kept_short(f);
    send_buffers(f, w, h, ow, oh, seen);
    time_to(T_BUFFERS);
    run_passes(f, w, h, aspect, seen);
    if (scale && seen)
        finish_whole(f, ow, oh);
    read_w = seen && !window ? ow : 0;
    read_h = oh;
    if (window && seen) {
        EGLint surface_h = oh;
#ifdef __SWITCH__
        surface_h = host_switch_surface_height();       /* eglQuerySurface says 0 there */
#endif
        open_masks();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (scale ? whole : screens[SCREEN_WINDOW].res).fb[0]);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        /* into the surface's upper left corner, which is what the host shows of it */
        glBlitFramebuffer(0, 0, ow, oh, 0, surface_h, ow, surface_h - oh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (rr_gl_rate)
            rate_show(ow, surface_h, 1, oh / 180);
    }
    if (!window && seen && getenv("RR_RATE") && *getenv("RR_RATE")) {
        glBindFramebuffer(GL_FRAMEBUFFER, (scale ? whole : screens[SCREEN_WINDOW].res).fb[0]);
        rate_show(ow, oh, 0, 4);
    }
    if ((e = glGetError()) != GL_NO_ERROR) {
        static int said;
        if (said++ < 20)
            fprintf(stderr, "rr: gl: error 0x%x in picture %llu\n", e, (unsigned long long)frame_no);
    }
    time_to(T_DRAWS);
    glEndQuery(GL_TIME_ELAPSED);
    if (window && seen && !eglSwapBuffers(display, surface)) {
        static int told;
        if (told++ < 5)
            fprintf(stderr, "rr: gl: picture %llu could not be shown (0x%x)\n", (unsigned long long)frame_no, (unsigned)eglGetError());
    }
    time_to(T_SWAP);
    if (window || getenv("RR_TIMES"))
        times_say(f, w, h);
    if (window)
        host_window_give(host_window_handle());
    else
        rr_gl_leave();                      /* a test's pictures are read by the game's thread */
    return window && seen;
}

int rr_read(uint32_t *argb, int *w, int *h)
{
    const char *asked = getenv("RR_ASKED");
    FILE *f = asked ? fopen(asked, "a") : NULL;
    if (f) {
        fprintf(f, " %llu ", (unsigned long long)frame_no);
        fclose(f);
    }
    *w = read_w;
    *h = read_h;
    if (!read_w || !(scale ? whole : screens[SCREEN_WINDOW].res).fb)
        return 0;
    if (argb) {
        take_context();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (scale ? whole : screens[SCREEN_WINDOW].res).fb[0]);
        glReadPixels(0, 0, read_w, read_h, GL_BGRA, GL_UNSIGNED_BYTE, argb);
        rr_gl_leave();
    }
    return 1;
}

/* ---- opening ---- */

static GLuint sampler_make(GLenum wrap, int linear)
{
    static const float nothing[4] = { 0 };
    GLuint s;
    glGenSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, (GLint)wrap);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, (GLint)wrap);
    glSamplerParameterfv(s, GL_TEXTURE_BORDER_COLOR, nothing);
    if (linear)
        glSamplerParameterf(s, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, 4.0f);
    return s;
}

int rr_open(void)
{
    static const uint8_t at_once[] = { 0, 1, 2, 11, 13, 15, 16, 22 };
    GLuint many_vs = 0;                 /* tiles and solid tiles have the same vertex stage */
    GLint in_vertex = 0;
    GLuint vao;
    int k;
    uint64_t began = host_ticks_ns();
    if (!open_context()) {
        fprintf(stderr, "rr: gl: no OpenGL 4.3 (EGL 0x%x)\n", (unsigned)eglGetError());
        rr_close();
        return 0;
    }
    glGetIntegerv(GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS, &in_vertex);
    glGetIntegerv(GL_MAX_SAMPLES, &samples_most);
    fprintf(stderr, "rr: gl: %s, %s, %d samples at most, %d storage blocks in the vertex stage\n", (const char *)glGetString(GL_RENDERER),
            (const char *)glGetString(GL_VERSION), samples_most, in_vertex);
    one_by_one = getenv("RR_MANY") && !atoi(getenv("RR_MANY"));
    if (getenv("RR_SCALE"))
        scale = scale_usual = atoi(getenv("RR_SCALE"));
    window_samples = scale || host_windowed() ? 1 : rr_samples_at_most(4);
    glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &uniform_buffer);
    glGenBuffers(1, &data_buffer);
    glGenTextures(1, &data_texture);
    exact = sampler_make(GL_CLAMP_TO_EDGE, 0);
    repeating = sampler_make(GL_REPEAT, 1);
    bordered = sampler_make(GL_CLAMP_TO_BORDER, 1);
    for (k = 0; k < RR_TEX_SLOTS; k++)
        glBindSampler((GLuint)(FIRST_UNIT + k), k == 1 || k == 6 ? repeating : k == 2 || k == 7 || k == 8 ? bordered : exact);
    {
        static const char vs[] = "#version 430 core\nlayout(location = 0) out vec2 at;\nvoid main()\n{\n"
            "    at = vec2(gl_VertexID == 1 ? 2.0 : 0.0, gl_VertexID == 2 ? 2.0 : 0.0);\n    gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0);\n}\n";
        static const char fs[] = "#version 430 core\nlayout(location = 0) in vec2 at;\nlayout(location = 0) out vec4 o;\n"
            "layout(binding = 1) uniform sampler2D t;\nlayout(location = 0) uniform vec2 larger;\nvoid main()\n{\n"
            "    vec2 size = vec2(textureSize(t, 0)), p = at * size, b = floor(p + 0.5);\n"
            "    o = vec4(texture(t, (b - 0.5 + clamp((p - b) * larger + 0.5, 0.0, 1.0)) / size).rgb, 1.0);\n}\n";
        /* the text box's mesh as one see-through colour: a dot of it (alpha 0) is mixed with what the left out dots beside it show,
         * and a left out one (1: no dot of the text layer) with the mesh's colour. A letter's or a frame's dot (0.5) stays */
        static const char even_fs[] = "#version 430 core\nlayout(location = 0) out vec4 o;\nlayout(binding = 1) uniform sampler2D t;\n"
            "layout(location = 0) uniform int dot_;\nvoid main()\n{\n"
            "    ivec2 p = ivec2(gl_FragCoord.xy), most = textureSize(t, 0) - 1;\n"
            "    vec4 c = texelFetch(t, p, 0), seen = vec4(0.0), mesh = vec4(0.0);\n    int most_ = 8;\n"
            "    for (int k = 0; k < most_ && abs(c.a - 0.5) > 0.25 && (k < 4 || seen.a + mesh.a == 0.0); k++) {\n"
            "        ivec2 d = k < 4 ? ivec2(k == 0 ? -1 : k == 1 ? 1 : 0, k == 2 ? -1 : k == 3 ? 1 : 0) : ivec2((k & 2) - 1, ((k & 1) * 2 - 1) * (k < 8 ? 1 : 2));\n"
            "        vec4 n = texelFetch(t, clamp(p + d * dot_, ivec2(0), most), 0);\n"
            "        if (c.a < 0.25 && n.a > 0.75)\n            seen += vec4(n.rgb, 1.0);\n"
            "        else if (c.a > 0.75 && n.a < 0.25)\n            mesh += vec4(n.rgb, 1.0);\n"
            "        else if (abs(n.a - 0.5) < 0.25)\n            most_ = 12;\n    }\n"      /* a dot between a frame and the mesh */
            "    seen += mesh;\n"
            "    o = vec4(seen.a > 0.0 ? 0.5 * (c.rgb + seen.rgb / seen.a) : c.rgb, 1.0);\n}\n";
        /* a half of the game's size: what lies behind the boxes, blurred, without the text layer's own dots */
        static const char soften_fs[] = "#version 430 core\nlayout(location = 0) out vec4 o;\nlayout(binding = 1) uniform sampler2D t;\n"
            "layout(location = 0) uniform int dot_;\nvoid main()\n{\n"
            "    vec2 p = floor(gl_FragCoord.xy) * 2.0 + 1.0, size = vec2(textureSize(t, 0));\n    vec4 sum = vec4(0.0);\n"
            "    for (int k = 0; k < 49; k++) {\n        vec2 d = vec2(k % 7 - 3, k / 7 - 3) * 2.0;\n"
            "        vec4 c = texture(t, (p + d) * float(dot_) / size);\n"           /* four dots at once */
            "        sum += vec4(c.rgb, 1.0) * (c.a > 0.99 ? exp(dot(d, d) * -0.05) : 0.0);\n    }\n"
            "    o = vec4(sum.rgb / max(sum.a, 0.0001), 1.0);\n}\n";
        /* A box in its new clothes (enum BOX_NIGHT ...), sizes in rows of a picture of 720. All of it is worked out from how far
         * a pixel is from the edge of a rounded rectangle. A letter's dots (alpha 0.5) are told from the picture's at each texel */
        static const char dress_fs[] = "#version 430 core\nlayout(location = 0) in vec2 at;\nlayout(location = 0) out vec4 o;\n"
            "layout(binding = 0) uniform sampler2D soft_;\nlayout(binding = 1) uniform sampler2D t;\n"
            "layout(location = 0) uniform vec2 larger;\nlayout(location = 1) uniform vec4 box;\n"
            "layout(location = 2) uniform vec4 how;\nlayout(location = 3) uniform int style;\n"
            "float edge(vec2 p, float in_, float r)\n{\n"
            "    vec2 d = abs(p) - box.zw + in_ + r;\n    return length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - r;\n}\n"
            "float line(vec2 p, float in_, float r, float thick)\n{\n"
            "    return clamp(0.5 + thick * 0.5 - abs(edge(p, in_ + thick * 0.5, max(r - thick * 0.5, 0.0))), 0.0, 1.0);\n}\n"
            "vec4 sharp(vec2 q)\n{\n    vec2 b = floor(q + 0.5);\n"
            "    return texture(t, (b - 0.5 + clamp((q - b) * larger + 0.5, 0.0, 1.0)) / vec2(textureSize(t, 0)));\n}\n"
            "void main()\n{\n"
            "    float s = how.x, r = (style == 0 ? 14.0 : style == 1 ? 8.0 : 20.0) * s;\n"
            "    vec2 q = at * vec2(textureSize(t, 0)), p = q * larger - box.xy;\n"
            "    float d = edge(p, 0.0, r), in_ = clamp(0.5 - d, 0.0, 1.0), down = clamp((p.y + box.w) / (2.0 * box.w), 0.0, 1.0);\n"
            "    bool rim = d > -18.0 * s;\n"                /* the most of a box is further in: no line and no shadow there */
            "    vec4 seen = sharp(q), ink = vec4(0.0);\n    vec3 c = seen.rgb;\n"
            "    if (seen.a < 0.99) {\n        vec2 b = floor(q + 0.5), w = clamp((q - b) * larger + 0.5, 0.0, 1.0);\n        vec4 back = vec4(0.0);\n"
            "        for (int k = 0; k < 4; k++) {\n            ivec2 d = ivec2(k & 1, k >> 1);\n"
            "            vec4 n = texelFetch(t, clamp(ivec2(b) - 1 + d, ivec2(0), textureSize(t, 0) - 1), 0);\n"
            "            float part = (d.x == 0 ? 1.0 - w.x : w.x) * (d.y == 0 ? 1.0 - w.y : w.y);\n"
            "            if (n.a < 0.75)\n                ink += vec4(n.rgb, 1.0) * part;\n            else\n                back += vec4(n.rgb, 1.0) * part;\n        }\n"
            "        c = back.rgb / max(back.a, 0.0001);\n    }\n"
            "    if (rim)\n        c *= 1.0 - (1.0 - smoothstep(-11.0 * s, 11.0 * s, edge(p - vec2(0.0, 5.0 * s), 0.0, r))) * (style == 2 ? 0.35 : 0.45);\n"
            "    vec3 dark = vec3(0.0, 0.0, 0.04), tint = vec3(1.0);\n"
            "    if (style == 0) {\n"
            "        c = mix(c, mix(vec3(0.094, 0.125, 0.282), vec3(0.047, 0.059, 0.149), down) * how.y, in_ * 0.86);\n"
            "        if (rim)\n            c = mix(c, vec3(0.808, 0.855, 0.961) * how.y, line(p, 4.0 * s, 11.0 * s, 2.0 * s) * 0.95);\n"
            "    } else if (style == 1) {\n"
            "        c = mix(c, mix(vec3(0.071, 0.22, 0.212), vec3(0.031, 0.102, 0.133), down) * how.y, in_ * 0.88);\n"
            "        if (rim) {\n        vec3 gold = mix(vec3(0.973, 0.863, 0.557), vec3(0.745, 0.549, 0.243), down) * how.y;\n"
            "        c = mix(c, gold, max(line(p, 0.0, r, 2.5 * s), line(p, 7.0 * s, 4.0 * s, max(s, 1.0)) * 0.65));\n"
            "        vec2 corner = abs(abs(p) - box.zw + 8.0 * s);\n        float far = (corner.x + corner.y) * 0.7071;\n"
            "        c = mix(c, gold, clamp(0.5 + 6.4 * s - far, 0.0, 1.0));\n"
            "        c = mix(c, vec3(0.078, 0.29, 0.259) * how.y, clamp(0.5 + 2.8 * s - far, 0.0, 1.0));\n        }\n"
            "        dark = vec3(0.008, 0.055, 0.063);\n        tint = vec3(1.0, 0.98, 0.91);\n"
            "    } else {\n"
            "        c = mix(c, mix(texture(soft_, at).rgb, vec3(0.039, 0.055, 0.102) * how.y, 0.62), in_);\n"
            "        if (rim)\n            c = mix(c, vec3(how.y), line(p, 0.0, r, 1.5 * s) * 0.38);\n        dark = vec3(0.0);\n    }\n"
            "    c = mix(c, dark, clamp(2.0 - 2.0 * sharp(q - vec2(2.0, 3.0) * s / larger).a, 0.0, 1.0) * in_ * 0.85);\n"
            "    vec3 pen = ink.rgb / max(ink.a, 0.0001);\n"
            "    pen = pen.g < 0.5 * min(pen.r, pen.b) ? pen.r * vec3(1.0, 0.82, 0.38) : pen * tint;\n"     /* the marked answer's magenta */
            "    o = vec4(mix(c, pen, ink.a), 1.0);\n}\n";
        static const struct { GLuint *to; const char *fs; } own[] = { { &enlarge, fs }, { &even, even_fs }, { &soften, soften_fs }, { &dress, dress_fs } };
        GLuint stage = compile(GL_VERTEX_SHADER, vs, strlen(vs), "finishing", 0);
        for (k = 0; k < 4; k++) {
            GLint ok = 0;
            GLuint m = glCreateProgram();
            glAttachShader(m, stage);
            glAttachShader(m, compile(GL_FRAGMENT_SHADER, own[k].fs, strlen(own[k].fs), "finishing", k + 1));
            glLinkProgram(m);
            glGetProgramiv(m, GL_LINK_STATUS, &ok);
            if (ok)
                *own[k].to = m;
            else
                fprintf(stderr, "rr: gl: finishing program %d could not be linked\n", k);
        }
        smooth_sampler = sampler_make(GL_CLAMP_TO_EDGE, 0);
        glSamplerParameteri(smooth_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(smooth_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    texture_make(&none_colour, RR_BGRA8, 1, 1, 0, 1);
    texture_make(&none_index, RR_R8U, 1, 1, 0, 1);
    texture_make(&none_array, RR_BGRA8, 1, 1, RR_TEX_ARRAY, 1);
    /* Each takes the Switch some 0.1 s and more: here those that this game draws nearly everything with, the others when they are first drawn */
    for (k = 0; k < (int)sizeof at_once; k++)
        if (!program_of(at_once[k], 0)) {
            rr_close();
            return 0;
        }
    for (k = 0; k <= RR_PROGRAMS; k++) {
        const char *vs = k < RR_PROGRAMS ? sources_many[k].vs : k_layer_vs_many, *fs = k < RR_PROGRAMS ? sources_many[k].fs : k_layer_fs_many;
        if (vs) {
            GLint ok = 0;
            GLuint m = glCreateProgram();
            GLuint stage = k == TILES_SOLID && many_vs ? many_vs : compile(GL_VERTEX_SHADER, vs, strlen(vs), "vertex stage, many", k);
            if (k == TILES)
                many_vs = stage;        /* the solid tiles' too */
            glAttachShader(m, stage);
            glAttachShader(m, compile(GL_FRAGMENT_SHADER, fs, strlen(fs), "fragment stage, many", k));
            glLinkProgram(m);
            glGetProgramiv(m, GL_LINK_STATUS, &ok);
            if (ok)
                *(k < RR_PROGRAMS ? &many_program[k] : &layer_program) = m;    /* else its draws stay one by one */
            else
                fprintf(stderr, "rr: gl: program %d for many draws could not be linked\n", k);
        }
    }
    fprintf(stderr, "rr: gl: open after %llu ms\n", (unsigned long long)((host_ticks_ns() - began) / 1000000));
    rr_gl_leave();                      /* the render thread takes it */
    return 1;
}

void rr_close(void)
{
    if (display == EGL_NO_DISPLAY)
        return;
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (context != EGL_NO_CONTEXT)
        eglDestroyContext(display, context);        /* and everything made in it */
    if (surface != EGL_NO_SURFACE)
        eglDestroySurface(display, surface);
    eglTerminate(display);
    display = EGL_NO_DISPLAY;
    context = EGL_NO_CONTEXT;
    surface = EGL_NO_SURFACE;
}

void rr_window(void) {}                 /* this window never goes */
const char *rr_name(void) { return "gl"; }
int rr_samples(void) { return window_samples ? window_samples : 1; }
int rr_samples_at_most(int n)
{
    int c = 16;
    while (c > 1 && (c > n || c > samples_most))
        c /= 2;
    return c;
}
int rr_depth_float(void) { return 1; }
int rr_depth_own(void) { return 1; }
const char *rr_shader_ext(void) { return "glsl"; }
const char *rr_shader_ext_source(void) { return NULL; }

/* nshvc_display_filter() for settings.c (build-switch.sh, print.patch): this renderer has text box styles in the place of the filters */
void text_box_style(int style);
void text_box_style(int style) { box_asked = style; }
