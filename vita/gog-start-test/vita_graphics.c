#include "vita_graphics.h"
#if VITA_GOG_RACE_PLAY
#include "font_pages.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "text_entry.h"
#endif
#if VITA_GOG_RACE_PLAY
#include "gpu_timing.h"
#include "invisible_draw.h"
#include "render_thread.h"
#endif
#include "win32_window.h"
#if VITA_GOG_RACE_PLAY
#include "race_drive.h"
#include <malloc.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <string.h>
#endif
#if VITA_GOG_TRACK_CACHE
#include "track_cache.h"
#include <math.h>
#endif

#include <inttypes.h>
#include <stddef.h>
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <string.h>
#include <stdlib.h>
#include <vitaGL.h>
#if VITA_GOG_MESH_STATIC_CACHE || VITA_GOG_LIVE_INDEX_CACHE || VITA_GOG_TRACK_CACHE
#include <psp2/kernel/processmgr.h>
#include <string.h>
#endif

_Static_assert(sizeof(VitaGraphicsVertex) == 32, "D3D transformed and lit vertex layout");

static GLuint compile_shader(FILE *log, GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    if (shader == 0) {
        fputs("error=create_graphics_shader\n", log);
        return 0;
    }
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled != GL_TRUE) {
        char message[384] = {0};
        glGetShaderInfoLog(shader, sizeof(message), NULL, message);
        fprintf(log, "error=compile_graphics_shader type=0x%x detail=%s\n", (unsigned)type, message);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

// Point 11 (09.38): one small fragment program per draw state instead of one program for every draw. The former
// program decided blend mode, alpha test and the Vita view distance per pixel with branches and discard; with it the
// GPU needed ≈ 42 ms per race frame on Boonta, with a program without branches 5 ms (09.37). Each variant computes the
// same expressions as the former program for its state; variants are compiled on first use. Uniforms are kept in a
// shadow copy and sent to a variant when they changed since it last drew. Marker shader-uber keeps the former program.
enum {
    CU_INVERSE_EXTENT, CU_SCREEN_OFFSET, CU_TEXTURE_BLEND, CU_ALPHA_FUNCTION, CU_ALPHA_REFERENCE,
    CU_TRACK_WORLD, CU_TRACK_ROWS, CU_TRACK_PROJECTION, CU_WORLD_FAR, CU_WORLD_UV_BIAS, CU_FOG_RANGE, CU_FOG_COLOR, CU_COUNT
};
static const char *const color_uniform_names[CU_COUNT] = {
    "uInverseExtent", "uScreenOffset", "uTextureBlend", "uAlphaFunction", "uAlphaReference",
    "uTrackWorld", "uTrackRows", "uTrackProjection", "uWorldFar", "uWorldUvBias", "uFogRange", "uFogColor"
};
static const unsigned char color_uniform_sizes[CU_COUNT] = {2, 2, 1, 1, 1, 1, 12, 4, 1, 2, 2, 3};
static struct {
    float value[CU_COUNT][12];
    uint32_t version[CU_COUNT];
    uint32_t clock;
} color_uniforms = {.version = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}, .clock = 1};

typedef struct {
    GLuint program;
    GLint location[CU_COUNT];
    uint32_t sent[CU_COUNT];
    bool failed;
} ColorVariant;
enum { BLEND_NONE, BLEND_REPLACE, BLEND_TEXTURE_ALPHA, BLEND_DECAL, BLEND_ADD, BLEND_MODULATE, BLEND_INTENSITY, BLEND_CLASSES };
enum { ALPHA_CLASSES = 8 };  // 0: no test (functions 0, 8 and above), 1-7: the D3D compare that discards
static ColorVariant color_variants[BLEND_CLASSES][ALPHA_CLASSES][2][2], uber_variant;  // ... [view distance][fog]
// color_vertex_source_shader (11.43): the same shader compiled from its source. vitaGL takes the bindings of a fragment shader that it
// compiles from the vertex shader of the program, and a vertex shader from the memory card has none. 0 until something is compiled.
static GLuint color_vertex_shader, color_vertex_source_shader, bound_color_program;
static unsigned draw_blend, draw_alpha_function;
static bool draw_fog;
static bool shader_uber;
// Marker shader-photo-pairs: race photo 95NN uses the variants, the following frame 96NN the former program, so one
// run compares both on nearly the same picture (set by the render thread at the capture of 95NN, cleared at 96NN).
static bool shader_photo_pairs, shader_uber_frame;
static FILE *shader_log;
static const char *color_vertex_source;
static unsigned shader_variants_built, shader_variants_failed, shader_switches;
static uint64_t shader_compile_us;

static void set_color_uniform(unsigned slot, const float *values)
{
    const size_t bytes = color_uniform_sizes[slot] * sizeof(float);
    if (!memcmp(color_uniforms.value[slot], values, bytes)) return;
    memcpy(color_uniforms.value[slot], values, bytes);
    color_uniforms.version[slot] = ++color_uniforms.clock;
}

static void set_color_uniform1(unsigned slot, float value)
{
    set_color_uniform(slot, &value);
}

static void set_color_uniform2(unsigned slot, float x, float y)
{
    const float values[] = {x, y};
    set_color_uniform(slot, values);
}

static void upload_color_uniform(unsigned slot, GLint location)
{
    const float *v = color_uniforms.value[slot];
    switch (slot) {
    case CU_TEXTURE_BLEND: case CU_ALPHA_FUNCTION: case CU_TRACK_WORLD: glUniform1i(location, (GLint)v[0]); break;
    case CU_ALPHA_REFERENCE: case CU_WORLD_FAR: glUniform1f(location, v[0]); break;
    case CU_TRACK_ROWS: glUniform4fv(location, 3, v); break;
    case CU_FOG_COLOR: glUniform3f(location, v[0], v[1], v[2]); break;
    case CU_TRACK_PROJECTION: glUniform4f(location, v[0], v[1], v[2], v[3]); break;
    default: glUniform2f(location, v[0], v[1]); break;
    }
}

static bool link_color_variant(ColorVariant *variant, GLuint vertex, GLuint fragment, FILE *log)
{
    GLuint program = glCreateProgram();
    if (!program) return false;
    glAttachShader(program, vertex);
    glAttachShader(program, fragment);
    glBindAttribLocation(program, 0, "aPosition");
    glBindAttribLocation(program, 1, "aDiffuse");
    glBindAttribLocation(program, 2, "aTexcoord");
    glLinkProgram(program);
    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        char message[384] = {0};
        glGetProgramInfoLog(program, sizeof(message), NULL, message);
        if (log) fprintf(log, "error=link_graphics_program detail=%s\n", message);
        glDeleteProgram(program);
        return false;
    }
    variant->program = program;
    for (unsigned i = 0; i < CU_COUNT; ++i) {
        variant->location[i] = glGetUniformLocation(program, color_uniform_names[i]);
        variant->sent[i] = 0;
    }
    const GLint texture = glGetUniformLocation(program, "uTexture");
    glUseProgram(program);
    bound_color_program = program;
    if (texture != -1) glUniform1i(texture, 0);
    return true;
}

#if VITA_GOG_RACE_PLAY
// 17. Dezember (Punkt 45): compiled variants are kept on the memory card. vitaShaRK needs 135-177 ms per variant
// (Slim 10.76, Bumpy's Breakers: three of them right after the start, a 518 ms hang); a stored binary skips the
// compiler. vitaGL translates GLSL at glLinkProgram in shader pairs, and a fragment shader linked to an already
// compiled vertex shader takes that shader's semantic bindings (glsl_translator_set_process), so a binary stays valid
// as long as both sources are unchanged: the file name hashes them. Raise SHADER_CACHE_FORMAT when vitaGL changes.
#define SHADER_CACHE_DIRECTORY "ux0:/data/SW_RACER/shader-cache"
enum { SHADER_CACHE_MAGIC = 0x43535753, SHADER_CACHE_FORMAT = 1, SHADER_CACHE_BYTES = 16 * 1024 };
typedef struct {
    uint32_t magic, format, length, checksum;
    uint64_t hash;
} ShaderCacheHeader;
static unsigned shader_cache_loaded, shader_cache_stored, shader_cache_rejected;
static uint8_t shader_cache_buffer[SHADER_CACHE_BYTES];

static uint64_t shader_cache_mix(uint64_t hash, const void *data, size_t bytes)
{
    const uint8_t *byte = data;
    for (size_t i = 0; i < bytes; ++i) hash = (hash ^ byte[i]) * 0x100000001b3ull;
    return hash;
}

static uint64_t shader_cache_hash(const char *vertex_source, const char *fragment_source)
{
    uint64_t hash = shader_cache_mix(0xcbf29ce484222325ull, &(uint32_t){SHADER_CACHE_FORMAT}, sizeof(uint32_t));
    hash = shader_cache_mix(hash, vertex_source, strlen(vertex_source) + 1);
    return shader_cache_mix(hash, fragment_source, strlen(fragment_source) + 1);
}

// kind: f a variant (fragment only), v and p the vertex and fragment shader of a whole program (ShaderPair).
static const char *shader_cache_path(char path[96], char kind, uint64_t hash)
{
    snprintf(path, 96, SHADER_CACHE_DIRECTORY "/%c-%016" PRIx64 ".bin", kind, hash);
    return path;
}

// A shader from the stored binary, or 0 when there is none or it does not fit this source.
static GLuint load_cached_shader(const char *path, uint64_t hash, GLenum type)
{
    const SceUID file = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (file < 0) return 0;
    const int bytes = sceIoRead(file, shader_cache_buffer, sizeof(shader_cache_buffer));
    sceIoClose(file);
    ShaderCacheHeader header;
    if (bytes < (int)sizeof(header)) return 0;
    memcpy(&header, shader_cache_buffer, sizeof(header));
    const uint8_t *binary = shader_cache_buffer + sizeof(header);
    if (header.magic != SHADER_CACHE_MAGIC || header.format != SHADER_CACHE_FORMAT || header.hash != hash
        || header.length == 0 || header.length != (uint32_t)bytes - sizeof(header)
        || header.checksum != (uint32_t)shader_cache_mix(0xcbf29ce484222325ull, binary, header.length)) {
        ++shader_cache_rejected;
        sceIoRemove(path);
        return 0;
    }
    const GLuint shader = glCreateShader(type);
    if (shader) glShaderBinary(1, &shader, 0, binary, (GLsizei)header.length);
    return shader;
}

static void store_cached_shader(const char *path, uint64_t hash, GLuint shader)
{
    static bool directory;
    if (!directory) {
        sceIoMkdir(SHADER_CACHE_DIRECTORY, 0777);
        directory = true;
    }
    // vglGetShaderBinary writes without a size check: the size first (with no buffer vitaGL serialises into a copy it
    // keeps, a few KB once per variant and source change), then the binary itself.
    GLsizei length = 0;
    vglGetShaderBinary(shader, 0, &length, NULL);
    ShaderCacheHeader header = {SHADER_CACHE_MAGIC, SHADER_CACHE_FORMAT, 0, 0, hash};
    if (length <= 0 || (size_t)length > sizeof(shader_cache_buffer) - sizeof(header)) return;
    uint8_t *binary = shader_cache_buffer + sizeof(header);
    vglGetShaderBinary(shader, length, &length, binary);
    header.length = (uint32_t)length;
    header.checksum = (uint32_t)shader_cache_mix(0xcbf29ce484222325ull, binary, header.length);
    memcpy(shader_cache_buffer, &header, sizeof(header));
    char temporary[112];
    snprintf(temporary, sizeof(temporary), "%s.neu", path);
    const SceUID file = sceIoOpen(temporary, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file < 0) return;
    const int total = (int)(sizeof(header) + header.length);
    const int written = sceIoWrite(file, shader_cache_buffer, total);
    sceIoClose(file);
    if (written != total) {
        sceIoRemove(temporary);
        return;
    }
    sceIoRemove(path);
    if (sceIoRename(temporary, path) >= 0) ++shader_cache_stored;
}
#endif

// 11.43: both shaders of a program. Until 11.42 the color program and the depth reader were compiled at every start (four shaders of
// about 0.15 s and more); now they come from the memory card like the variants. Marker shader-pairs-compile: compiled as until 11.42.
typedef struct {
    GLuint vertex, fragment;
    uint64_t hash;
    bool cached;
} ShaderPair;
static bool shader_pairs_cached;

static bool open_shader_pair(ShaderPair *pair, const char *vertex_source, const char *fragment_source, bool from_card, FILE *log)
{
    *pair = (ShaderPair){0};
#if VITA_GOG_RACE_PLAY
    char path[96];
    pair->hash = shader_cache_hash(vertex_source, fragment_source);
    if (from_card) {
        pair->vertex = load_cached_shader(shader_cache_path(path, 'v', pair->hash), pair->hash, GL_VERTEX_SHADER);
        if (pair->vertex) pair->fragment = load_cached_shader(shader_cache_path(path, 'p', pair->hash), pair->hash, GL_FRAGMENT_SHADER);
        pair->cached = pair->vertex && pair->fragment;
        if (pair->cached) return true;
        if (pair->vertex) glDeleteShader(pair->vertex);
        pair->vertex = 0;
    }
#else
    (void)from_card;
#endif
    pair->vertex = compile_shader(log, GL_VERTEX_SHADER, vertex_source);
    pair->fragment = compile_shader(log, GL_FRAGMENT_SHADER, fragment_source);
    return pair->vertex && pair->fragment;
}

// After the link: vitaGL compiles there.
static void keep_shader_pair(const ShaderPair *pair)
{
#if VITA_GOG_RACE_PLAY
    char path[96];
    if (pair->cached) return;
    store_cached_shader(shader_cache_path(path, 'v', pair->hash), pair->hash, pair->vertex);
    store_cached_shader(shader_cache_path(path, 'p', pair->hash), pair->hash, pair->fragment);
#else
    (void)pair;
#endif
}

#if VITA_GOG_RACE_PLAY
static void forget_shader_pair(uint64_t hash)
{
    char path[96];
    sceIoRemove(shader_cache_path(path, 'v', hash));
    sceIoRemove(shader_cache_path(path, 'p', hash));
    ++shader_cache_rejected;
}
#endif

static unsigned blend_class(unsigned blend)
{
    switch (blend) {
    case 0: return BLEND_NONE;
    case 1: case 7: return BLEND_REPLACE;
    case 2: return BLEND_TEXTURE_ALPHA;
    case 3: return BLEND_DECAL;
    case 8: return BLEND_ADD;
    case 9: return BLEND_INTENSITY;  // port-internal (11.00, Punkt 55): the texture's brightness is its coverage
    default: return BLEND_MODULATE;
    }
}

static bool build_color_variant(ColorVariant *variant, unsigned blend, unsigned alpha, bool far, bool fog)
{
    static const char *const blend_code[BLEND_CLASSES] = {
        "  vec4 color = vDiffuse;\n",
        "  vec4 color = texture2D(uTexture, vTexcoord);\n",
        "  vec4 texel = texture2D(uTexture, vTexcoord);\n"
        "  vec4 color = vec4(texel.rgb * vDiffuse.rgb, texel.a);\n",
        "  vec4 texel = texture2D(uTexture, vTexcoord);\n"
        "  vec4 color = vec4(mix(vDiffuse.rgb, texel.rgb, texel.a), vDiffuse.a);\n",
        "  vec4 texel = texture2D(uTexture, vTexcoord);\n"
        "  vec4 color = vec4(texel.rgb + vDiffuse.rgb, vDiffuse.a);\n",
        "  vec4 texel = texture2D(uTexture, vTexcoord);\n"
        "  vec4 color = texel * vDiffuse;\n",
        "  vec4 texel = texture2D(uTexture, vTexcoord);\n"
        "  vec4 color = vec4(vDiffuse.rgb, dot(texel.rgb, vec3(0.299, 0.587, 0.114)) * vDiffuse.a);\n",
    };
    static const char *const alpha_discard[ALPHA_CLASSES] = {
        "", "true", "a >= r", "a != r", "a > r", "a <= r", "a == r", "a < r"
    };
    char alpha_code[160] = "";
    if (alpha) {
        snprintf(alpha_code, sizeof(alpha_code), "  float a = floor(color.a * 255.0 + 0.5);\n"
            "  float r = uAlphaReference;\n  if (%s) discard;\n", alpha_discard[alpha]);
    }
    char source[1536];
    snprintf(source, sizeof(source),
        "precision mediump float;\n"
        "varying vec4 vDiffuse;\n"
        "varying vec2 vTexcoord;\n"
        "%s%s%s%s%s"
        "void main() {\n"
        "%s%s%s%s"
        "  gl_FragColor = color;\n"
        "}\n",
        blend != BLEND_NONE ? "uniform sampler2D uTexture;\n" : "",
        alpha ? "uniform float uAlphaReference;\n" : "",
        far || fog ? "varying highp float vWorldDepth;\n" : "",
        far ? "uniform highp float uWorldFar;\n" : "",
        fog ? "uniform highp vec2 uFogRange;\nuniform vec3 uFogColor;\n" : "",
        far ? "  if (vWorldDepth > uWorldFar) discard;\n" : "",
        blend_code[blend], alpha_code,
        fog ? "  color.rgb = mix(color.rgb, uFogColor, clamp((vWorldDepth - uFogRange.x) * uFogRange.y, 0.0, 1.0));\n" : "");
    const uint64_t began = sceKernelGetProcessTimeWide();
    bool okay = false, cached = false;
#if VITA_GOG_RACE_PLAY
    const uint64_t hash = shader_cache_hash(color_vertex_source, source);
    char path[96];
    shader_cache_path(path, 'f', hash);
    const GLuint stored = load_cached_shader(path, hash, GL_FRAGMENT_SHADER);
    if (stored) {
        okay = cached = link_color_variant(variant, color_vertex_shader, stored, shader_log);
        glDeleteShader(stored);
        if (okay) {
            ++shader_cache_loaded;
        } else {
            ++shader_cache_rejected;
            sceIoRemove(path);
        }
    }
#endif
    if (!okay) {
        if (!color_vertex_source_shader)
            color_vertex_source_shader = compile_shader(shader_log, GL_VERTEX_SHADER, color_vertex_source);
        const GLuint fragment = color_vertex_source_shader ? compile_shader(shader_log, GL_FRAGMENT_SHADER, source) : 0;
        okay = fragment && link_color_variant(variant, color_vertex_source_shader, fragment, shader_log);
#if VITA_GOG_RACE_PLAY
        if (okay) store_cached_shader(path, hash, fragment);
#endif
        if (fragment) glDeleteShader(fragment);
    }
    const uint64_t elapsed = sceKernelGetProcessTimeWide() - began;
    shader_compile_us += elapsed;
    variant->failed = !okay;
    okay ? ++shader_variants_built : ++shader_variants_failed;
    if (shader_log) fprintf(shader_log, "graphics_variant blend=%u alpha=%u far=%u fog=%u ok=%u us=%" PRIu64 " cached=%u\n",
        blend, alpha, far, fog, okay, elapsed, cached);
    return okay;
}

// Called right before every draw with the colour program: the variant follows the blend mode and alpha test of the
// last bind_color_uniforms, the view distance uniforms (the former program discarded beyond uWorldFar only in the world
// modes; elsewhere uWorldFar is 0) and the fog of the draw state. vWorldDepth is the view depth.
static void prepare_color_draw(void)
{
    ColorVariant *variant = &uber_variant;
    if (!shader_uber && !shader_uber_frame) {
        const unsigned alpha = draw_alpha_function >= 1 && draw_alpha_function <= 7 ? draw_alpha_function : 0;
        const bool far = color_uniforms.value[CU_TRACK_WORLD][0] >= 2.0f && color_uniforms.value[CU_WORLD_FAR][0] > 0.0f;
        ColorVariant *candidate = &color_variants[blend_class(draw_blend)][alpha][far][draw_fog];
        if (candidate->program
            || (!candidate->failed && build_color_variant(candidate, blend_class(draw_blend), alpha, far, draw_fog)))
            variant = candidate;
    }
    if (bound_color_program != variant->program) {
        glUseProgram(variant->program);
        bound_color_program = variant->program;
        ++shader_switches;
    }
    for (unsigned i = 0; i < CU_COUNT; ++i) {
        if (variant->sent[i] == color_uniforms.version[i]) continue;
        if (variant->location[i] != -1) upload_color_uniform(i, variant->location[i]);
        variant->sent[i] = color_uniforms.version[i];
    }
}

static ShaderPair color_pair;

#if VITA_GOG_RACE_PLAY
// The stored pair links but does not draw the test picture: away with it and with everything linked to it.
static void drop_color_pair(FILE *log)
{
    fputs("graphics_color_pair=rejected\n", log);
    glUseProgram(0);
    bound_color_program = 0;
    forget_shader_pair(color_pair.hash);
    ColorVariant *const variants = &color_variants[0][0][0][0];
    for (unsigned i = 0; i < sizeof(color_variants) / sizeof(*variants); ++i)
        if (variants[i].program) glDeleteProgram(variants[i].program);
    memset(color_variants, 0, sizeof(color_variants));
    if (uber_variant.program) glDeleteProgram(uber_variant.program);
    uber_variant = (ColorVariant){0};
    if (color_vertex_shader) glDeleteShader(color_vertex_shader);
    if (color_vertex_source_shader && color_vertex_source_shader != color_vertex_shader) glDeleteShader(color_vertex_source_shader);
    color_vertex_shader = color_vertex_source_shader = 0;
    shader_variants_built = shader_variants_failed = 0;
}
#endif

static bool build_color_program(VitaGraphics *graphics, FILE *log, bool from_card)
{
    shader_log = log;
    const uint64_t pair_began = sceKernelGetProcessTimeWide();
#if VITA_GOG_RACE_PLAY
    shader_uber = sceIoRemove("ux0:/data/SW_RACER/shader-uber.txt") >= 0;
    shader_photo_pairs = sceIoRemove("ux0:/data/SW_RACER/shader-photo-pairs.txt") >= 0;
    fprintf(log, "graphics_shader_mode=%s photo_pairs=%u\n", shader_uber ? "uber" : "variants", shader_photo_pairs);
#endif
    static const char vertex_source[] =
        "attribute vec4 aPosition;\n"
        "attribute vec4 aDiffuse;\n"
        "attribute vec2 aTexcoord;\n"
        "uniform vec2 uInverseExtent;\n"
        "uniform vec2 uScreenOffset;\n"
#if VITA_GOG_TRACK_CACHE || VITA_GOG_RACE_PLAY
        "uniform int uTrackWorld;\n"
        "uniform vec4 uTrackRows[3];\n"
        "uniform vec4 uTrackProjection;\n"
#endif
        "varying vec4 vDiffuse;\n"
        "varying vec2 vTexcoord;\n"
#if VITA_GOG_RACE_PLAY
        "varying highp float vWorldDepth;\n"
        "uniform vec2 uWorldUvBias;\n"
#endif
        "void main() {\n"
        "  vec4 screenPosition = aPosition;\n"
#if VITA_GOG_RACE_PLAY
        "  vWorldDepth = 0.0;\n"
        "  if (uTrackWorld >= 2) {\n"
        "    vec4 world = vec4(aPosition.xyz, 1.0);\n"
        "    vec3 p = vec3(dot(uTrackRows[0], world), dot(uTrackRows[1], world), dot(uTrackRows[2], world));\n"
        "    vec2 center = 2.0 * (uTrackProjection.yz + uScreenOffset) * uInverseExtent - 1.0;\n"
        "    vec2 local = 2.0 * uTrackProjection.x * uInverseExtent * vec2(p.x, p.z);\n"
        "    gl_Position = vec4(local + vec2(center.x, -center.y) * p.y, p.y - 2.0 * uTrackProjection.w, p.y);\n"
        "    if (uTrackWorld == 3 && p.y > 0.0) {\n"
        "      float unit = exp2(floor(log2(p.y)));\n"
        "      float estimate = (1.5 - 0.5 * p.y / unit) / unit;\n"
        "      float w = (2.0 - p.y * estimate) * estimate;\n"
        "      gl_Position.z = p.y * (1.0 - 2.0 * w * uTrackProjection.w);\n"
        "    }\n"
        "    vWorldDepth = p.y;\n"
        "    vDiffuse = aDiffuse.bgra;\n"
        "    vTexcoord = aTexcoord + uWorldUvBias;\n"
        "    return;\n"
        "  }\n"
#endif
#if VITA_GOG_TRACK_CACHE || VITA_GOG_RACE_PLAY
        "  if (uTrackWorld != 0 && aPosition.w < 0.0) {\n"
        "    vec4 world = vec4(aPosition.xyz, 1.0);\n"
        "    vec3 p = vec3(dot(uTrackRows[0], world), dot(uTrackRows[1], world), dot(uTrackRows[2], world));\n"
        "    float unit = exp2(floor(log2(p.y)));\n"
        "    float estimate = (1.5 - 0.5 * p.y / unit) / unit;\n"
        "    float w = (2.0 - p.y * estimate) * estimate;\n"
        "    vec2 screen = vec2(p.x, -p.z) * (uTrackProjection.x / p.y) + uTrackProjection.yz;\n"
        "    screenPosition = vec4(screen, 1.0 - w * uTrackProjection.w, w);\n"
        "  }\n"
#endif
        "  float clipW = 1.0 / screenPosition.w;\n"
        "  vec2 screen = (screenPosition.xy + uScreenOffset) * uInverseExtent;\n"
        "  gl_Position = vec4((2.0 * screen.x - 1.0) * clipW,\n"
        "                     (1.0 - 2.0 * screen.y) * clipW,\n"
        "                     (2.0 * screenPosition.z - 1.0) * clipW, clipW);\n"
#if VITA_GOG_RACE_PLAY
        "  vWorldDepth = clipW;\n"
#endif
        "  vDiffuse = aDiffuse.bgra;\n"
        "  vTexcoord = aTexcoord;\n"
        "}\n";
    static const char fragment_source[] =
        "precision mediump float;\n"
        "varying vec4 vDiffuse;\n"
        "varying vec2 vTexcoord;\n"
        "uniform int uTextureBlend;\n"
        "uniform int uAlphaFunction;\n"
        "uniform float uAlphaReference;\n"
        "uniform sampler2D uTexture;\n"
#if VITA_GOG_RACE_PLAY
        "uniform highp float uWorldFar;\n"
        "varying highp float vWorldDepth;\n"
        "uniform highp vec2 uFogRange;\n"
        "uniform vec3 uFogColor;\n"
#endif
        "void main() {\n"
#if VITA_GOG_RACE_PLAY
        "  if (uWorldFar > 0.0 && vWorldDepth > uWorldFar) discard;\n"
#endif
        "  vec4 color = vDiffuse;\n"
        "  if (uTextureBlend != 0) {\n"
        "    vec4 texel = texture2D(uTexture, vTexcoord);\n"
        "    if (uTextureBlend == 1 || uTextureBlend == 7) color = texel;\n"
        "    else if (uTextureBlend == 2) color = vec4(texel.rgb * vDiffuse.rgb, texel.a);\n"
        "    else if (uTextureBlend == 3) color = vec4(mix(vDiffuse.rgb, texel.rgb, texel.a), vDiffuse.a);\n"
        "    else if (uTextureBlend == 8) color = vec4(texel.rgb + vDiffuse.rgb, vDiffuse.a);\n"
        "    else if (uTextureBlend == 9) color = vec4(vDiffuse.rgb, dot(texel.rgb, vec3(0.299, 0.587, 0.114)) * vDiffuse.a);\n"
        "    else color = texel * vDiffuse;\n"
        "  }\n"
        "  float a = floor(color.a * 255.0 + 0.5);\n"
        "  float r = uAlphaReference;\n"
        "  if (uAlphaFunction == 1 || (uAlphaFunction == 2 && a >= r)\n"
        "      || (uAlphaFunction == 3 && a != r) || (uAlphaFunction == 4 && a > r)\n"
        "      || (uAlphaFunction == 5 && a <= r) || (uAlphaFunction == 6 && a == r)\n"
        "      || (uAlphaFunction == 7 && a < r)) discard;\n"
#if VITA_GOG_RACE_PLAY
        "  color.rgb = mix(color.rgb, uFogColor, clamp((vWorldDepth - uFogRange.x) * uFogRange.y, 0.0, 1.0));\n"
#endif
        "  gl_FragColor = color;\n"
        "}\n";
    color_vertex_source = vertex_source;
    const bool opened = open_shader_pair(&color_pair, vertex_source, fragment_source, from_card, log);
    color_vertex_shader = color_pair.vertex;
    color_vertex_source_shader = color_pair.cached ? 0 : color_pair.vertex;
    const bool linked = opened && link_color_variant(&uber_variant, color_pair.vertex, color_pair.fragment, log);
    if (linked) keep_shader_pair(&color_pair);
    if (color_pair.fragment) glDeleteShader(color_pair.fragment);
    fprintf(log, "graphics_color_pair linked=%u cached=%u us=%" PRIu64 "\n", linked, color_pair.cached,
        sceKernelGetProcessTimeWide() - pair_began);
    if (!linked) return false;
    const GLint *where = uber_variant.location;
    if (where[CU_INVERSE_EXTENT] < 0 || where[CU_SCREEN_OFFSET] < 0 || where[CU_TEXTURE_BLEND] < 0
        || where[CU_ALPHA_FUNCTION] < 0 || where[CU_ALPHA_REFERENCE] < 0) {
        fputs("error=link_graphics_program detail=uniforms\n", log);
        return false;
    }
#if VITA_GOG_TRACK_CACHE || VITA_GOG_RACE_PLAY
    if (where[CU_TRACK_WORLD] < 0 || where[CU_TRACK_ROWS] < 0 || where[CU_TRACK_PROJECTION] < 0) {
        fputs("error=track_cache_shader_uniforms\n", log);
        return false;
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (where[CU_WORLD_FAR] < 0 || where[CU_WORLD_UV_BIAS] < 0) {
        fputs("error=world_shader_uniforms\n", log);
        return false;
    }
#endif
    // The header keeps the former program's locations for code that only checks that the program exists.
    graphics->inverse_extent = where[CU_INVERSE_EXTENT];
    graphics->screen_offset = where[CU_SCREEN_OFFSET];
    graphics->texture_blend = where[CU_TEXTURE_BLEND];
    graphics->alpha_function = where[CU_ALPHA_FUNCTION];
    graphics->alpha_reference = where[CU_ALPHA_REFERENCE];
#if VITA_GOG_TRACK_CACHE || VITA_GOG_RACE_PLAY
    graphics->track_world = where[CU_TRACK_WORLD];
    graphics->track_rows = where[CU_TRACK_ROWS];
    graphics->track_projection = where[CU_TRACK_PROJECTION];
#endif
#if VITA_GOG_RACE_PLAY
    graphics->world_far = where[CU_WORLD_FAR];
    graphics->world_uv_bias = where[CU_WORLD_UV_BIAS];
#endif
    graphics->color_program = uber_variant.program;
#if VITA_GOG_RACE_PLAY
    // Punkt 45: the ten variants that 400 test and user logs used (10.76 and earlier, all courses, menus) are made
    // ready now, from the memory card or compiled once and stored, so no race waits for the compiler. 11.02: the two of the
    // soft ground dust (Punkt 55) as well.
    if (!shader_uber) {
        static const unsigned char known[][4] = {
            {BLEND_NONE, 0, 0, 0}, {BLEND_REPLACE, 0, 0, 0}, {BLEND_MODULATE, 6, 0, 0}, {BLEND_TEXTURE_ALPHA, 6, 0, 0},
            {BLEND_MODULATE, 0, 0, 0}, {BLEND_MODULATE, 0, 1, 0}, {BLEND_MODULATE, 6, 0, 1}, {BLEND_MODULATE, 0, 0, 1},
            {BLEND_MODULATE, 0, 1, 1}, {BLEND_TEXTURE_ALPHA, 6, 0, 1}, {BLEND_INTENSITY, 6, 0, 0}, {BLEND_INTENSITY, 6, 0, 1},
            {BLEND_MODULATE, 6, 1, 0}, {BLEND_MODULATE, 6, 1, 1},  // 12.03: fences and grids of the track
        };
        const uint64_t began = sceKernelGetProcessTimeWide();
        for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
            ColorVariant *variant = &color_variants[known[i][0]][known[i][1]][known[i][2]][known[i][3]];
            if (!variant->program && !variant->failed)
                build_color_variant(variant, known[i][0], known[i][1], known[i][2], known[i][3]);
        }
        glUseProgram(uber_variant.program);
        bound_color_program = uber_variant.program;
        fprintf(log, "graphics_variants_ready built=%u failed=%u loaded=%u stored=%u rejected=%u us=%" PRIu64 "\n",
            shader_variants_built, shader_variants_failed, shader_cache_loaded, shader_cache_stored,
            shader_cache_rejected, sceKernelGetProcessTimeWide() - began);
    }
#endif
    return true;
}

#if VITA_GOG_RACE_PLAY
static bool cache_graphics_state, incremental_raster_state;
static struct {
    VitaGraphicsState raster;
    unsigned width, height, blend, alpha_function, alpha_reference;
    GLuint program;
    bool raster_valid, uniform_valid;
    unsigned raster_calls, raster_hits, uniform_hits;
} draw_cache;

static void invalidate_draw_cache(void)
{
    draw_cache.raster_valid = draw_cache.uniform_valid = false;
    bound_color_program = 0;
}
#endif

static bool widescreen;
static unsigned wide_pixel_width = VITA_WIDE_TARGET_WIDTH, wide_pixel_height = VITA_WIDE_TARGET_HEIGHT;

void vita_graphics_set_widescreen(bool enabled, unsigned width, unsigned height)
{
    widescreen = enabled;
    if (width && height) {
        wide_pixel_width = width;
        wide_pixel_height = height;
    }
}

bool vita_graphics_widescreen(void)
{
    return widescreen;
}

static _Atomic bool side_strips_black;

void vita_graphics_side_strips(bool black)
{
    atomic_store_explicit(&side_strips_black, black, memory_order_relaxed);
}

bool vita_graphics_side_strips_black(void)
{
    return atomic_load_explicit(&side_strips_black, memory_order_relaxed);
}

static bool present_strips, present_strips_known;  // render thread only

void vita_graphics_present_strips(bool black)
{
    present_strips = black;
    present_strips_known = true;
}

float vita_graphics_wide_margin(void)
{
    return widescreen ? VITA_WIDE_OFFSET : 0.0f;
}

// Game coordinates (640 × 480) map onto the wide target with a uniform scale; every
// other extent (the screen itself, depth atlases) keeps its own pixel grid.
static void set_screen_extent(const VitaGraphics *graphics, unsigned width, unsigned height)
{
    (void)graphics;
    const bool wide = widescreen && width == 640 && height == 480;
    set_color_uniform2(CU_INVERSE_EXTENT, wide ? 1.0f / VITA_WIDE_VIRTUAL_WIDTH : 1.0f / width, 1.0f / height);
    set_color_uniform2(CU_SCREEN_OFFSET, wide ? VITA_WIDE_OFFSET : 0.0f, 0.0f);
}

// state supplies the fog; NULL: a draw without fog (screen images, checks).
static void bind_color_uniforms(const VitaGraphics *graphics, unsigned width, unsigned height,
    unsigned blend, unsigned alpha_function, unsigned alpha_reference, const VitaGraphicsState *state)
{
    // The shadow copy only marks values that changed; prepare_color_draw selects the variant and sends them.
    set_screen_extent(graphics, width, height);
    draw_blend = blend;
    draw_alpha_function = alpha_function;
    set_color_uniform1(CU_TEXTURE_BLEND, (float)blend);
    set_color_uniform1(CU_ALPHA_FUNCTION, (float)alpha_function);
    set_color_uniform1(CU_ALPHA_REFERENCE, (float)alpha_reference);
    draw_fog = state && state->fog_end > state->fog_start;
    if (draw_fog) {
        const uint32_t c = state->fog_color;
        const float color[] = {((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f};
        set_color_uniform2(CU_FOG_RANGE, state->fog_start, 1.0f / (state->fog_end - state->fog_start));
        set_color_uniform(CU_FOG_COLOR, color);
    } else {
        set_color_uniform2(CU_FOG_RANGE, 0.0f, 0.0f);  // only read by the former program
    }
}

static void bind_vertices(const VitaGraphics *graphics, const VitaGraphicsVertex *vertices,
    unsigned width, unsigned height, unsigned blend, unsigned alpha_function, unsigned alpha_reference,
    const VitaGraphicsState *state)
{
    bind_color_uniforms(graphics, width, height, blend, alpha_function, alpha_reference, state);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(*vertices), &vertices[0].x);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(*vertices), &vertices[0].diffuse);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(*vertices), &vertices[0].u);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
}

#if VITA_GOG_LIVE_INDEX_CACHE
enum { INDEX_SETS = 16, INDEX_WAYS = 4, INDEX_MAX = 2048 };

typedef struct {
    GLuint buffer;
    unsigned count;
    uint16_t indices[INDEX_MAX];
} IndexEntry;

typedef struct {
    unsigned draws, reused, stored, words, reused_words;
    uint64_t draw_us, upload_us;
} IndexFrame;

static IndexEntry index_entries[INDEX_SETS][INDEX_WAYS];
static IndexFrame index_frame;
static unsigned index_phase;
static bool index_driving, index_enabled, index_supported;

static bool verify_element_buffer(const VitaGraphics *graphics, FILE *log)
{
    const uint16_t indices[] = {0, 1, 2};
    const unsigned x = graphics->width / 2, y = graphics->height / 2;
    uint8_t reference[4] = {0}, retained[4] = {0};
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    prepare_color_draw();
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, indices);
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, reference);
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    glClear(GL_COLOR_BUFFER_BIT);
    prepare_color_draw();
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, 0);
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, retained);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &buffer);
    const GLenum error = glGetError();
    const bool passed = buffer && error == GL_NO_ERROR && reference[0] >= 240
        && !memcmp(reference, retained, sizeof(reference));
    fprintf(log, "live_index_verify=%s reference=%u,%u,%u,%u retained=%u,%u,%u,%u error=0x%x\n",
        passed ? "PASS" : "FAIL", reference[0], reference[1], reference[2], reference[3],
        retained[0], retained[1], retained[2], retained[3], error);
    return passed;
}

static GLuint retained_indices(const uint16_t *indices, unsigned count, bool *reused)
{
    if (count > INDEX_MAX) {
        return 0;
    }
    const uint32_t hash = (count * UINT32_C(0x9e3779b9)) ^ (indices[count / 3] * UINT32_C(0x85ebca6b))
        ^ (indices[count / 2] * UINT32_C(0xc2b2ae35)) ^ indices[count - 1];
    IndexEntry *empty = NULL;
    IndexEntry *set = index_entries[(hash ^ (hash >> 16)) % INDEX_SETS];
    const size_t bytes = count * sizeof(*indices);
    for (unsigned i = 0; i < INDEX_WAYS; ++i) {
        IndexEntry *entry = &set[i];
        if (entry->buffer && entry->count == count && !memcmp(entry->indices, indices, bytes)) {
            *reused = true;
            return entry->buffer;
        }
        if (!entry->buffer && !empty) {
            empty = entry;
        }
    }
    if (!empty) {
        return 0;
    }
    const uint64_t start = sceKernelGetProcessTimeWide();
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    if (buffer) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, bytes, indices, GL_STATIC_DRAW);
        if (glGetError() == GL_NO_ERROR) {
            empty->buffer = buffer;
            empty->count = count;
            memcpy(empty->indices, indices, bytes);
            ++index_frame.stored;
        } else {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
            glDeleteBuffers(1, &buffer);
        }
    }
    index_frame.upload_us += sceKernelGetProcessTimeWide() - start;
    return empty->buffer;
}

void vita_graphics_index_present(FILE *log, bool driving)
{
    if (index_driving) {
        fprintf(log, "live_index_frame enabled=%u draws=%u hits=%u uploads=%u words=%u hit_words=%u"
            " draw_us=%" PRIu64 " upload_us=%" PRIu64 "\n", index_enabled, index_frame.draws,
            index_frame.reused, index_frame.stored, index_frame.words, index_frame.reused_words,
            index_frame.draw_us, index_frame.upload_us);
    }
    memset(&index_frame, 0, sizeof(index_frame));
    index_driving = driving;
    index_enabled = index_supported && driving && (index_phase++ & 1);
}

void vita_graphics_index_close(void)
{
    for (unsigned i = 0; i < INDEX_SETS; ++i) {
        for (unsigned j = 0; j < INDEX_WAYS; ++j) {
            IndexEntry *entry = &index_entries[i][j];
            if (entry->buffer) {
                glDeleteBuffers(1, &entry->buffer);
                entry->buffer = 0;
            }
        }
    }
}
#endif

static bool verify_color_program(const VitaGraphics *graphics, FILE *log)
{
    const float width = (float)graphics->width, height = (float)graphics->height;
    const VitaGraphicsVertex triangle[] = {
        {.x = width * 0.15f, .y = height * 0.15f, .z = 0.5f, .reciprocal_w = 1.0f, .diffuse = 0xffff8000},
        {.x = width * 0.85f, .y = height * 0.15f, .z = 0.5f, .reciprocal_w = 1.0f, .diffuse = 0xffff8000},
        {.x = width * 0.50f, .y = height * 0.90f, .z = 0.5f, .reciprocal_w = 1.0f, .diffuse = 0xffff8000},
    };
    glViewport(0, 0, graphics->width, graphics->height);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glClearColor(0.03f, 0.08f, 0.18f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    bind_vertices(graphics, triangle, graphics->width, graphics->height, 0, 0, 0, NULL);
    prepare_color_draw();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    uint8_t center[4] = {0}, corner[4] = {0};
    glReadPixels(graphics->width / 2, graphics->height / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
    GLenum error = glGetError();
    fprintf(log, "gpu_triangle_center=%u,%u,%u,%u gpu_clear_corner=%u,%u,%u,%u gl_error=0x%x\n",
        (unsigned)center[0], (unsigned)center[1], (unsigned)center[2], (unsigned)center[3],
        (unsigned)corner[0], (unsigned)corner[1], (unsigned)corner[2], (unsigned)corner[3],
        (unsigned)error);
    bool valid = error == GL_NO_ERROR && center[0] >= 240 && center[1] >= 110 && center[1] <= 145
        && center[2] <= 10 && corner[0] <= 15 && corner[1] <= 30 && corner[2] >= 35 && corner[2] <= 60;
#if VITA_GOG_LIVE_INDEX_CACHE
    index_supported = valid && verify_element_buffer(graphics, log);
#endif
    if (valid) {
        glClearColor(0, 0, 0, 1);  // the test picture is not shown
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_FALSE);
        sceGxmDisplayQueueFinish();
    }
    return valid;
}

#if VITA_GOG_RACE_PLAY
// Match the CPU cache policy and size in both placements. Only the backing memory differs.
enum { STREAM_SLOT_BYTES = 1024 * 1024, STREAM_BYTES = 2 * STREAM_SLOT_BYTES };
static struct {
    SceUID id;
    unsigned char *memory;
    GLuint buffer;
    FILE *log;
    unsigned slot, cursor, draws, fallback;
    uint32_t fence[2];
    bool occupied[2], advance;
    uint64_t bytes, copy_us, wait_us;
} stream = {.id = -1};

static bool resident_vram, menu_sprite_cache;

enum { AUDIT_DRAWS = 2048, AUDIT_TEXTURES = 4096 };
typedef struct {
    uint32_t geometry, color, uv, indices, material, first[4];
    unsigned points, elements;
    uint32_t texture_hash;
    VitaGraphicsState state;
    bool retained;
} RenderAuditDraw;
static struct {
    RenderAuditDraw draws[AUDIT_DRAWS];
    uint32_t textures[AUDIT_TEXTURES];
    unsigned count;
} *render_audit;

static uint32_t audit_hash(uint32_t hash, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * UINT32_C(16777619);
    return hash;
}

static void audit_draw(const VitaGraphicsState *s, const VitaGraphicsVertex *vertices, unsigned points,
    const uint16_t *indices, unsigned elements, const uint32_t *colors, bool retained)
{
    const unsigned index = render_audit->count++;
    if (index >= AUDIT_DRAWS) return;
    const uint32_t seed = UINT32_C(2166136261);
    RenderAuditDraw *draw = &render_audit->draws[index];
    *draw = (RenderAuditDraw){.geometry = seed, .color = seed, .uv = seed, .points = points, .elements = elements, .retained = retained};
    if (points) memcpy(draw->first, vertices, sizeof(draw->first));
    for (unsigned i = 0; i < points; ++i) {
        const VitaGraphicsVertex *v = &vertices[i];
        draw->geometry = audit_hash(draw->geometry, v, offsetof(VitaGraphicsVertex, diffuse));
        draw->color = audit_hash(draw->color, colors ? &colors[i] : &v->diffuse, sizeof(v->diffuse));
        draw->uv = audit_hash(draw->uv, &v->u, 2 * sizeof(float));
    }
    if (indices) draw->indices = audit_hash(seed, indices, elements * sizeof(*indices));
    const unsigned texture = render_thread_texture_name(s->texture);
    draw->texture_hash = texture < AUDIT_TEXTURES ? render_audit->textures[texture] : UINT32_MAX;
    draw->state = *s;
    const unsigned material[] = {draw->texture_hash, s->depth_func, s->alpha_func, s->alpha_ref, s->cull, s->src_blend, s->dst_blend, s->texture_blend,
        s->address_u, s->address_v, s->min_filter, s->mag_filter, s->depth_test, s->depth_write, s->blend};
    draw->material = audit_hash(seed, material, sizeof(material));
}

static void report_audit_frame(FILE *log, unsigned frame)
{
    if (!render_audit) return;
    fprintf(log, "draw_audit_frame=%u draws=%u complete=%u\n", frame, render_audit->count, render_audit->count <= AUDIT_DRAWS);
    for (unsigned i = 0; i < render_audit->count && i < AUDIT_DRAWS; ++i) {
        const RenderAuditDraw *draw = &render_audit->draws[i];
        fprintf(log, "draw_audit=%u index=%u points=%u elements=%u geometry=%08" PRIx32 " color=%08" PRIx32
            " uv=%08" PRIx32 " indices=%08" PRIx32 " material=%08" PRIx32
            " first=%08" PRIx32 "/%08" PRIx32 "/%08" PRIx32 "/%08" PRIx32 " retained=%u"
            " texture=%08" PRIx32 " depth=%u/%u/%u cull=%u alpha=%u/%u blend=%u/%u/%u texture_mode=%u uv_mode=%u/%u filter=%u/%u\n",
            frame, i, draw->points, draw->elements, draw->geometry, draw->color, draw->uv, draw->indices, draw->material,
            draw->first[0], draw->first[1], draw->first[2], draw->first[3], draw->retained, draw->texture_hash,
            draw->state.depth_test, draw->state.depth_write, draw->state.depth_func, draw->state.cull,
            draw->state.alpha_func, draw->state.alpha_ref, draw->state.blend, draw->state.src_blend, draw->state.dst_blend,
            draw->state.texture_blend, draw->state.address_u, draw->state.address_v, draw->state.min_filter, draw->state.mag_filter);
    }
}

// Small quads often contain only immutable position, UV and diffuse values.
// Compare the full payload before drawing an existing buffer.
enum { MENU_SPRITES = 128, SPRITE_POINTS = 16, SPRITE_INDICES = 48 };
typedef struct {
    VitaGraphicsVertex vertices[SPRITE_POINTS];
    uint16_t indices[SPRITE_INDICES];
    GLuint vertex_buffer, index_buffer;
    uint32_t hash;
    unsigned points, elements;
    bool indexed;
} MenuSprite;
static MenuSprite menu_sprites[MENU_SPRITES];
static uint32_t menu_sprite_stage = UINT32_MAX;
static unsigned sprite_uploads, sprite_hits;
static uint64_t sprite_bytes;

static void free_menu_sprite(MenuSprite *sprite)
{
    if (sprite->vertex_buffer) glDeleteBuffers(1, &sprite->vertex_buffer);
    if (sprite->index_buffer) glDeleteBuffers(1, &sprite->index_buffer);
    sprite->vertex_buffer = sprite->index_buffer = sprite->points = 0;
}

static void clear_menu_sprites(void)
{
    for (unsigned i = 0; i < MENU_SPRITES; ++i) free_menu_sprite(&menu_sprites[i]);
}
static unsigned graphics_frames;
static uint64_t resident_upload_bytes, resident_dynamic_bytes, resident_draws;
static unsigned resident_uploaded, resident_failed;
static int resident_memblock_status;
static uint32_t resident_memblock_type;

enum { GRAPHICS_SAMPLES = 256 };
static _Atomic uint32_t game_stage;
static uint32_t graphics_stage = UINT32_MAX;
static struct {
    uint32_t stage;
    unsigned frame, resident_uploaded, resident_failed, stream_draws, stream_fallback, sprite_uploads, sprite_hits;
    uint64_t sprite_bytes;
    SceKernelFreeMemorySizeInfo free;
    int status;
    unsigned newlib_used, newlib_free, ram_used, vram_used, phy_used;
    uint64_t resident_draws, resident_upload, resident_dynamic, stream_bytes, stream_copy, stream_wait;
} graphics_samples[GRAPHICS_SAMPLES];
static unsigned graphics_sample_count, graphics_sample_dropped;

void vita_graphics_note_stage(int32_t screen, unsigned race_load, bool driving)
{
    if (render_thread_producer()) render_thread_note_driving(driving);
    const uint32_t stage = (race_load << 16) | (driving ? 0x100 : 0) | ((unsigned)screen & 0xff);
    atomic_store_explicit(&game_stage, stage, memory_order_release);
}

static FILE *visible_memory_report;

static void report_graphics_stage(FILE *log, unsigned i)
{
    const uint32_t stage = graphics_samples[i].stage;
    fprintf(log, "graphics_stage frame=%u screen=%d race_load=%u driving=%u status=%d free_user=%d free_cdram=%d free_phy=%d"
        " newlib_used=%u newlib_free=%u vgl_ram_used=%u vgl_vram_used=%u vgl_phy_used=%u\n",
        graphics_samples[i].frame, (int8_t)stage, stage >> 16, (stage >> 8) & 1, graphics_samples[i].status,
        graphics_samples[i].free.size_user, graphics_samples[i].free.size_cdram, graphics_samples[i].free.size_phycont,
        graphics_samples[i].newlib_used, graphics_samples[i].newlib_free, graphics_samples[i].ram_used,
        graphics_samples[i].vram_used, graphics_samples[i].phy_used);
}

static void sample_graphics_stage(void)
{
    const uint32_t stage = atomic_load_explicit(&game_stage, memory_order_acquire);
    const unsigned frame = ++graphics_frames;
    // 11.56: a sample holds up the picture on CPU0 for 6 to 10 ms, also in normal play. In a race every 1024th picture instead of every
    // 128th; the menus keep 128 (menue-bilder.py cuts its sections there).
    const unsigned every = (stage & 0x100) && !gpu_timing_memory_every_swap() ? 1024 : 128;
    if (stage == graphics_stage && frame % every != 0) return;
    graphics_stage = stage;
    if (graphics_sample_count == GRAPHICS_SAMPLES) {
        ++graphics_sample_dropped;
        return;
    }
    const unsigned i = graphics_sample_count++;
    graphics_samples[i].stage = stage;
    graphics_samples[i].frame = frame;
    graphics_samples[i].free.size = sizeof(graphics_samples[i].free);
    graphics_samples[i].status = sceKernelGetFreeMemorySize(&graphics_samples[i].free);
    const struct mallinfo heap = mallinfo();
    graphics_samples[i].newlib_used = (unsigned)heap.uordblks;
    graphics_samples[i].newlib_free = (unsigned)heap.fordblks;
    graphics_samples[i].ram_used = (unsigned)(vglMemTotal(VGL_MEM_RAM) - vglMemFree(VGL_MEM_RAM));
    graphics_samples[i].vram_used = (unsigned)(vglMemTotal(VGL_MEM_VRAM) - vglMemFree(VGL_MEM_VRAM));
    gpu_timing_note_memory(graphics_samples[i].vram_used, graphics_samples[i].ram_used);
    graphics_samples[i].phy_used = (unsigned)(vglMemTotal(VGL_MEM_PHYCONT) - vglMemFree(VGL_MEM_PHYCONT));
    graphics_samples[i].resident_uploaded = resident_uploaded;
    graphics_samples[i].resident_failed = resident_failed;
    graphics_samples[i].resident_draws = resident_draws;
    graphics_samples[i].resident_upload = resident_upload_bytes;
    graphics_samples[i].resident_dynamic = resident_dynamic_bytes;
    graphics_samples[i].stream_draws = stream.draws;
    graphics_samples[i].stream_fallback = stream.fallback;
    graphics_samples[i].stream_bytes = stream.bytes;
    graphics_samples[i].stream_copy = stream.copy_us;
    graphics_samples[i].stream_wait = stream.wait_us;
    graphics_samples[i].sprite_uploads = sprite_uploads;
    graphics_samples[i].sprite_hits = sprite_hits;
    graphics_samples[i].sprite_bytes = sprite_bytes;
    if (visible_memory_report) report_graphics_stage(visible_memory_report, i);
}

static bool keep_invisible_draws;  // marker invisible-draws-keep (invisible_draw.h)
// 12.06 (Punkt 97): the game takes the reciprocal of the view depth from one Newton step on an estimate. The result lies up to 1.5 percent behind
// the exact one, depending on the distance, and it goes into the depth of everything the game draws. Natively drawn parts of the world, the
// pods and the rooms used the exact value, so what the game drew right in front of them went behind them and back as the distance changed (the
// glow in the engines of ten pods). They take the same step now (shader mode 3). Marker world-depth-exact: as until 12.05.
// 12.24 (Punkt 104): only the depth value takes it. Until 12.23 clip w took it as well, and with it the weight of each corner in the texture
// coordinates: the ground below the pod swam as the camera moved. The game has the same weights, but at corners clipped to the view.
static bool exact_world_depth;

static float world_shader_mode(bool world_clip, bool reciprocal_depth)
{
    return !world_clip ? 1.0f : reciprocal_depth || !exact_world_depth ? 3.0f : 2.0f;
}

static unsigned invisible_draws;   // counted by the render thread, read after its end

// 11.80, 11.89: the plumes of the own pod before the start (VitaGraphicsState.plume), at any opacity, with and without depth writes, drawn
// or left out, so that sessions with different markers can be compared. Marker invisible-draw-photos (content: take every Nth of these
// pictures, default 4; optional second number: only from so many milliseconds after the first one on): small photos of the pictures in
// which a plume covers much of the screen. Saved in one go afterwards: writing takes seconds, and the flight of the camera would jump.
enum { UNSEEN_PHOTOS = 24, UNSEEN_FIRST_PHOTO = 9331, UNSEEN_WIDTH = 480, UNSEEN_HEIGHT = 272, UNSEEN_QUIET = 60, UNSEEN_LINES = 24 };
// In the logs of 10.89 the camera passes the pod for about 100 pictures; the box around the plume covers 41 to 67 percent of the screen
// then, and 2 to 9 percent afterwards.
static const float unseen_photo_share = 0.3f;
static struct {
    unsigned draws, opacity, left_out;  // in this picture
    bool depth;
    float share;
    unsigned found, pictures, quiet, lines, spacing, large, photos, highest;
    float largest;
    uint64_t began, from_us;
    uint16_t *photo[UNSEEN_PHOTOS];
} unseen;

static void note_plume_draw(const VitaGraphicsState *state, const VitaGraphicsVertex *vertices, unsigned count, unsigned width,
    unsigned height)
{
    const float share = invisible_draw_share(&vertices->x, sizeof(*vertices), count, -VITA_WIDE_OFFSET, width + VITA_WIDE_OFFSET, height);
    if (share > unseen.share) unseen.share = share;
    for (unsigned i = 0; i < count; ++i)
        if (vertices[i].diffuse >> 24 > unseen.opacity) unseen.opacity = vertices[i].diffuse >> 24;
    unseen.depth |= state->depth_write;
    ++unseen.draws;
}

static void save_unseen_photos(FILE *log);
static void photograph_unseen(FILE *log, const VitaGraphicsTarget *target);

// Render thread, before a picture is shown.
static void note_invisible_picture(FILE *log, const VitaGraphicsTarget *target)
{
    const unsigned draws = unseen.draws, opacity = unseen.opacity, left_out = unseen.left_out;
    const bool depth = unseen.depth;
    const float share = unseen.share;
    unseen.draws = unseen.opacity = unseen.left_out = 0;
    unseen.depth = false;
    unseen.share = 0.0f;
    if (!draws) {
        if (!unseen.pictures || ++unseen.quiet < UNSEEN_QUIET) return;
        if (unseen.lines++ < UNSEEN_LINES)
            fprintf(log, "invisible_draws=%s end pictures=%u draws=%u largest=%.1f%% highest_opacity=%u\n",
                keep_invisible_draws ? "kept" : "skipped", unseen.pictures, unseen.found, (double)unseen.largest * 100, unseen.highest);
        save_unseen_photos(log);
        unseen.pictures = unseen.found = unseen.quiet = unseen.highest = 0;
        unseen.largest = 0.0f;
        return;
    }
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (!unseen.pictures++) {
        unseen.began = now;
        if (unseen.lines++ < UNSEEN_LINES)
            fprintf(log, "invisible_draws=%s begin draws=%u share=%.1f%% opacity=%u\n", keep_invisible_draws ? "kept" : "skipped", draws,
                (double)share * 100, opacity);
    }
    unseen.quiet = 0;
    unseen.found += draws;
    if (share > unseen.largest) unseen.largest = share;
    if (opacity > unseen.highest) unseen.highest = opacity;
    if (!unseen.spacing || share < unseen_photo_share || now - unseen.began < unseen.from_us || unseen.large++ % unseen.spacing
        || unseen.photos == UNSEEN_PHOTOS) return;
    fprintf(log, "invisible_draw_photo id=%u picture=%u ms=%u draws=%u share=%.1f%% opacity=%u depth_write=%u left_out=%u\n",
        UNSEEN_FIRST_PHOTO + unseen.photos, unseen.pictures, (unsigned)((now - unseen.began) / 1000), draws, (double)share * 100, opacity,
        depth, left_out);
    photograph_unseen(log, target);
    if (unseen.photos == UNSEEN_PHOTOS) save_unseen_photos(log);
}

void vita_graphics_report_runtime(FILE *log)
{
    fprintf(log, "invisible_draws=%s left_out=%u\n", keep_invisible_draws ? "kept" : "skipped", invisible_draws);
    for (unsigned i = 0; i < graphics_sample_count; ++i) {
        const uint32_t stage = graphics_samples[i].stage;
        report_graphics_stage(log, i);
        if (graphics_samples[i].resident_uploaded || graphics_samples[i].resident_failed) {
            fprintf(log, "resident_vram_frame=%u draws=%" PRIu64 " saved=%u fallback=%u"
                " vram_upload_bytes=%" PRIu64 " dynamic_color_bytes=%" PRIu64 " type=0x%08" PRIx32 " placement_status=%d\n",
                graphics_samples[i].frame, graphics_samples[i].resident_draws, graphics_samples[i].resident_uploaded,
                graphics_samples[i].resident_failed, graphics_samples[i].resident_upload, graphics_samples[i].resident_dynamic,
                resident_memblock_type, resident_memblock_status);
        }
        if (graphics_samples[i].sprite_uploads) {
            fprintf(log, "menu_sprite_frame=%u screen=%d uploaded=%u reused=%u upload_bytes=%" PRIu64 "\n",
                graphics_samples[i].frame, (int8_t)stage, graphics_samples[i].sprite_uploads,
                graphics_samples[i].sprite_hits, graphics_samples[i].sprite_bytes);
        }
        if (graphics_samples[i].stream_draws) {
            fprintf(log, "vertex_stream_frame=%u draws=%u fallback=%u bytes=%" PRIu64 " copy_us=%" PRIu64 " wait_us=%" PRIu64 "\n",
                graphics_samples[i].frame, graphics_samples[i].stream_draws, graphics_samples[i].stream_fallback,
                graphics_samples[i].stream_bytes, graphics_samples[i].stream_copy, graphics_samples[i].stream_wait);
        }
    }
    if (cache_graphics_state) fprintf(log, "render_state_cache calls=%u reused=%u uniform_reused=%u\n",
        draw_cache.raster_calls, draw_cache.raster_hits, draw_cache.uniform_hits);
    fprintf(log, "graphics_stage_samples count=%u dropped=%u\n", graphics_sample_count, graphics_sample_dropped);
}

enum { RESIDENT_MODEL_VERTICES = 256, MESH_COLOR_VERTICES = 512 };

static void report_graphics_memory(FILE *log, const char *stage)
{
    SceKernelFreeMemorySizeInfo free_memory = {.size = sizeof(free_memory)};
    const int status = sceKernelGetFreeMemorySize(&free_memory);
    const struct mallinfo heap = mallinfo();
    fprintf(log, "graphics_memory stage=%s status=%d user_free=%d cdram_free=%d phy_free=%d"
        " newlib_used=%d newlib_free=%d vgl_ram_total=%u vgl_ram_free=%u"
        " vgl_vram_total=%u vgl_vram_free=%u vgl_phy_total=%u vgl_phy_free=%u\n", stage, status,
        free_memory.size_user, free_memory.size_cdram, free_memory.size_phycont, heap.uordblks, heap.fordblks,
        (unsigned)vglMemTotal(VGL_MEM_RAM), (unsigned)vglMemFree(VGL_MEM_RAM),
        (unsigned)vglMemTotal(VGL_MEM_VRAM), (unsigned)vglMemFree(VGL_MEM_VRAM),
        (unsigned)vglMemTotal(VGL_MEM_PHYCONT), (unsigned)vglMemFree(VGL_MEM_PHYCONT));
}

static void open_vertex_stream(FILE *log)
{
    static const char marker[] = "ux0:/data/SW_RACER/vertex-stream.txt";
    FILE *request = fopen(marker, "rb");
    report_graphics_memory(log, "graphics_open");
    if (!request) return;
    char mode[16];
    const bool valid = fgets(mode, sizeof(mode), request) && fgetc(request) == EOF;
    fclose(request);
    if (!valid || sceIoRemove(marker) < 0) return;
    const bool phy = !strcmp(mode, "phycont\n");
    if (!phy && strcmp(mode, "regular\n")) return;
    const SceKernelMemBlockType type = phy ? SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW
        : SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_NC_RW;
    stream.id = sceKernelAllocMemBlock("RacerVertexStream", type, STREAM_BYTES, NULL);
    void *base = NULL;
    const int base_status = stream.id >= 0 ? sceKernelGetMemBlockBase(stream.id, &base) : stream.id;
    SceKernelMemBlockInfo info = {.size = sizeof(info)};
    const int placement_status = base_status >= 0 ? sceKernelGetMemBlockInfoByAddr(base, &info) : base_status;
    const int map_status = base_status >= 0 && base ? sceGxmMapMemory(base, STREAM_BYTES, SCE_GXM_MEMORY_ATTRIB_READ) : base_status;
    fprintf(log, "vertex_stream mode=%s bytes=%u id=%d type=0x%08" PRIx32 " requested=0x%08" PRIx32
        " placement_status=%d map_status=%d\n", phy ? "phycont" : "regular", STREAM_BYTES, stream.id,
        (uint32_t)info.type, (uint32_t)type, placement_status, map_status);
    if (base && map_status >= 0) {
        glGenBuffers(1, &stream.buffer);
        if (stream.buffer) {
            stream.memory = base;
            stream.log = log;
            report_graphics_memory(log, "vertex_stream_ready");
            return;
        }
        sceGxmUnmapMemory(base);
    }
    if (stream.id >= 0) sceKernelFreeMemBlock(stream.id);
    stream.id = -1;
}

static void vertex_stream_present(void)
{
    if (!stream.memory || !stream.cursor || stream.advance) return;
    stream.fence[stream.slot] = gpu_timing_last_fragment();
    stream.occupied[stream.slot] = true;
    stream.advance = true;

}

void vita_graphics_stream_close(void)
{
    if (render_thread_producer()) {
        render_thread_run((RenderCommand){.operation = RENDER_STREAM_CLOSE});
        return;
    }
    if (menu_sprite_cache) clear_menu_sprites();
    free(render_audit);
    render_audit = NULL;
    if (!stream.memory) return;
    glFinish();
    glBindBuffer(GL_ARRAY_BUFFER, stream.buffer);
    // VitaGL's ordinary buffer deletion owns its pointer. Detach the external block first.
    vglBufferData(GL_ARRAY_BUFFER, NULL);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &stream.buffer);
    sceGxmUnmapMemory(stream.memory);
    sceKernelFreeMemBlock(stream.id);
    stream.memory = NULL;
    report_graphics_memory(stream.log, "vertex_stream_released");
}

static bool draw_streamed(const VitaGraphicsVertex *vertices, unsigned vertex_count, const uint16_t *indices, unsigned count)
{
    if (!stream.memory || !vertex_count || !count) return false;
    if (stream.advance) {
        stream.slot ^= 1;
        const uint32_t fence = stream.fence[stream.slot];
        if (stream.occupied[stream.slot] && (!fence || (int32_t)(gpu_timing_completed_fragment() - fence) < 0)) {
            const uint64_t start = sceKernelGetSystemTimeWide();
            glFinish();
            stream.wait_us += sceKernelGetSystemTimeWide() - start;
        }
        stream.cursor = 0;
        stream.advance = false;
    }
    const size_t vertices_size = vertex_count * sizeof(*vertices);
    const size_t indices_size = indices ? count * sizeof(*indices) : 0;
    const size_t aligned = (vertices_size + indices_size + 31) & ~(size_t)31;
    if (aligned > STREAM_SLOT_BYTES - stream.cursor) {
        ++stream.fallback;
        return false;
    }
    const uintptr_t offset = stream.cursor;
    unsigned char *slot = stream.memory + stream.slot * STREAM_SLOT_BYTES;
    unsigned char *data = slot + offset;
    const uint64_t start = sceKernelGetSystemTimeWide();
    memcpy(data, vertices, vertices_size);
    if (indices_size) memcpy(data + vertices_size, indices, indices_size);
    stream.copy_us += sceKernelGetSystemTimeWide() - start;
    stream.bytes += vertices_size + indices_size;
    stream.cursor += aligned;
    ++stream.draws;
    glBindBuffer(GL_ARRAY_BUFFER, stream.buffer);
    vglBufferData(GL_ARRAY_BUFFER, slot);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(*vertices), (const void *)offset);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(*vertices),
        (const void *)(offset + offsetof(VitaGraphicsVertex, diffuse)));
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(*vertices),
        (const void *)(offset + offsetof(VitaGraphicsVertex, u)));
    if (indices) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, stream.buffer);
        prepare_color_draw();
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, (const void *)(offset + vertices_size));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    } else {
        prepare_color_draw();
        glDrawArrays(GL_TRIANGLES, 0, count);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return true;
}
#endif

// 11.43: vitaGL shows its logo from vglInit to the first drawing and then fades it out for a second; the game waits that long. Marker
// vitagl-logo-off: no logo, as with a vitaGL built with NO_SPLASHSCREEN=1.
static bool vitagl_logo = true;
#if VITA_GOG_RACE_PLAY
void __real_invoke_splashscreen(void);
void __wrap_invoke_splashscreen(void);
void __wrap_invoke_splashscreen(void)
{
    if (vitagl_logo) __real_invoke_splashscreen();
}
#endif

bool vita_graphics_open(VitaGraphics *graphics, FILE *log)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_OPEN, .mutable_graphics = graphics, .log = log});
    }
#endif
    if (graphics->color_program != 0) {
        return true;
    }
    fputs("stage=init_vitagl\n", log);
    fflush(log);
    graphics->width = WIN32_DESKTOP_WIDTH;
    graphics->height = WIN32_DESKTOP_HEIGHT;
    const uint64_t began = sceKernelGetProcessTimeWide();
#if VITA_GOG_RACE_PLAY
    vitagl_logo = sceIoRemove("ux0:/data/SW_RACER/vitagl-logo-off.txt") < 0;
    shader_pairs_cached = sceIoRemove("ux0:/data/SW_RACER/shader-pairs-compile.txt") < 0;
#endif
    vglSetCircularPoolSize(4 * 1024 * 1024);
    GLboolean initialized = vglInitWithCustomSizes(1024 * 1024, graphics->width, graphics->height,
        24 * 1024 * 1024, 32 * 1024 * 1024, 0, 0, SCE_GXM_MULTISAMPLE_NONE);
    const GLubyte *renderer = glGetString(GL_RENDERER);
    fprintf(log, "gpu_backend=vitaGL init_status=%u renderer=%s\n", (unsigned)initialized,
        renderer != NULL ? (const char *)renderer : "-");
    const uint64_t ready = sceKernelGetProcessTimeWide();
    bool okay = renderer != NULL && build_color_program(graphics, log, shader_pairs_cached);
    const uint64_t built = sceKernelGetProcessTimeWide();
    okay = okay && verify_color_program(graphics, log);
#if VITA_GOG_RACE_PLAY
    if (!okay && renderer != NULL && color_pair.cached) {
        drop_color_pair(log);
        okay = build_color_program(graphics, log, false) && verify_color_program(graphics, log);
    }
#endif
    // verify: the first drawing waits for the end of the vitaGL logo, which fades out for a second.
    fprintf(log, "graphics_open_times init_us=%" PRIu64 " programs_us=%" PRIu64 " verify_us=%" PRIu64 " logo=%u\n", ready - began,
        built - ready, sceKernelGetProcessTimeWide() - built, vitagl_logo);
    if (!okay) {
        fputs("error=verify_vitagl_backend\n", log);
        return false;
    }
    fputs("gpu_triangle=PASS\n", log);
#if VITA_GOG_RACE_PLAY
    gpu_timing_start(log);
    keep_invisible_draws = sceIoRemove("ux0:/data/SW_RACER/invisible-draws-keep.txt") >= 0;
    exact_world_depth = sceIoRemove("ux0:/data/SW_RACER/world-depth-exact.txt") >= 0;
    fprintf(log, "world_depth=%s\n", exact_world_depth ? "exact" : "original");
    FILE *const photos = fopen("ux0:/data/SW_RACER/invisible-draw-photos.txt", "rb");
    if (photos) {
        unsigned from_ms = 0;
        if (fscanf(photos, "%u %u", &unseen.spacing, &from_ms) < 1 || !unseen.spacing) unseen.spacing = 4;
        unseen.from_us = from_ms * UINT64_C(1000);
        fclose(photos);
        sceIoRemove("ux0:/data/SW_RACER/invisible-draw-photos.txt");
        fprintf(log, "invisible_draw_photos=armed spacing=%u from_ms=%u\n", unseen.spacing, from_ms);
    }
    if (sceIoRemove("ux0:/data/SW_RACER/visible-memory-trace.txt") >= 0) visible_memory_report = log;
    if (sceIoRemove("ux0:/data/SW_RACER/render-audit.txt") >= 0) {
        render_audit = calloc(1, sizeof(*render_audit));
        fprintf(log, "render_audit=%s\n", render_audit ? "active" : "out_of_memory");
    }
    // 11.28: also for the native preview pod on the direct menu way (race_drive_racer_direct): it needs the colour streams.
    resident_vram = sceIoRemove("ux0:/data/SW_RACER/resident-vram.txt") >= 0 || race_drive_racer_model() || race_drive_racer_direct();
    cache_graphics_state = sceIoRemove("ux0:/data/SW_RACER/render-state.txt") >= 0;
    menu_sprite_cache = sceIoRemove("ux0:/data/SW_RACER/menu-sprite-cache.txt") >= 0;
    if (menu_sprite_cache) fputs("menu_sprite_cache=vram\n", log);
    incremental_raster_state = sceIoRemove("ux0:/data/SW_RACER/render-state-incremental.txt") >= 0;
    cache_graphics_state |= incremental_raster_state;
    if (cache_graphics_state) fputs("render_state_cache=enabled\n", log);
    if (incremental_raster_state) fputs("render_raster_state=incremental\n", log);
    if (resident_vram) fputs("resident_vram=requested\n", log);
    open_vertex_stream(log);
#endif
    return true;
}

// strip: part of the width on each side that stays black (0: the whole texture is shown).
static bool present_texture(const VitaGraphics *graphics, uint32_t texture,
    unsigned width, unsigned height, bool inverted, float strip)
{
    if (graphics->color_program == 0 || texture == 0 || width == 0 || height == 0) {
        return false;
    }
#if VITA_GOG_RACE_PLAY
    invalidate_draw_cache();
#endif
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);

    float scale = (float)graphics->width / width;
    if (scale * height > graphics->height) {
        scale = (float)graphics->height / height;
    }
    float left = (graphics->width - width * scale) * 0.5f;
    float top = (graphics->height - height * scale) * 0.5f;
    float right = left + width * scale, bottom = top + height * scale;
    float v_top = inverted ? 1 : 0, v_bottom = 1 - v_top;
    left += width * scale * strip;
    right -= width * scale * strip;
    const VitaGraphicsVertex quad[] = {
        {.x = left, .y = top, .z = 0.5f, .reciprocal_w = 1.0f, .diffuse = UINT32_MAX, .u = strip, .v = v_top},
        {.x = left, .y = bottom, .z = 0.5f, .reciprocal_w = 1.0f, .diffuse = UINT32_MAX, .u = strip, .v = v_bottom},
        {.x = right, .y = top, .z = 0.5f, .reciprocal_w = 1.0f, .diffuse = UINT32_MAX, .u = 1 - strip, .v = v_top},
        {.x = right, .y = bottom, .z = 0.5f, .reciprocal_w = 1.0f, .diffuse = UINT32_MAX, .u = 1 - strip, .v = v_bottom},
    };
    glViewport(0, 0, graphics->width, graphics->height);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    bind_vertices(graphics, quad, graphics->width, graphics->height, 1, 0, 0, NULL);
    prepare_color_draw();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (glGetError() != GL_NO_ERROR) {
        return false;
    }
#if VITA_GOG_RACE_PLAY
    const uint64_t swap_start = race_drive_frame_cost_active() ? sceKernelGetProcessTimeWide() : 0;
    gpu_timing_swap_begin();
#endif
#if VITA_GOG_RACE_PLAY
    vglSwapBuffers(text_entry_dialog_open() ? GL_TRUE : GL_FALSE);
#else
    vglSwapBuffers(GL_FALSE);
#endif
#if VITA_GOG_RACE_PLAY
    gpu_timing_swap_end();
    invalidate_draw_cache();
    vertex_stream_present();
    sample_graphics_stage();
    if (swap_start) race_drive_note_swap(sceKernelGetProcessTimeWide() - swap_start);
#endif
    return true;
}

bool vita_graphics_present(VitaGraphics *graphics, FILE *log, const uint16_t *pixels,
    unsigned width, unsigned height)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_SURFACE, .mutable_graphics = graphics, .log = log,
            .pixels = pixels, .width = width, .height = height});
    }
#endif
    if (pixels == NULL) {
        return false;
    }
    bool first_frame = graphics->screen_texture == 0;
    // 10.27: the films (movie_player.c) come as 640 × 272 and black as 8 × 8. The texture takes the size of the picture, so the film
    // fills the width of the screen. A film picture always replaces the whole texture, which spares the copy for a partial update.
    static unsigned texture_width, texture_height;
    const bool film = height != 480, new_size = first_frame || width != texture_width || height != texture_height;
    glActiveTexture(GL_TEXTURE0);
    if (first_frame) {
        glGenTextures(1, &graphics->screen_texture);
        glBindTexture(GL_TEXTURE_2D, graphics->screen_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
        glBindTexture(GL_TEXTURE_2D, graphics->screen_texture);
    }
    if (new_size || film) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, film ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, film ? GL_LINEAR : GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, width, height, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, pixels);
        texture_width = width;
        texture_height = height;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, pixels);
    }
    bool shown = present_texture(graphics, graphics->screen_texture, width, height, false, 0);
    if (log && (new_size || !shown)) {  // no log: a picture of the start films, on the render thread
        fprintf(log, "gpu_surface=%ux%u texture=%" PRIu32 " presented=%u\n",
            width, height, graphics->screen_texture, (unsigned)shown);
    }
    if (!shown && first_frame) {
        vita_graphics_texture_close(graphics->screen_texture);
        graphics->screen_texture = 0;
    }
    return shown;
}

bool vita_graphics_target_open(VitaGraphicsTarget *target, FILE *log, unsigned width, unsigned height)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_TARGET_OPEN, .mutable_target = target, .log = log,
            .width = width, .height = height});
    }
#endif
#if VITA_GOG_RACE_PLAY
    invalidate_draw_cache();
#endif
    GLint framebuffer, texture, renderbuffer;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);

    glGenTextures(1, &target->color);
    glBindTexture(GL_TEXTURE_2D, target->color);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    target->wide = target->wide && widescreen && width == 640 && height == 480;
    if (target->wide) {
        width = wide_pixel_width;
        height = wide_pixel_height;
        // A reduced render size is scaled up to the whole screen; filter it.
        if (width != VITA_WIDE_TARGET_WIDTH) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        }
    }
    target->pixel_width = width;
    target->pixel_height = height;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

    glGenRenderbuffers(1, &target->depth);
    glBindRenderbuffer(GL_RENDERBUFFER, target->depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, width, height);
    glGenFramebuffers(1, &target->framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target->color, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, target->depth);
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    bool ready = target->framebuffer != 0 && target->color != 0 && target->depth != 0
        && status == GL_FRAMEBUFFER_COMPLETE;
    if (ready) {
        glClearColor(0, 0, 0, 1);
        glClearDepthf(1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    glBindTexture(GL_TEXTURE_2D, texture);
    GLenum error = glGetError();
    fprintf(log, "gpu_render_target=%ux%u framebuffer_status=0x%x gl_error=0x%x\n",
        width, height, (unsigned)status, (unsigned)error);
    if (!ready || error != GL_NO_ERROR) {
        vita_graphics_target_close(target);
        return false;
    }
    return true;
}

void vita_graphics_target_close(VitaGraphicsTarget *target)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        render_thread_run((RenderCommand){.operation = RENDER_TARGET_CLOSE, .mutable_target = target});
        return;
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (target->depth_view) glDeleteTextures(1, &target->depth_view);
#endif
    if (target->framebuffer != 0) {
        glDeleteFramebuffers(1, &target->framebuffer);
    }
    if (target->depth != 0) {
        glDeleteRenderbuffers(1, &target->depth);
    }
    if (target->color != 0) {
        glDeleteTextures(1, &target->color);
    }
    *target = (VitaGraphicsTarget){0};
}

void vita_graphics_texture_close(uint32_t texture)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        render_thread_close_texture(texture);
        return;
    }
#endif
    if (texture != 0) {
#if VITA_GOG_RACE_PLAY
        invalidate_draw_cache();
        if (render_audit && texture < AUDIT_TEXTURES) render_audit->textures[texture] = 0;
#endif
        glDeleteTextures(1, &texture);
    }
}

bool vita_graphics_texture_upload(uint32_t *texture, VitaPixelFormat format, const void *pixels,
    unsigned width, unsigned height)
{
#if VITA_GOG_RACE_PLAY
    // Punkt 52 (marker font-smooth): a font page at twice the size; the smoothed page stays for the whole session.
    if (format == VITA_PIXELS_ARGB4444) {
        unsigned big_width, big_height;
        const uint16_t *big = font_pages_replace(pixels, width, height, &big_width, &big_height);
        if (big) {
            pixels = big;
            width = big_width;
            height = big_height;
        }
    }
    if (render_thread_producer()) {
        return render_thread_upload_texture(texture, format, pixels, width, height);
    }
#endif
    GLenum channels = GL_RGBA, type = GL_UNSIGNED_BYTE;
    void *converted = NULL;
    size_t count = (size_t)width * height;
    if (format == VITA_PIXELS_RGB565) {
        channels = GL_RGB;
        type = GL_UNSIGNED_SHORT_5_6_5;
    } else if (format == VITA_PIXELS_ARGB8888) {
        uint32_t *rgba = malloc(count * sizeof(*rgba));
        if (rgba == NULL) {
            return false;
        }
        const uint32_t *argb = pixels;
        for (size_t i = 0; i < count; ++i) {
            rgba[i] = (argb[i] & UINT32_C(0xff00ff00))
                | ((argb[i] >> 16) & 255) | ((argb[i] & 255) << 16);
        }
        converted = rgba;
    } else {
        unsigned alpha = format == VITA_PIXELS_ARGB1555 ? 1 : 4;
        type = alpha == 1 ? GL_UNSIGNED_SHORT_5_5_5_1 : GL_UNSIGNED_SHORT_4_4_4_4;
        uint16_t *rgba = malloc(count * sizeof(*rgba));
        if (rgba == NULL) {
            return false;
        }
        const uint16_t *argb = pixels;
        for (size_t i = 0; i < count; ++i) {
            rgba[i] = (uint16_t)((argb[i] << alpha) | (argb[i] >> (16 - alpha)));
        }
        converted = rgba;
    }
#if VITA_GOG_RACE_PLAY
    invalidate_draw_cache();
#endif
    bool first = *texture == 0;
    if (first) {
        glGenTextures(1, texture);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexImage2D(GL_TEXTURE_2D, 0, channels, width, height, 0, channels, type,
        converted != NULL ? converted : pixels);
    free(converted);
    if (*texture != 0 && glGetError() == GL_NO_ERROR) {
#if VITA_GOG_RACE_PLAY
        if (render_audit && *texture < AUDIT_TEXTURES) {
            const unsigned layout[] = {width, height, format};
            const uint32_t hash = audit_hash(UINT32_C(2166136261), layout, sizeof(layout));
            render_audit->textures[*texture] = audit_hash(hash, pixels, count * (format == VITA_PIXELS_ARGB8888 ? 4 : 2));
        }
#endif
        return true;
    }
    if (first) {
        vita_graphics_texture_close(*texture);
        *texture = 0;
    }
    return false;
}

#if VITA_GOG_RACE_PLAY
uint32_t vita_graphics_texture_room(void)
{
    if (!render_thread_producer()) return (uint32_t)vglMemFree(VGL_MEM_VRAM);
    uint32_t room = 0;
    return render_thread_run((RenderCommand){.operation = RENDER_TEXTURE_ROOM, .texture_out = &room}) ? room : 0;
}

enum { DEPTH_ATLAS_HEIGHT = 32 };
static VitaGraphicsTarget depth_atlas;
static struct {
    VitaGraphicsTarget target;
    const volatile uint8_t *row;
} packed_depth[2];
static GLuint depth_program;
static uint64_t depth_pair_hash;  // of a program from the memory card, 0 for a compiled one

void vita_graphics_depth_close(void)
{
    if (render_thread_producer()) {
        render_thread_run((RenderCommand){.operation = RENDER_DEPTH_CLOSE});
        return;
    }
    if (packed_depth[0].row || packed_depth[1].row) glFinish();
    for (unsigned i = 0; i < 2; ++i) {
        if (packed_depth[i].target.framebuffer) vita_graphics_target_close(&packed_depth[i].target);
        packed_depth[i].row = NULL;
    }
    vita_graphics_target_close(&depth_atlas);
    if (depth_program) glDeleteProgram(depth_program);
    depth_program = 0;
}

static bool open_depth_atlas(FILE *log)
{
    static const char vertex_source[] =
        "attribute vec4 aSample;\n"
        "varying vec2 vTexcoord;\n"
        "void main() {\n"
        "    gl_Position = vec4(aSample.xy, 0.0, 1.0);\n"
        "    vTexcoord = aSample.zw;\n"
        "}\n";
    static const char fragment_source[] =
        "precision highp float;\n"
        "varying vec2 vTexcoord;\n"
        "uniform sampler2D uDepth;\n"
        "void main() {\n"
        "    float v = floor(clamp(texture2D(uDepth, vTexcoord).r, 0.0, 1.0) * 65535.0 + 0.5);\n"
        "    if (vTexcoord.x > 2.0) v = 4660.0;\n"
        "    float hi = floor(v / 256.0);\n"
        "    gl_FragColor = vec4(v - hi * 256.0, hi, 0.0, 255.0) / 255.0;\n"
        "}\n";
    if (depth_program) return true;
    const uint64_t began = sceKernelGetProcessTimeWide();
    ShaderPair pair;
    GLuint program = 0;
    if (open_shader_pair(&pair, vertex_source, fragment_source, shader_pairs_cached, log)) {
        program = glCreateProgram();
        glAttachShader(program, pair.vertex);
        glAttachShader(program, pair.fragment);
        glBindAttribLocation(program, 0, "aSample");
        glLinkProgram(program);
    }
    GLint linked = GL_FALSE;
    if (program) glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked) keep_shader_pair(&pair);
    else if (pair.cached) forget_shader_pair(pair.hash);
    if (pair.vertex) glDeleteShader(pair.vertex);
    if (pair.fragment) glDeleteShader(pair.fragment);
    fprintf(log, "graphics_depth_pair linked=%d cached=%u us=%" PRIu64 "\n", (int)linked, pair.cached,
        sceKernelGetProcessTimeWide() - began);
    if (!linked || !vita_graphics_target_open(&depth_atlas, log, VITA_DEPTH_SAMPLES, DEPTH_ATLAS_HEIGHT)) {
        if (program) glDeleteProgram(program);
        fputs("gpu_depth_atlas=unavailable\n", log);
        return false;
    }
    depth_program = program;
    depth_pair_hash = pair.cached ? pair.hash : 0;
    glUseProgram(program);
    bound_color_program = 0;
    glUniform1i(glGetUniformLocation(program, "uDepth"), 0);
    return true;
}

static bool open_packed_depth(FILE *log)
{
    GLint previous;
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    for (unsigned i = 0; i < 2; ++i) {
        if (packed_depth[i].row) continue;
        VitaGraphicsTarget *target = &packed_depth[i].target;
        if (!target->framebuffer && !vita_graphics_target_open(target, log, VITA_DEPTH_SAMPLES, DEPTH_ATLAS_HEIGHT)) break;
        glBindTexture(GL_TEXTURE_2D, target->color);
        const SceGxmTexture *texture = vglGetGxmTexture(GL_TEXTURE_2D);
        const uint8_t *data = texture ? sceGxmTextureGetData(texture) : NULL;
        if (!data || sceGxmTextureGetFormat(texture) != SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR
            || sceGxmTextureGetWidth(texture) != VITA_DEPTH_SAMPLES
            || sceGxmTextureGetHeight(texture) != DEPTH_ATLAS_HEIGHT) break;
        // The pinned VitaGL attaches this RGBA texture as a linear color
        // surface with an eight-pixel aligned stride. Our width is aligned.
        packed_depth[i].row = data + (DEPTH_ATLAS_HEIGHT / 2) * VITA_DEPTH_SAMPLES * 4;
    }
    glBindTexture(GL_TEXTURE_2D, previous);
    return packed_depth[0].row && packed_depth[1].row && glGetError() == GL_NO_ERROR;
}

static void calibrate_depth(const VitaGraphics *graphics, VitaGraphicsTarget *target, FILE *log,
    unsigned width, unsigned height, bool linear);

bool vita_graphics_depth_enable(const VitaGraphics *graphics, VitaGraphicsTarget *target, FILE *log,
    unsigned width, unsigned height, bool linear)
{
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_DEPTH_ENABLE, .graphics = graphics,
            .mutable_target = target, .log = log, .width = width, .height = height, .depth_linear = linear});
    }
    if (!open_depth_atlas(log)) return false;
    invalidate_draw_cache();
    GLint framebuffer, texture;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
    glGenTextures(1, &target->depth_view);
    glBindTexture(GL_TEXTURE_2D, target->depth_view);
    // Force-store the depth after GXM ends the scene and expose its storage as a texture.
    vglTexImageDepthBuffer(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        glDeleteTextures(1, &target->depth_view);
        target->depth_view = 0;
    }
    fprintf(log, "gpu_depth_view=%u error=0x%x\n", target->depth_view, error);
    if (target->depth_view) calibrate_depth(graphics, target, log, width, height, linear);
    return target->depth_view != 0;
}

static bool draw_depth_atlas(const VitaGraphicsTarget *target, unsigned width, unsigned height,
    const VitaDepthPoint *points, unsigned count, const VitaGraphicsTarget *atlas, uint16_t *depth)
{
    if (!target->depth_view || !count || count > VITA_DEPTH_SAMPLES) return false;
    invalidate_draw_cache();
    static float vertices[VITA_DEPTH_SAMPLES * 6][4];
    uint8_t pixels[VITA_DEPTH_SAMPLES][4];
    static const unsigned endpoint[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
    for (unsigned i = 0; i < count; ++i) {
        const unsigned y = target->depth_invert_y ? height - 1 - points[i].y : points[i].y;
        const float u = target->wide ? (points[i].x + 0.5f + VITA_WIDE_OFFSET) / VITA_WIDE_VIRTUAL_WIDTH
            : (points[i].x + 0.5f) / width;
        const float v = (y + 0.5f) / height;
        // Draw a one-column strip. This also makes the readback independent
        // of the default framebuffer orientation and point rasterization.
        for (unsigned j = 0; j < 6; ++j) {
            float *vertex = vertices[i * 6 + j];
            vertex[0] = (2.0f * (i + endpoint[j][0])) / VITA_DEPTH_SAMPLES - 1;
            vertex[1] = 2.0f * endpoint[j][1] - 1;
            vertex[2] = u;
            vertex[3] = v;
        }
    }
    GLint framebuffer, viewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glBindFramebuffer(GL_FRAMEBUFFER, atlas->framebuffer);
    glViewport(0, 0, VITA_DEPTH_SAMPLES, DEPTH_ATLAS_HEIGHT);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, target->depth_view);
    glUseProgram(depth_program);
    bound_color_program = 0;
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(vertices[0]), vertices);
    glDrawArrays(GL_TRIANGLES, 0, count * 6);
    if (depth) glReadPixels(0, DEPTH_ATLAS_HEIGHT / 2, count, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    // End the packed scene without draining other work from the context.
    if (!depth) glFlush();
    if (glGetError() != GL_NO_ERROR) return false;
    if (!depth) return true;
    for (unsigned i = 0; i < count; ++i) {
        if (pixels[i][3] != 255 || pixels[i][2] != 0) return false;
        depth[i] = (uint16_t)(pixels[i][0] | pixels[i][1] << 8);
    }
    return true;
}

static bool sample_depth_atlas(const VitaGraphicsTarget *target, unsigned width, unsigned height,
    const VitaDepthPoint *points, uint16_t *depth, unsigned count)
{
    return draw_depth_atlas(target, width, height, points, count, &depth_atlas, depth);
}

bool vita_graphics_depth_submit(const VitaGraphicsTarget *target, unsigned width, unsigned height, VitaDepthFrame *frame)
{
    const unsigned slot = frame->frame % 2;
    const uint32_t previous = gpu_timing_last_fragment();
    const uint64_t began = sceKernelGetSystemTimeWide();
    const bool drawn = packed_depth[slot].row && draw_depth_atlas(target, width, height, frame->points,
        frame->count, &packed_depth[slot].target, NULL);
    frame->packed_fence = gpu_timing_last_fragment();
    frame->packed_row = packed_depth[slot].row;
    frame->elapsed = sceKernelGetSystemTimeWide() - began;
    const bool okay = drawn && frame->packed_fence != previous;
    atomic_store_explicit(&frame->status, okay ? 2 : -1, memory_order_release);
    return okay;
}

bool vita_graphics_depth_collect(const VitaDepthFrame *frame, uint16_t *depth, uint64_t *submission_wait, uint64_t *fence_wait)
{
    const uint64_t start = sceKernelGetSystemTimeWide(), deadline = start + 100000;
    int status = atomic_load_explicit(&frame->status, memory_order_acquire);
    while (!status && (uint64_t)sceKernelGetSystemTimeWide() < deadline) {
        sceKernelDelayThread(100);
        status = atomic_load_explicit(&frame->status, memory_order_acquire);
    }
    const uint64_t submitted = sceKernelGetSystemTimeWide();
    *submission_wait += submitted - start;
    if (status != 2 || !frame->packed_row) return false;
    const uint32_t fence = frame->packed_fence;
    while ((int32_t)(gpu_timing_completed_fragment() - fence) < 0 && (uint64_t)sceKernelGetSystemTimeWide() < deadline)
        sceKernelDelayThread(100);
    *fence_wait += sceKernelGetSystemTimeWide() - submitted;
    if ((int32_t)(gpu_timing_completed_fragment() - fence) < 0) return false;

    const volatile uint8_t *pixel = frame->packed_row;
    for (unsigned i = 0; i < frame->count; ++i, pixel += 4) {
        if (pixel[3] != 255 || pixel[2] != 0) return false;
        depth[i] = (uint16_t)(pixel[0] | pixel[1] << 8);
    }
    return true;
}

static bool sample_depth_cpu(const VitaGraphicsTarget *target, unsigned width, unsigned height,
    const VitaDepthPoint *points, uint16_t *output, unsigned count)
{
    GLint texture;
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glBindTexture(GL_TEXTURE_2D, target->depth_view);
    const SceGxmTexture *view = vglGetGxmTexture(GL_TEXTURE_2D);
    const unsigned pixel_width = target->wide ? target->pixel_width : width;
    const unsigned pixel_height = target->wide ? target->pixel_height : height;
    const volatile float *depth = view && sceGxmTextureGetWidth(view) == pixel_width
        && sceGxmTextureGetHeight(view) == pixel_height ? sceGxmTextureGetData(view) : NULL;
    glBindTexture(GL_TEXTURE_2D, texture);
    if (!depth || pixel_width % 32 || pixel_height % 32) return false;
    glFinish();
    const float scale = (float)pixel_height / height, offset = target->wide ? VITA_WIDE_OFFSET : 0.0f;
    for (unsigned i = 0; i < count; ++i) {
        if (points[i].x >= width || points[i].y >= height) return false;
        const unsigned y = target->depth_invert_y ? height - 1 - points[i].y : points[i].y;
        const unsigned px = (unsigned)((points[i].x + 0.5f + offset) * scale);
        const unsigned py = (unsigned)((y + 0.5f) * scale);
        if (px >= pixel_width || py >= pixel_height) return false;
        const float value = depth[py * pixel_width + px];
        if (!(value >= 0.0f && value <= 1.0f)) return false;
        output[i] = (uint16_t)(value * 65535.0f + 0.5f);
    }
    return true;
}

static void calibrate_depth(const VitaGraphics *graphics, VitaGraphicsTarget *target, FILE *log,
    unsigned width, unsigned height, bool linear)
{
    // Place a reference triangle in the upper-left quarter and read its
    // depth alongside the clear value and the vertically mirrored location.
    const VitaGraphicsVertex vertices[] = {
        {.x = width * 0.10f, .y = height * 0.12f, .z = 0.25f, .reciprocal_w = 1, .diffuse = 0xffffffff},
        {.x = width * 0.55f, .y = height * 0.12f, .z = 0.25f, .reciprocal_w = 1, .diffuse = 0xffffffff},
        {.x = width * 0.30f, .y = height * 0.45f, .z = 0.25f, .reciprocal_w = 1, .diffuse = 0xffffffff},
    };
    if (!vita_graphics_target_begin(target, width, height)) return;
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_ALWAYS);
    glClearDepthf(0.875f);
    glClear(GL_DEPTH_BUFFER_BIT);
    bind_vertices(graphics, vertices, width, height, 0, 0, 0, NULL);
    prepare_color_draw();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFlush();
    vita_graphics_target_end();
    GLint bound;
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glBindTexture(GL_TEXTURE_2D, target->depth_view);
    const SceGxmTexture *alias = vglGetGxmTexture(GL_TEXTURE_2D);
    if (alias) {
        fprintf(log, "depth_alias size=%ux%u format=0x%x backing=%u\n", sceGxmTextureGetWidth(alias),
            sceGxmTextureGetHeight(alias), (unsigned)sceGxmTextureGetFormat(alias), sceGxmTextureGetData(alias) != NULL);
    }
    glBindTexture(GL_TEXTURE_2D, bound);
    const VitaDepthPoint points[] = {{width * 3 / 10, height / 4}, {width * 3 / 10, height * 3 / 4},
        {width * 9 / 10, height / 2}, {UINT16_MAX, 0}};
    uint16_t gpu[4] = {0}, cpu[3] = {0};
    const bool gpu_ok = sample_depth_atlas(target, width, height, points, gpu, 4);
    const bool cpu_ok = sample_depth_cpu(target, width, height, points, cpu, 3);
    for (unsigned way = 0; way < 2 && !target->depth_verified; ++way) {
        const uint16_t *values = way ? cpu : gpu;
        if (!(way ? cpu_ok : gpu_ok && gpu[3] == 4660) || values[2] < 57000 || values[2] > 57800) continue;
        for (unsigned side = 0; side < 2; ++side) {
            if (values[side] >= 16200 && values[side] <= 16600 && values[1 - side] >= 57000) {
                target->depth_verified = true;
                target->depth_cpu = way != 0;
                target->depth_invert_y = side != 0;
                break;
            }
        }
    }
    fprintf(log, "depth_validation gpu=%u:%u,%u,%u,%u cpu=%u:%u,%u,%u usable=%u reader=%s flip_y=%u\n",
        gpu_ok, gpu[0], gpu[1], gpu[2], gpu[3], cpu_ok, cpu[0], cpu[1], cpu[2],
        target->depth_verified, target->depth_cpu ? "cpu" : "gpu", target->depth_invert_y);
    // The program puts 4660 into the fourth point. Without it the stored one does not work here: the next start compiles again.
    if (depth_pair_hash && !(gpu_ok && gpu[3] == 4660)) {
        fputs("graphics_depth_pair=rejected\n", log);
        forget_shader_pair(depth_pair_hash);
        depth_pair_hash = 0;
    }
    if (linear && target->depth_verified && !target->depth_cpu && open_packed_depth(log)) {
        uint16_t reference[4], packed[4];
        uint64_t wait_submission = 0, wait_fence = 0;
        VitaDepthFrame frame = {.count = 4};
        atomic_init(&frame.status, 0);
        memcpy(frame.points, points, sizeof(points));
        const bool calibrated = sample_depth_atlas(target, width, height, points, reference, 4)
            && reference[3] == 4660 && vita_graphics_depth_submit(target, width, height, &frame)
            && vita_graphics_depth_collect(&frame, packed, &wait_submission, &wait_fence)
            && !memcmp(reference, packed, sizeof(packed));
        target->depth_linear = calibrated;
        fprintf(log, "depth_linear_calibration result=%s fence=%" PRIu32
            " owner_us=%" PRIu64 " cpu_fence_us=%" PRIu64 "\n",
            calibrated ? "PASS" : "FAIL", frame.packed_fence, frame.elapsed, wait_fence);
    }
    if (vita_graphics_target_begin(target, width, height)) {
        glClearColor(0, 0, 0, 1);
        glClearDepthf(1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        vita_graphics_target_end();
    }
}

bool vita_graphics_depth_sample(const VitaGraphicsTarget *target, unsigned width, unsigned height,
    const VitaDepthPoint *points, uint16_t *depth, unsigned count)
{
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_DEPTH_SAMPLE, .target = target,
            .width = width, .height = height, .depth_points = points, .depth_values = depth, .count = count,
            .caller = (uintptr_t)__builtin_return_address(0)});
    }
    return target->depth_cpu ? sample_depth_cpu(target, width, height, points, depth, count)
        : sample_depth_atlas(target, width, height, points, depth, count);
}
#endif

bool vita_graphics_target_begin(const VitaGraphicsTarget *target, unsigned width, unsigned height)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_TARGET_BEGIN, .target = target, .width = width, .height = height});
    }
    if (incremental_raster_state) invalidate_draw_cache();
#endif
    glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
    if (target->wide) glViewport(0, 0, target->pixel_width, target->pixel_height);
    else glViewport(0, 0, width, height);
    return glGetError() == GL_NO_ERROR;
}

#if VITA_GOG_RACE_PLAY
// Flicker watch (diagnostic): a 160 × 120 grid of background-color samples per
// image. A hole is a cell that shows the background in one or two images but not
// in the images before and after; a ghost is the opposite.
enum {
    WATCH_WIDTH = 640, WATCH_HEIGHT = 480, WATCH_STEP = 4, WATCH_COLS = WATCH_WIDTH / WATCH_STEP,
    WATCH_ROWS = WATCH_HEIGHT / WATCH_STEP, WATCH_CELLS = WATCH_COLS * WATCH_ROWS, WATCH_RING = 4,
    WATCH_LOG_CELLS = 8, WATCH_LARGE_CELLS = 48, WATCH_SAVE_CELLS = 200, WATCH_SAVES = 16, WATCH_MARGIN = 40,
};
static bool watch_enabled, watch_rgb_valid, watch_was_active;
static uint32_t watch_rgb;
static atomic_uint watch_active, watch_progress, watch_race_frame;
static atomic_int watch_lap;
static uint8_t *watch_pixels[WATCH_RING];
static uint8_t watch_mask[WATCH_RING][WATCH_CELLS];
static unsigned watch_frame[WATCH_RING];
static unsigned watch_run, watch_frames, watch_saves, watch_last_save, watch_events[2][2], watch_large[2][2];
static uint64_t watch_cost_sum, watch_cost_max, watch_session, watch_sky_sum;
// The render thread writes only to its own file: the race log is not safe for
// writes from two threads (08.32 showed interleaved lines).
static FILE *watch_log;

void vita_graphics_flicker_watch_enable(FILE *log)
{
    watch_session = sceKernelGetSystemTimeWide();
    char path[96];
    snprintf(path, sizeof(path), "uma0:/Transfer/SW_RACER/racer-flicker-%" PRIu64 ".txt", watch_session);
    watch_log = fopen(path, "w");
    if (!watch_log) {
        snprintf(path, sizeof(path), "ux0:/data/racer-flicker-%" PRIu64 ".txt", watch_session);
        watch_log = fopen(path, "w");
    }
    watch_enabled = watch_log != NULL;
    fprintf(log, "flicker_watch_file status=%s path=%s\n", watch_log ? "open" : "error", path);
}

void vita_graphics_flicker_watch_note(bool active, int lap, unsigned progress_bp, unsigned race_frame)
{
    atomic_store_explicit(&watch_lap, lap, memory_order_relaxed);
    atomic_store_explicit(&watch_progress, progress_bp, memory_order_relaxed);
    atomic_store_explicit(&watch_race_frame, race_frame, memory_order_relaxed);
    atomic_store_explicit(&watch_active, active, memory_order_release);
}

typedef struct {
    unsigned cells, total, x0, y0, x1, y1;
} WatchSpot;

// Largest 4-connected group of flagged cells.
static WatchSpot watch_largest(uint8_t *flags)
{
    static uint16_t queue[WATCH_CELLS];
    WatchSpot best = {0};
    for (unsigned start = 0; start < WATCH_CELLS; ++start) {
        if (flags[start] != 1) continue;
        WatchSpot spot = {.x0 = WATCH_COLS, .y0 = WATCH_ROWS};
        unsigned head = 0, tail = 0;
        queue[tail++] = (uint16_t)start;
        flags[start] = 2;
        while (head < tail) {
            const unsigned cell = queue[head++], x = cell % WATCH_COLS, y = cell / WATCH_COLS;
            ++spot.cells;
            if (x < spot.x0) spot.x0 = x;
            if (x > spot.x1) spot.x1 = x;
            if (y < spot.y0) spot.y0 = y;
            if (y > spot.y1) spot.y1 = y;
            const unsigned next[4] = {x ? cell - 1 : cell, x + 1 < WATCH_COLS ? cell + 1 : cell,
                y ? cell - WATCH_COLS : cell, y + 1 < WATCH_ROWS ? cell + WATCH_COLS : cell};
            for (unsigned i = 0; i < 4; ++i) {
                if (flags[next[i]] != 1) continue;
                flags[next[i]] = 2;
                queue[tail++] = (uint16_t)next[i];
            }
        }
        best.total += spot.cells;
        if (spot.cells > best.cells) {
            const unsigned total = best.total;
            best = spot;
            best.total = total;
        }
    }
    return best;
}

// Writes the images of one event side by side, cut to the event area.
static void watch_save(FILE *log, unsigned first, unsigned panels, const WatchSpot *spot, unsigned id)
{
    int left = (int)(spot->x0 * WATCH_STEP) - WATCH_MARGIN, top = (int)(spot->y0 * WATCH_STEP) - WATCH_MARGIN;
    int right = (int)((spot->x1 + 1) * WATCH_STEP) + WATCH_MARGIN, bottom = (int)((spot->y1 + 1) * WATCH_STEP) + WATCH_MARGIN;
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > WATCH_WIDTH) right = WATCH_WIDTH;
    if (bottom > WATCH_HEIGHT) bottom = WATCH_HEIGHT;
    const unsigned width = (unsigned)(right - left), height = (unsigned)(bottom - top), gap = 4;
    const unsigned strip = panels * width + (panels - 1) * gap;
    uint8_t *image = malloc((size_t)strip * height * 3);
    if (!image) {
        fputs("flicker_watch_error=save_allocation\n", log);
        return;
    }
    memset(image, 255, (size_t)strip * height * 3);
    for (unsigned p = 0; p < panels; ++p) {
        const uint8_t *source = watch_pixels[(first + p) % WATCH_RING];
        for (unsigned y = 0; y < height; ++y) {
            const uint8_t *row = source + 4 * ((size_t)(WATCH_HEIGHT - 1 - (top + (int)y)) * WATCH_WIDTH + (unsigned)left);
            uint8_t *out = image + 3 * ((size_t)y * strip + p * (width + gap));
            for (unsigned x = 0; x < width; ++x) {
                out[3 * x] = row[4 * x];
                out[3 * x + 1] = row[4 * x + 1];
                out[3 * x + 2] = row[4 * x + 2];
            }
        }
    }
    char path[128];
    snprintf(path, sizeof(path), "uma0:/Transfer/SW_RACER/racer-flicker-%" PRIu64 "-%02u.ppm", watch_session, id);
    FILE *file = fopen(path, "wb");
    if (!file) {
        snprintf(path, sizeof(path), "ux0:/data/racer-flicker-%" PRIu64 "-%02u.ppm", watch_session, id);
        file = fopen(path, "wb");
    }
    bool saved = false;
    if (file) {
        saved = fprintf(file, "P6\n%u %u\n255\n", strip, height) > 0
            && fwrite(image, 1, (size_t)strip * height * 3, file) == (size_t)strip * height * 3;
        saved = fclose(file) == 0 && saved;
    }
    fprintf(log, "flicker_watch_saved id=%u status=%s panels=%u crop=%d,%d,%d,%d path=%s\n",
        id, saved ? "saved" : "write_error", panels, left, top, right, bottom, path);
    free(image);
}

static void watch_summary(FILE *log, const char *kind)
{
    fprintf(log, "flicker_watch_%s frames=%u cost_avg_us=%" PRIu64 " cost_max_us=%" PRIu64
        " sky_avg_cells=%" PRIu64 " hole1=%u hole2=%u ghost1=%u ghost2=%u large_hole1=%u large_hole2=%u"
        " large_ghost1=%u large_ghost2=%u saves=%u\n", kind, watch_frames,
        watch_frames ? watch_cost_sum / watch_frames : 0, watch_cost_max, watch_frames ? watch_sky_sum / watch_frames : 0,
        watch_events[0][0], watch_events[0][1], watch_events[1][0], watch_events[1][1],
        watch_large[0][0], watch_large[0][1], watch_large[1][0], watch_large[1][1], watch_saves);
    fflush(log);
}

static void flicker_watch(FILE *log, const VitaGraphicsTarget *target, unsigned width, unsigned height)
{
    const bool active = atomic_load_explicit(&watch_active, memory_order_acquire);
    if (!active || !watch_rgb_valid || width != WATCH_WIDTH || height != WATCH_HEIGHT) {
        if (watch_was_active) watch_summary(log, "summary");
        watch_was_active = false;
        watch_run = 0;
        return;
    }
    if (!watch_was_active) {
        fprintf(log, "flicker_watch_begin rgb=%06" PRIx32 " session=%" PRIu64 "\n", watch_rgb, watch_session);
        watch_was_active = true;
    }
    const unsigned slot = watch_run % WATCH_RING;
    if (!watch_pixels[slot] && !(watch_pixels[slot] = malloc(4 * WATCH_WIDTH * WATCH_HEIGHT))) {
        fputs("flicker_watch_error=allocation\n", log);
        watch_enabled = false;
        return;
    }
    const uint64_t start = sceKernelGetProcessTimeWide();
    GLint framebuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
    glReadPixels(0, 0, WATCH_WIDTH, WATCH_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, watch_pixels[slot]);
    const GLenum error = glGetError();
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    if (error != GL_NO_ERROR) {
        fprintf(log, "flicker_watch_error=readback gl_error=%x\n", error);
        watch_run = 0;
        return;
    }
    const uint8_t red = (uint8_t)(watch_rgb >> 16), green = (uint8_t)(watch_rgb >> 8), blue = (uint8_t)watch_rgb;
    uint8_t *mask = watch_mask[slot];
    unsigned sky = 0;
    for (unsigned row = 0; row < WATCH_ROWS; ++row) {
        const unsigned y = WATCH_HEIGHT - 1 - (row * WATCH_STEP + WATCH_STEP / 2);
        const uint8_t *line = watch_pixels[slot] + 4 * (size_t)y * WATCH_WIDTH;
        for (unsigned col = 0; col < WATCH_COLS; ++col) {
            const uint8_t *pixel = line + 4 * (col * WATCH_STEP + WATCH_STEP / 2);
            const bool background = pixel[0] == red && pixel[1] == green && pixel[2] == blue;
            mask[row * WATCH_COLS + col] = background;
            sky += background;
        }
    }
    // Cost of the stall this diagnostic adds to every watched image (readback and grid).
    const uint64_t cost = sceKernelGetProcessTimeWide() - start;
    watch_cost_sum += cost;
    if (cost > watch_cost_max) watch_cost_max = cost;
    watch_frame[slot] = atomic_load_explicit(&watch_race_frame, memory_order_relaxed);
    watch_sky_sum += sky;
    ++watch_frames;
    ++watch_run;
    // span 1: A B C, span 2: A B B C (newest image is C).
    static uint8_t flags[2][WATCH_CELLS];
    for (unsigned span = 1; span <= 2 && watch_run >= span + 2; ++span) {
        const unsigned c = (watch_run - 1) % WATCH_RING, a = (watch_run - 1 - span - 1) % WATCH_RING;
        const unsigned b0 = (a + 1) % WATCH_RING, b1 = (a + span) % WATCH_RING;
        for (unsigned i = 0; i < WATCH_CELLS; ++i) {
            const bool outer = watch_mask[a][i], last = watch_mask[c][i];
            const bool inner = watch_mask[b0][i], inner_last = watch_mask[b1][i];
            flags[0][i] = inner && inner_last && !outer && !last;
            flags[1][i] = !inner && !inner_last && outer && last;
        }
        for (unsigned kind = 0; kind < 2; ++kind) {
            const WatchSpot spot = watch_largest(flags[kind]);
            if (spot.cells < WATCH_LOG_CELLS) continue;
            ++watch_events[kind][span - 1];
            watch_large[kind][span - 1] += spot.cells >= WATCH_LARGE_CELLS;
            fprintf(log, "flicker_watch_event kind=%s span=%u cells=%u total=%u box=%u,%u,%u,%u race_frame=%u"
                " lap=%d progress_bp=%u sky=%u\n", kind ? "ghost" : "hole", span, spot.cells, spot.total,
                spot.x0 * WATCH_STEP, spot.y0 * WATCH_STEP, (spot.x1 + 1) * WATCH_STEP, (spot.y1 + 1) * WATCH_STEP,
                watch_frame[b0], atomic_load_explicit(&watch_lap, memory_order_relaxed),
                atomic_load_explicit(&watch_progress, memory_order_relaxed), sky);
            if (spot.cells >= WATCH_SAVE_CELLS && watch_saves < WATCH_SAVES && (!watch_last_save || watch_frames > watch_last_save + 8)) {
                watch_last_save = watch_frames;
                watch_save(log, a, span + 2, &spot, ++watch_saves);
            }
        }
    }
    if (watch_frames % 300 == 0) watch_summary(log, "progress");
}

bool vita_graphics_clear_race_color(const VitaGraphicsTarget *target, uint32_t rgb)
{
    if (render_thread_producer())
        return render_thread_run((RenderCommand){.operation = RENDER_TARGET_CLEAR, .target = target, .first_element = rgb});
    GLint bound = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    if ((GLuint)bound != target->framebuffer || !bound) return false;
    GLfloat previous[4] = {0, 0, 0, 1};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, previous);
    glClearColor((rgb >> 16) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(previous[0], previous[1], previous[2], previous[3]);
    invalidate_draw_cache();
    watch_rgb = rgb;
    watch_rgb_valid = true;
    return glGetError() == GL_NO_ERROR;
}

bool vita_graphics_clear_active_target(void)
{
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_TARGET_CLEAR});
    }
    glDepthMask(GL_TRUE);
    glClearDepthf(1);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    invalidate_draw_cache();
    return glGetError() == GL_NO_ERROR;
}
#endif

bool vita_graphics_target_end(void)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_TARGET_END});
    }
#endif
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return glGetError() == GL_NO_ERROR;
}

bool vita_graphics_target_present(const VitaGraphics *graphics, FILE *log, const VitaGraphicsTarget *target,
    unsigned width, unsigned height)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_PRESENT, .graphics = graphics, .log = log, .target = target,
            .width = width, .height = height, .side_strips = vita_graphics_side_strips_black()});
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (render_audit) render_audit->count = 0;
    if (watch_enabled) flicker_watch(watch_log, target, width, height);
    note_invisible_picture(log, target);
#endif
    // The wide target covers the whole screen; a reduced render size is stretched to
    // it (its ratio differs from 960:544 by under one percent).
    const bool strips = present_strips_known ? present_strips : vita_graphics_side_strips_black();
    present_strips_known = false;
    bool shown = target->wide ? present_texture(graphics, target->color, graphics->width, graphics->height, true,
            strips ? VITA_WIDE_OFFSET / VITA_WIDE_VIRTUAL_WIDTH : 0)
        : present_texture(graphics, target->color, width, height, true, 0);
    if (!shown) {
        fputs("error=present_d3d_render_target\n", log);
    }
    return shown;
}

#if VITA_GOG_HUD_CAPTURE
void vita_graphics_hud_backdrop(void)
{
    glClearColor(0.125f, 0.125f, 0.125f, 1.0f);
    glDepthMask(GL_TRUE);
    glClearDepthf(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glClearColor(0, 0, 0, 1);
}
#endif

#if VITA_GOG_HUD_CAPTURE || VITA_GOG_RACE_PLAY
static void capture_target(FILE *log, const VitaGraphicsTarget *target,
    unsigned width, unsigned height, const char *name, const char *mode, unsigned frame)
{
    if (target->wide) {
        width = target->pixel_width;
        height = target->pixel_height;
    }
    const size_t count = (size_t)width * height;
    uint8_t *pixels = malloc(4 * count);
    if (!pixels) {
        fputs("hud_capture_error=allocation\n", log);
        return;
    }
    GLint framebuffer;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    const GLenum error = glGetError();
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    char path[128];
    snprintf(path, sizeof(path), "uma0:/Transfer/SW_RACER/%s.ppm", name);
    FILE *image = error == GL_NO_ERROR ? fopen(path, "wb") : NULL;
    if (!image && error == GL_NO_ERROR && !mode) {
        snprintf(path, sizeof(path), "ux0:/data/%s.ppm", name);
        image = fopen(path, "wb");
    }
    if (image) {
        for (size_t i = 0; i < count; ++i) {
            pixels[3 * i] = pixels[4 * i];
            pixels[3 * i + 1] = pixels[4 * i + 1];
            pixels[3 * i + 2] = pixels[4 * i + 2];
        }
        const size_t stride = 3 * width;
        bool saved = fprintf(image, "P6\n%u %u\n255\n", width, height) > 0;
        for (unsigned y = height; saved && y > 0; --y) {
            saved = fwrite(pixels + (y - 1) * stride, 1, stride, image) == stride;
        }
        saved = fclose(image) == 0 && saved;
        if (mode) fprintf(log, "hud_capture=%s mode=%s frame=%u path=%s\n", saved ? "saved" : "write_error", mode, frame, path);
        else fprintf(log, "gpu_capture=%s path=%s\n", saved ? "saved" : "write_error", path);
    } else {
        if (mode) fprintf(log, "hud_capture_error=open_or_readback frame=%u gl_error=%x\n", frame, error);
        else fprintf(log, "gpu_capture_error=open_or_readback name=%s gl_error=%x\n", name, error);
    }
    free(pixels);
}
#endif

#if VITA_GOG_HUD_CAPTURE
void vita_graphics_target_capture(FILE *log, const VitaGraphicsTarget *target,
    unsigned width, unsigned height, const char *mode, unsigned frame)
{
    char name[64];
    snprintf(name, sizeof(name), "racer-hud-0225-%s-%02u", mode, frame);
    capture_target(log, target, width, height, name, mode, frame);
}
#endif

#if VITA_GOG_RACE_PLAY
void vita_graphics_set_vsync(FILE *log, bool enabled)
{
    if (render_thread_producer()) {
        render_thread_run((RenderCommand){.operation = RENDER_VSYNC, .log = log, .count = enabled});
        return;
    }
    const bool effective = enabled && !gpu_timing_no_vblank();
    vglWaitVblankStart(effective ? GL_TRUE : GL_FALSE);
    fprintf(log, "video_vita_vsync saved=%u effective=%u\n", (unsigned)enabled, (unsigned)effective);
}

// The number all photos of a session share in their names.
static uint64_t photo_session(void)
{
    static uint64_t session;
    if (!session) session = sceKernelGetSystemTimeWide();
    return session;
}

static void photograph_unseen(FILE *log, const VitaGraphicsTarget *target)
{
    const unsigned width = target->pixel_width, height = target->pixel_height;
    uint16_t *const photo = malloc(UNSEEN_WIDTH * UNSEEN_HEIGHT * sizeof(*photo));
    uint8_t *const pixels = photo && target->wide && width && height ? malloc((size_t)4 * width * height) : NULL;
    if (!pixels) {
        fprintf(log, "invisible_draw_photo_error=%s\n", target->wide ? "memory" : "target");
        free(photo);
        unseen.spacing = 0;
        return;
    }
    GLint framebuffer;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    for (unsigned y = 0; y < UNSEEN_HEIGHT; ++y) {
        for (unsigned x = 0; x < UNSEEN_WIDTH; ++x) {
            const uint8_t *const at = pixels + 4 * ((size_t)(y * height / UNSEEN_HEIGHT) * width + x * width / UNSEEN_WIDTH);
            photo[y * UNSEEN_WIDTH + x] = (uint16_t)((at[0] >> 3) << 11 | (at[1] >> 2) << 5 | at[2] >> 3);
        }
    }
    free(pixels);
    unseen.photo[unseen.photos++] = photo;
}

static void save_unseen_photos(FILE *log)
{
    unsigned saved = 0, waiting = 0;
    for (unsigned i = 0; i < unseen.photos; ++i) {
        uint16_t *const photo = unseen.photo[i];
        if (!photo) continue;
        ++waiting;
        unseen.photo[i] = NULL;
        char path[128];
        snprintf(path, sizeof(path), "uma0:/Transfer/SW_RACER/racer-original-%" PRIu64 "-%04u.ppm", photo_session(),
            UNSEEN_FIRST_PHOTO + i);
        FILE *const image = fopen(path, "wb");
        bool good = image && fprintf(image, "P6\n%u %u\n255\n", UNSEEN_WIDTH, UNSEEN_HEIGHT) > 0;
        for (unsigned y = UNSEEN_HEIGHT; good && y > 0; --y) {
            uint8_t row[3 * UNSEEN_WIDTH];
            for (unsigned x = 0; x < UNSEEN_WIDTH; ++x) {
                const uint16_t color = photo[(y - 1) * UNSEEN_WIDTH + x];
                row[3 * x] = (uint8_t)((color >> 11) * 255 / 31);
                row[3 * x + 1] = (uint8_t)((color >> 5 & 63) * 255 / 63);
                row[3 * x + 2] = (uint8_t)((color & 31) * 255 / 31);
            }
            good = fwrite(row, 1, sizeof(row), image) == sizeof(row);
        }
        good = (!image || fclose(image) == 0) && good;
        saved += good;
        free(photo);
    }
    if (waiting) fprintf(log, "invisible_draw_photos=saved count=%u of=%u first=%u\n", saved, waiting, UNSEEN_FIRST_PHOTO);
}

void vita_graphics_capture_frame(FILE *log, const VitaGraphicsTarget *target,
    unsigned width, unsigned height, unsigned frame)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        render_thread_run((RenderCommand){.operation = RENDER_CAPTURE, .log = log, .target = target, .width = width,
            .height = height, .count = frame});
        return;
    }
#endif
    char name[64];
    snprintf(name, sizeof(name), "racer-original-%" PRIu64 "-%04u", photo_session(), frame);
    report_audit_frame(log, frame);
    capture_target(log, target, width, height, name, NULL, frame);
    if (shader_photo_pairs && frame >= 9501 && frame <= 9599) shader_uber_frame = true;
    else if (shader_photo_pairs && frame >= 9601 && frame <= 9699) shader_uber_frame = false;
}

bool vita_graphics_shader_photo_pairs(void)
{
    return shader_photo_pairs;
}
#endif

static GLenum blend_factor(unsigned mode)
{
    static const GLenum factors[] = {GL_ONE, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
        GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR,
        GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE};
    return mode < sizeof(factors) / sizeof(factors[0]) ? factors[mode] : GL_ONE;
}

static GLenum wrap_mode(unsigned mode)
{
    return mode == 1 ? GL_REPEAT : mode == 2 ? GL_MIRRORED_REPEAT : GL_CLAMP_TO_EDGE;
}

#if VITA_GOG_TRACK_CACHE
enum { TRACK_FACES = 4096, TRACK_RANGE = 32768, TRACK_POOL = 2 * TRACK_RANGE };

typedef struct {
    uint32_t mesh, face, material;
    unsigned count, frame, offset;
    bool resident;
    VitaGraphicsVertex xyz[TRACK_FACE_VERTICES];
} TrackSlot;

static TrackSlot track_slots[TRACK_FACES];
static GLuint track_buffer;
static unsigned static_end, stream_end = TRACK_RANGE;

static bool same_track_vertices(const TrackSlot *slot, const VitaGraphicsVertex *vertices)
{
    for (unsigned i = 0; i < slot->count; ++i) {
        const VitaGraphicsVertex *a = &slot->xyz[i], *b = &vertices[i];
        if (!(fabsf(a->x - b->x) <= 0.004f && fabsf(a->y - b->y) <= 0.004f
                && fabsf(a->z - b->z) <= 0.004f)
            || a->diffuse != b->diffuse || a->u != b->u || a->v != b->v) {
            return false;
        }
    }
    return true;
}

static TrackSlot *find_track_face(const TrackSpan *face, const TrackDraw *draw)
{
    const uint32_t id = (face->mesh * UINT32_C(0x9e3779b9)) ^ (face->face * UINT32_C(0x85ebca6b))
        ^ face->material;
    const unsigned hash = (id ^ (id >> 16)) % TRACK_FACES;
    const VitaGraphicsVertex *data = draw->world + face->first;
    for (unsigned n = 0; n < 4; ++n) {
        TrackSlot *entry = &track_slots[(hash + n) % TRACK_FACES];
        if (!entry->count) {
            entry->mesh = face->mesh;
            entry->face = face->face;
            entry->material = face->material;
            entry->count = face->count;
            entry->frame = draw->frame;
            memcpy(entry->xyz, data, face->count * sizeof(*data));
            return NULL;
        }
        if (entry->mesh == face->mesh && entry->face == face->face && entry->material == face->material
            && entry->count == face->count && same_track_vertices(entry, data)) {
            return entry->frame != draw->frame ? entry : NULL;
        }
    }
    return NULL;
}

static bool draw_track(const VitaGraphics *graphics, const TrackDraw *draw, const VitaGraphicsVertex *vertices,
    const uint16_t *indices)
{
    const uint64_t started = sceKernelGetProcessTimeWide();
    TrackSlot *selected[TRACK_DRAW_VERTICES / 3];
    unsigned selected_count = 0;
    for (unsigned i = 0; i < draw->spans; ++i) {
        selected[i] = find_track_face(&draw->span[i], draw);
        selected_count += selected[i] != NULL;
    }
    if (!selected_count) {
        return false;
    }
    if (!track_buffer) {
        glGenBuffers(1, &track_buffer);
        glBindBuffer(GL_ARRAY_BUFFER, track_buffer);
        glBufferData(GL_ARRAY_BUFFER, TRACK_POOL * sizeof(VitaGraphicsVertex), NULL, GL_DYNAMIC_DRAW);
        if (!track_buffer || glGetError() != GL_NO_ERROR) {
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glDeleteBuffers(1, &track_buffer);
            track_buffer = 0;
            return false;
        }
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, track_buffer);
    }
    if (TRACK_POOL - stream_end < draw->vertices) {
        // The static part is append-only. Reuse streaming space only after all
        // preceding draws have finished reading it.
        glFinish();
        stream_end = TRACK_RANGE;
    }
    VitaGraphicsVertex *mapped = glMapBuffer(GL_ARRAY_BUFFER, GL_WRITE_ONLY);
    if (!mapped) {
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        return false;
    }
    uint16_t vertex_map[TRACK_DRAW_VERTICES], remapped[TRACK_DRAW_INDICES];
    memset(vertex_map, 0xff, draw->vertices * sizeof(*vertex_map));
    unsigned reused = 0, uploads = 0, cached_count = 0;
    for (unsigned i = 0; i < draw->spans; ++i) {
        TrackSlot *entry = selected[i];
        if (!entry) {
            continue;
        }
        if (!entry->resident) {
            if (TRACK_RANGE - static_end < entry->count) {
                continue;
            }
            entry->offset = static_end;
            static_end += entry->count;
            memcpy(mapped + entry->offset, entry->xyz, entry->count * sizeof(entry->xyz[0]));
            entry->resident = true;
            ++uploads;
        } else {
            ++reused;
        }
        cached_count += entry->count;
        for (unsigned j = 0; j < entry->count; ++j) {
            vertex_map[draw->span[i].first + j] = entry->offset + j;
        }
    }
    for (unsigned i = 0; i < draw->vertices; ++i) {
        if (vertex_map[i] == UINT16_MAX) {
            vertex_map[i] = (uint16_t)stream_end;
            mapped[stream_end++] = vertices[i];
        }
    }
    glUnmapBuffer(GL_ARRAY_BUFFER);
    if (!cached_count) {
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        return false;
    }
    for (unsigned i = 0; i < draw->indices; ++i) {
        remapped[i] = vertex_map[indices[i]];
    }
    const float *m = draw->view.matrix;
    const float rows[] = {m[0], m[3], m[6], m[9], m[1], m[4], m[7], m[10], m[2], m[5], m[8], m[11]};
    const float projection[] = {draw->view.focal, draw->view.center[0], draw->view.center[1], draw->near};
    set_color_uniform1(CU_TRACK_WORLD, 1);
    set_color_uniform(CU_TRACK_ROWS, rows);
    set_color_uniform(CU_TRACK_PROJECTION, projection);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(VitaGraphicsVertex), NULL);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(VitaGraphicsVertex),
        (const void *)offsetof(VitaGraphicsVertex, diffuse));
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(VitaGraphicsVertex),
        (const void *)offsetof(VitaGraphicsVertex, u));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    prepare_color_draw();
    glDrawElements(GL_TRIANGLES, draw->indices, GL_UNSIGNED_SHORT, remapped);
    set_color_uniform1(CU_TRACK_WORLD, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    track_cache_graphics_stats(reused, uploads, cached_count, sceKernelGetProcessTimeWide() - started);
    return true;
}

void vita_graphics_track_close(void)
{
    if (track_buffer) {
        glDeleteBuffers(1, &track_buffer);
        track_buffer = 0;
    }
}
#endif

#if VITA_GOG_RACE_PLAY
static unsigned draw_raster_updates;

unsigned vita_graphics_render_raster_updates(void)
{
    const unsigned count = draw_raster_updates;
    draw_raster_updates = 0;
    return count;
}
#endif

static void draw_raster_state(const VitaGraphicsState *state, const VitaGraphicsState *last)
{
    if (!last || state->depth_test != last->depth_test || state->depth_func != last->depth_func) {
#if VITA_GOG_RACE_PLAY
        ++draw_raster_updates;
#endif
        if (state->depth_test) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(state->depth_func >= 1 && state->depth_func <= 8
                ? GL_NEVER + state->depth_func - 1 : GL_LEQUAL);
        } else {
            glDisable(GL_DEPTH_TEST);
        }
    }
    if (!last || state->depth_write != last->depth_write) {
#if VITA_GOG_RACE_PLAY
        ++draw_raster_updates;
#endif
        glDepthMask(state->depth_write);
    }
    if (!last || state->blend != last->blend || state->src_blend != last->src_blend || state->dst_blend != last->dst_blend) {
#if VITA_GOG_RACE_PLAY
        ++draw_raster_updates;
#endif
        if (state->blend) {
            glEnable(GL_BLEND);
            if (state->src_blend == 12 || state->src_blend == 13) {
                glBlendFunc(state->src_blend == 12 ? GL_SRC_ALPHA : GL_ONE_MINUS_SRC_ALPHA,
                    state->src_blend == 12 ? GL_ONE_MINUS_SRC_ALPHA : GL_SRC_ALPHA);
            } else {
                glBlendFunc(blend_factor(state->src_blend), blend_factor(state->dst_blend));
            }
        } else {
            glDisable(GL_BLEND);
        }
    }
    if (!last || state->cull != last->cull) {
#if VITA_GOG_RACE_PLAY
        ++draw_raster_updates;
#endif
        if (state->cull == 2 || state->cull == 3) {
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
            glFrontFace(state->cull == 2 ? GL_CCW : GL_CW);
        } else {
            glDisable(GL_CULL_FACE);
        }
    }
    if (state->texture && (!last || state->texture != last->texture || state->address_u != last->address_u
        || state->address_v != last->address_v || state->min_filter != last->min_filter || state->mag_filter != last->mag_filter)) {
#if VITA_GOG_RACE_PLAY
        ++draw_raster_updates;
#endif
        glActiveTexture(GL_TEXTURE0);
#if VITA_GOG_RACE_PLAY
        glBindTexture(GL_TEXTURE_2D, render_thread_texture_name(state->texture));
#else
        glBindTexture(GL_TEXTURE_2D, state->texture);
#endif
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_mode(state->address_u));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_mode(state->address_v));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, state->min_filter == 2 ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, state->mag_filter == 2 ? GL_LINEAR : GL_NEAREST);
    }
}

static void draw_state(const VitaGraphicsState *state)
{
#if VITA_GOG_RACE_PLAY
    if (cache_graphics_state) {
        ++draw_cache.raster_calls;
        if (draw_cache.raster_valid && !memcmp(state, &draw_cache.raster, sizeof(*state))) {
            ++draw_cache.raster_hits;
            return;
        }
        const VitaGraphicsState *last = incremental_raster_state && draw_cache.raster_valid ? &draw_cache.raster : NULL;
        draw_raster_state(state, last);
        draw_cache.raster = *state;
        draw_cache.raster_valid = true;
        return;
    }
#endif
    draw_raster_state(state, NULL);
}

#if VITA_GOG_RACE_PLAY
void vita_graphics_release_mesh(VitaRetainedMesh *mesh)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        render_thread_release_mesh(mesh, (uintptr_t)__builtin_return_address(0));
        return;
    }
#endif
    glDeleteBuffers(1, &mesh->vertices);
    glDeleteBuffers(1, &mesh->indices);
    glDeleteBuffers(1, &mesh->colors);
    *mesh = (VitaRetainedMesh){0};
}

static bool retain_vram_buffer(GLuint buffer, GLenum target, const void *data, uint32_t bytes)
{
    void *memory = vglAlloc(bytes, VGL_MEM_VRAM);
    if (!memory) return false;
    SceKernelMemBlockInfo info = {.size = sizeof(info)};
    resident_memblock_status = sceKernelGetMemBlockInfoByAddr(memory, &info);
    resident_memblock_type = info.type;
    if (resident_memblock_status < 0 || info.type != SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW) {
        vglFree(memory);
        return false;
    }
    memcpy(memory, data, bytes);
    glBindBuffer(target, buffer);
    // This allocation belongs to VitaGL. Deleting the buffer retires it after its last draw.
    vglBufferData(target, memory);
    glBindBuffer(target, 0);
    return true;
}

static bool draw_menu_sprite(const VitaGraphicsVertex *vertices, unsigned points, const uint16_t *indices, unsigned elements)
{
    if (!menu_sprite_cache || !points || points > SPRITE_POINTS || !elements || elements > SPRITE_INDICES) return false;
    const uint32_t stage = atomic_load_explicit(&game_stage, memory_order_acquire);
    if (stage != menu_sprite_stage) {
        clear_menu_sprites();
        menu_sprite_stage = stage;
    }
    if (stage & 0x100) return false;
    const size_t vertex_bytes = points * sizeof(*vertices);
    const size_t index_bytes = indices ? elements * sizeof(*indices) : 0;
    uint32_t hash = points * 31 + elements;
    for (unsigned i = 0; i < points; ++i) {
        uint32_t xy[2];
        memcpy(xy, &vertices[i].x, sizeof(xy));
        hash = ((hash ^ xy[0]) * UINT32_C(16777619) ^ xy[1]) * UINT32_C(16777619);
    }
    MenuSprite *sprite = &menu_sprites[hash % MENU_SPRITES];
    const bool same = sprite->hash == hash && sprite->points == points && sprite->elements == elements
        && sprite->indexed == (indices != NULL) && !memcmp(sprite->vertices, vertices, vertex_bytes)
        && (!index_bytes || !memcmp(sprite->indices, indices, index_bytes));
    if (!same) {
        free_menu_sprite(sprite);
        sprite->hash = hash;
        sprite->points = points;
        sprite->elements = elements;
        sprite->indexed = indices != NULL;
        memcpy(sprite->vertices, vertices, vertex_bytes);
        if (index_bytes) memcpy(sprite->indices, indices, index_bytes);
        return false;
    }
    if (!sprite->vertex_buffer) {
        glGenBuffers(1, &sprite->vertex_buffer);
        if (indices) glGenBuffers(1, &sprite->index_buffer);
        if (!sprite->vertex_buffer || (indices && !sprite->index_buffer)
            || !retain_vram_buffer(sprite->vertex_buffer, GL_ARRAY_BUFFER, sprite->vertices, vertex_bytes)
            || (indices && !retain_vram_buffer(sprite->index_buffer, GL_ELEMENT_ARRAY_BUFFER, sprite->indices, index_bytes))) {
            free_menu_sprite(sprite);
            return false;
        }
        ++sprite_uploads;
        sprite_bytes += vertex_bytes + index_bytes;
    } else {
        ++sprite_hits;
    }
    glBindBuffer(GL_ARRAY_BUFFER, sprite->vertex_buffer);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(*vertices), NULL);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(*vertices),
        (const void *)offsetof(VitaGraphicsVertex, diffuse));
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(*vertices), (const void *)offsetof(VitaGraphicsVertex, u));
    if (indices) {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sprite->index_buffer);
        prepare_color_draw();
        glDrawElements(GL_TRIANGLES, elements, GL_UNSIGNED_SHORT, NULL);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    } else {
        prepare_color_draw();
        glDrawArrays(GL_TRIANGLES, 0, elements);
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return true;
}

static bool upload_color_stream(GLuint buffer, const uint32_t *colors, unsigned count)
{
    const unsigned bytes = count * sizeof(*colors);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, bytes, colors, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    resident_dynamic_bytes += bytes;
    return glGetError() == GL_NO_ERROR;
}

static bool upload_mesh_colors(GLuint buffer, const VitaGraphicsVertex *vertices, unsigned count)
{
    if (count > MESH_COLOR_VERTICES) return false;
    uint32_t colors[MESH_COLOR_VERTICES];
    for (unsigned i = 0; i < count; ++i) colors[i] = vertices[i].diffuse;
    return upload_color_stream(buffer, colors, count);
}

bool vita_graphics_retain_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements)
{
    return vita_graphics_retain_colored_mesh(mesh, vertices, count, indices, elements, false);
}

bool vita_graphics_retain_static_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements)
{
    // CPU2 records a picture: it cannot wait for the render thread, but the buffers come in order before their first draw.
    if (render_thread_producer() && !render_thread_records_scene()) {
        // Admission may skip a guest group only after the resident buffers exist.
        return render_thread_run((RenderCommand){.operation = RENDER_MESH_RETAIN, .mesh = mesh,
            .vertices = vertices, .indices = indices, .vertex_count = count, .count = elements});
    }
    return vita_graphics_retain_mesh(mesh, vertices, count, indices, elements);
}

bool vita_graphics_retain_colored_mesh(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count,
    const uint16_t *indices, unsigned elements, bool colors)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_retain_mesh(mesh, vertices, count, indices, elements, colors, (uintptr_t)__builtin_return_address(0));
    }
#endif
    if (resident_vram && count <= RESIDENT_MODEL_VERTICES) {
        glGenBuffers(1, &mesh->vertices);
        glGenBuffers(1, &mesh->indices);
        glGenBuffers(1, &mesh->colors);
        if (mesh->vertices && mesh->indices && mesh->colors
            && retain_vram_buffer(mesh->vertices, GL_ARRAY_BUFFER, vertices, count * sizeof(*vertices))
            && retain_vram_buffer(mesh->indices, GL_ELEMENT_ARRAY_BUFFER, indices, elements * sizeof(*indices))
            && upload_mesh_colors(mesh->colors, vertices, count)) {
            mesh->count = elements;
            mesh->vertex_count = count;
            ++resident_uploaded;
            resident_upload_bytes += count * sizeof(*vertices) + elements * sizeof(*indices);
            return true;
        }
        ++resident_failed;
        vita_graphics_release_mesh(mesh);
    }
    glGenBuffers(1, &mesh->vertices);
    glGenBuffers(1, &mesh->indices);
    if (mesh->vertices && mesh->indices) {
        glBindBuffer(GL_ARRAY_BUFFER, mesh->vertices);
        glBufferData(GL_ARRAY_BUFFER, count * sizeof(*vertices), vertices, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh->indices);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, elements * sizeof(*indices), indices, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        bool color_ready = true;
        if (colors) {
            glGenBuffers(1, &mesh->colors);
            color_ready = mesh->colors && upload_mesh_colors(mesh->colors, vertices, count);
        }
        if (color_ready && glGetError() == GL_NO_ERROR) {
            mesh->count = elements;
            mesh->vertex_count = count;
            return true;
        }
    }
    vita_graphics_release_mesh(mesh);
    return false;
}

// These entry points are from the pinned VitaGL 2bdbe89 build. The same owner,
// render target, shader parameters, texture stamps and depth state serve both paths.
extern SceGxmContext *gxm_context;
extern GLboolean prim_is_non_native;
extern void scene_reset(void);
extern GLboolean _glDrawElements_CustomShadersIMPL(uint16_t *, GLsizei, uint32_t, uint32_t, SceGxmIndexSource);
static unsigned world_gxm_draws, world_gxm_fallbacks;
static uint64_t world_gxm_elements;

static bool draw_world_gxm(const VitaRetainedMesh *mesh, unsigned first, unsigned count)
{
    uint16_t *elements = glMapNamedBuffer(mesh->indices, GL_READ_ONLY);
    if (!elements || !gxm_context) {
        if (elements) glUnmapNamedBuffer(mesh->indices);
        ++world_gxm_fallbacks;
        return false;
    }

    scene_reset();
    const GLboolean old_primitive = prim_is_non_native;
    prim_is_non_native = GL_FALSE;
    const bool prepared = _glDrawElements_CustomShadersIMPL(elements + first, count, 0, 0,
        SCE_GXM_INDEX_SOURCE_INDEX_16BIT);
    const bool submitted = prepared && sceGxmDraw(gxm_context, SCE_GXM_PRIMITIVE_TRIANGLES,
        SCE_GXM_INDEX_FORMAT_U16, elements + first, count) >= 0;
    prim_is_non_native = old_primitive;
    glUnmapNamedBuffer(mesh->indices);
    if (submitted) {
        ++world_gxm_draws;
        world_gxm_elements += count;
    } else {
        ++world_gxm_fallbacks;
    }
    return submitted;
}

void vita_graphics_world_gpu_finish(void)
{
    if (render_thread_producer()) {
        render_thread_run((RenderCommand){.operation = RENDER_WORLD_GPU_FINISH});
    } else if (gxm_context && world_gxm_draws) {
        glFinish();
    }
}

void vita_graphics_world_gpu_report(FILE *log)
{
    vita_graphics_world_gpu_finish();
    fprintf(log, "world_gxm draws=%u fallback=%u elements=%" PRIu64 "\n",
        world_gxm_draws, world_gxm_fallbacks, world_gxm_elements);
    fprintf(log, "graphics_shader mode=%s variants=%u failed=%u switches=%u compile_us=%" PRIu64
        " cache_loaded=%u cache_stored=%u cache_rejected=%u\n",
        shader_uber ? "uber" : "variants", shader_variants_built, shader_variants_failed, shader_switches,
        shader_compile_us, shader_cache_loaded, shader_cache_stored, shader_cache_rejected);
}

static bool draw_retained_elements(const VitaRetainedMesh *mesh, const VitaGraphicsState *state,
    bool direct_gxm, unsigned first, unsigned count)
{
    if (render_audit) {
        const VitaGraphicsVertex *vertices = glMapNamedBuffer(mesh->vertices, GL_READ_ONLY);
        const uint16_t *indices = glMapNamedBuffer(mesh->indices, GL_READ_ONLY);
        const uint32_t *colors = mesh->colors ? glMapNamedBuffer(mesh->colors, GL_READ_ONLY) : NULL;
        if (vertices && indices) audit_draw(state, vertices, mesh->vertex_count, indices + first, count, colors, true);
        if (colors) glUnmapNamedBuffer(mesh->colors);
        if (indices) glUnmapNamedBuffer(mesh->indices);
        if (vertices) glUnmapNamedBuffer(mesh->vertices);
    }
    glBindBuffer(GL_ARRAY_BUFFER, mesh->vertices);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(VitaGraphicsVertex), NULL);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(VitaGraphicsVertex),
        (const void *)offsetof(VitaGraphicsVertex, u));
    if (mesh->colors) {
        glBindBuffer(GL_ARRAY_BUFFER, mesh->colors);
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(uint32_t), NULL);
        ++resident_draws;
    } else {
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(VitaGraphicsVertex),
            (const void *)offsetof(VitaGraphicsVertex, diffuse));
    }
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh->indices);
    prepare_color_draw();
    if (!direct_gxm || !draw_world_gxm(mesh, first, count)) {
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)(first * sizeof(uint16_t)));
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return glGetError() == GL_NO_ERROR;
}

static struct {
    VitaGraphicsState raster;
    VitaMeshProjection projection;
    bool active, valid, cache_was_enabled;
} mesh_batch;

bool vita_graphics_mesh_batch_begin(void)
{
    // Each batch is one continuous section of the opaque list. An asynchronous
    // producer has to leave graphics state with its existing context owner.
    if (render_thread_producer() || mesh_batch.active) return false;
    mesh_batch.active = true;
    mesh_batch.valid = false;
    mesh_batch.cache_was_enabled = cache_graphics_state;
    cache_graphics_state = true;
    invalidate_draw_cache();
    return true;
}

bool vita_graphics_mesh_batch_end(const VitaGraphics *graphics)
{
    if (!mesh_batch.active) return false;
    (void)graphics;
    set_color_uniform1(CU_TRACK_WORLD, 0);
    set_color_uniform1(CU_WORLD_FAR, 0);
    mesh_batch.active = mesh_batch.valid = false;
    cache_graphics_state = mesh_batch.cache_was_enabled;
    invalidate_draw_cache();
    return glGetError() == GL_NO_ERROR;
}

bool vita_graphics_draw_mesh(const VitaGraphics *graphics, const VitaGraphicsState *state, unsigned width,
    unsigned height, const VitaRetainedMesh *mesh, const VitaMeshProjection *projection)
{
    return vita_graphics_draw_mesh_range(graphics, state, width, height, mesh, projection, 0, mesh->count);
}

bool vita_graphics_draw_mesh_range(const VitaGraphics *graphics, const VitaGraphicsState *state, unsigned width,
    unsigned height, const VitaRetainedMesh *mesh, const VitaMeshProjection *projection, unsigned first, unsigned count)
{
    if (!count || first > mesh->count || count > mesh->count - first) return false;
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_MESH_DRAW, .graphics = graphics, .state = *state,
            .width = width, .height = height, .read_mesh = *mesh, .projection = *projection,
            .first_element = first, .count = count});
    }
#endif
    const VitaMeshProjection *last = mesh_batch.active && mesh_batch.valid ? &mesh_batch.projection : NULL;
    if (mesh_batch.active) draw_raster_state(state, last ? &mesh_batch.raster : NULL);
    else draw_state(state);
    bind_color_uniforms(graphics, width, height, state->texture ? state->texture_blend : 0, state->alpha_func, state->alpha_ref,
        state);
    if (!last || projection->world_clip != last->world_clip || projection->reciprocal_depth != last->reciprocal_depth) {
        set_color_uniform1(CU_TRACK_WORLD, world_shader_mode(projection->world_clip, projection->reciprocal_depth));
    }
    if (!last || projection->world_clip != last->world_clip || projection->far_plane != last->far_plane) {
        set_color_uniform1(CU_WORLD_FAR, projection->world_clip ? projection->far_plane : 0);
    }
    if (projection->world_clip && (!last || !last->world_clip
        || memcmp(projection->uv_bias, last->uv_bias, sizeof(projection->uv_bias)))) {
        set_color_uniform2(CU_WORLD_UV_BIAS, projection->uv_bias[0], projection->uv_bias[1]);
    }
    if (!last || memcmp(projection->matrix, last->matrix, sizeof(projection->matrix))) {
        const float *m = projection->matrix;
        const float rows[] = {m[0], m[3], m[6], m[9], m[1], m[4], m[7], m[10], m[2], m[5], m[8], m[11]};
        set_color_uniform(CU_TRACK_ROWS, rows);
    }
    if (!last || projection->focal != last->focal || projection->near_plane != last->near_plane
        || projection->center[0] != last->center[0] || projection->center[1] != last->center[1]) {
        const float values[] = {projection->focal, projection->center[0], projection->center[1], projection->near_plane};
        set_color_uniform(CU_TRACK_PROJECTION, values);
    }
    const bool drawn = draw_retained_elements(mesh, state, false, first, count);
    if (mesh_batch.active) {
        mesh_batch.valid = true;
        mesh_batch.raster = *state;
        mesh_batch.projection = *projection;
        return drawn;
    }
    set_color_uniform1(CU_TRACK_WORLD, 0);
    set_color_uniform1(CU_WORLD_FAR, 0);
    return glGetError() == GL_NO_ERROR && drawn;
}

void vita_graphics_world_batch_begin(const VitaGraphics *graphics, unsigned width, unsigned height,
    const VitaWorldProjection *projection)
{
    bind_color_uniforms(graphics, width, height, 0, 0, 0, NULL);
    const float values[] = {projection->focal, projection->center[0], projection->center[1], projection->near_plane};
    set_color_uniform1(CU_TRACK_WORLD, world_shader_mode(true, projection->reciprocal_depth));
    set_color_uniform1(CU_WORLD_FAR, projection->far_plane);
    set_color_uniform2(CU_WORLD_UV_BIAS, 0.0f, 0.0f);
    set_color_uniform(CU_TRACK_ROWS, projection->rows);
    set_color_uniform(CU_TRACK_PROJECTION, values);
}

bool vita_graphics_world_batch_mesh(const VitaGraphics *graphics, const VitaGraphicsState *state,
    unsigned width, unsigned height, const VitaRetainedMesh *mesh, bool direct_gxm)
{
    if (!mesh->count) return false;
    draw_state(state);
    bind_color_uniforms(graphics, width, height, state->texture ? state->texture_blend : 0, state->alpha_func, state->alpha_ref,
        state);
    return draw_retained_elements(mesh, state, direct_gxm, 0, mesh->count);
}

void vita_graphics_world_batch_end(const VitaGraphics *graphics)
{
    (void)graphics;
    set_color_uniform1(CU_TRACK_WORLD, 0);
    set_color_uniform1(CU_WORLD_FAR, 0.0f);
}

// 09.31: only meshes retained with the resident colour stream (vita_graphics_retain_colored_mesh) take per-vertex colour
// updates; the producer of the render thread does not see the stream handle, it decides by the vertex count.
bool vita_graphics_mesh_colors_possible(unsigned vertex_count)
{
    return resident_vram && vertex_count <= RESIDENT_MODEL_VERTICES;
}

bool vita_graphics_update_mesh_colors(const VitaRetainedMesh *mesh, const uint32_t *colors, unsigned count)
{
    if (!mesh->count || count != mesh->vertex_count) return false;
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_MESH_COLOR,
            .read_mesh = *mesh, .pixels = colors, .count = count});
    }
    return mesh->colors && upload_color_stream(mesh->colors, colors, count);
}

// As the colour stream: VitaGL keeps the former memory until its last draw is done.
static bool upload_mesh_vertices(GLuint buffer, const VitaGraphicsVertex *vertices, unsigned count)
{
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, count * sizeof(*vertices), vertices, GL_DYNAMIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return glGetError() == GL_NO_ERROR;
}

bool vita_graphics_update_mesh_vertices(VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_MESH_UPDATE, .read_mesh = *mesh,
            .vertices = vertices, .vertex_count = count, .caller = (uintptr_t)__builtin_return_address(0)});
    }
#endif
    if (mesh->colors) return upload_mesh_colors(mesh->colors, vertices, count);
    return upload_mesh_vertices(mesh->vertices, vertices, count);
}

bool vita_graphics_update_mesh_positions(const VitaRetainedMesh *mesh, const VitaGraphicsVertex *vertices, unsigned count)
{
    if (!mesh->count || count != mesh->vertex_count) return false;
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_MESH_UPDATE, .read_mesh = *mesh, .mesh_positions = true,
            .vertices = vertices, .vertex_count = count, .caller = (uintptr_t)__builtin_return_address(0)});
    }
#endif
    return upload_mesh_vertices(mesh->vertices, vertices, count);
}
#endif

bool vita_graphics_draw(const VitaGraphics *graphics, const VitaGraphicsState *state, unsigned width,
    unsigned height, const VitaGraphicsVertex *vertices, unsigned vertex_count, const uint16_t *indices, unsigned count)
{
#if VITA_GOG_RACE_PLAY
    if (render_thread_producer()) {
        return render_thread_run((RenderCommand){.operation = RENDER_DRAW, .graphics = graphics, .state = *state,
            .width = width, .height = height, .vertices = vertices, .indices = indices,
            .vertex_count = vertex_count, .count = count});
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (render_audit) audit_draw(state, vertices, vertex_count, indices, count, NULL, false);
    if (state->plume) note_plume_draw(state, vertices, vertex_count, width, height);
    // Only draws that write depth are looked at: the others change nothing and are rare.
    if (state->blend && state->depth_write && invisible_draw(true, state->src_blend, state->dst_blend,
            state->texture ? state->texture_blend : 0, &vertices->diffuse, sizeof(*vertices), vertex_count)) {
        if (!keep_invisible_draws) {
            ++invisible_draws;
            unseen.left_out += state->plume;
            return true;
        }
    }
#elif !VITA_GOG_TRACK_CACHE
    (void)vertex_count;
#endif
    draw_state(state);
    bind_vertices(graphics, vertices, width, height, state->texture == 0 ? 0 : state->texture_blend,
        state->alpha_func, state->alpha_ref, state);
#if VITA_GOG_TRACK_CACHE
    track_cache_count(vertex_count);
    const TrackDraw *track = indices ? track_cache_take(vertices, indices, vertex_count, count) : NULL;
    if (track && draw_track(graphics, track, vertices, indices)) {
        return glGetError() == GL_NO_ERROR;
    }
    if (track) {
        bind_vertices(graphics, vertices, width, height, state->texture == 0 ? 0 : state->texture_blend,
            state->alpha_func, state->alpha_ref, state);
    }
#endif
#if VITA_GOG_RACE_PLAY
    if (draw_menu_sprite(vertices, vertex_count, indices, count)
        || draw_streamed(vertices, vertex_count, indices, count)) return glGetError() == GL_NO_ERROR;
#endif
    if (indices != NULL) {
#if VITA_GOG_LIVE_INDEX_CACHE
        const uint64_t start = index_driving ? sceKernelGetProcessTimeWide() : 0;
        bool reused = false;
        const GLuint retained = index_enabled ? retained_indices(indices, count, &reused) : 0;
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, retained);
        prepare_color_draw();
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, retained ? NULL : indices);
        if (index_driving) {
            ++index_frame.draws;
            index_frame.reused += reused;
            index_frame.words += count;
            index_frame.reused_words += reused ? count : 0;
            index_frame.draw_us += sceKernelGetProcessTimeWide() - start;
        }
#else
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        prepare_color_draw();
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, indices);
#endif
    } else {
        prepare_color_draw();
        glDrawArrays(GL_TRIANGLES, 0, count);
    }
    return glGetError() == GL_NO_ERROR;
}

#if VITA_GOG_MESH_STATIC_CACHE
enum { CACHE_PROBE_WIDTH = 640, CACHE_PROBE_HEIGHT = 480, CACHE_PROBE_REPEATS = 8 };

typedef struct {
    GLint object_space, rows, projection;
} MeshCacheUniforms;

static GLuint mesh_cache_program(FILE *log, MeshCacheUniforms *uniforms)
{
    static const char vertex_source[] =
        "attribute vec3 aPosition;\n"
        "attribute vec2 aTexcoord;\n"
        "attribute float aShade;\n"
        "uniform int uObjectSpace;\n"
        "uniform vec4 uRows[3];\n"
        "uniform vec4 uProjection;\n"
        "varying vec2 vTexcoord;\n"
        "varying float vShade;\n"
        "void main() {\n"
        "  if (uObjectSpace != 0) {\n"
        "    vec4 p = vec4(aPosition, 1.0);\n"
        "    float w = dot(uRows[1], p);\n"
        "    gl_Position = vec4(dot(uRows[0], p) * uProjection.x + w * uProjection.z,\n"
        "                      dot(uRows[2], p) * uProjection.y + w * uProjection.w, 0.0, w);\n"
        "  } else {\n"
        "    float w = aPosition.z;\n"
        "    gl_Position = vec4((aPosition.x * (2.0 / 640.0) - 1.0) * w,\n"
        "                      (1.0 - aPosition.y * (2.0 / 480.0)) * w, 0.0, w);\n"
        "  }\n"
        "  vTexcoord = aTexcoord;\n"
        "  vShade = aShade;\n"
        "}\n";
    static const char fragment_source[] =
        "precision mediump float;\n"
        "varying vec2 vTexcoord;\n"
        "varying float vShade;\n"
        "void main() {\n"
        "  vec2 uv = fract(vTexcoord);\n"
        "  gl_FragColor = vec4(vShade, 0.4 + uv.x * 0.1, 0.6 + uv.y * 0.1, 1.0);\n"
        "}\n";
    const GLuint vertex = compile_shader(log, GL_VERTEX_SHADER, vertex_source);
    const GLuint fragment = compile_shader(log, GL_FRAGMENT_SHADER, fragment_source);
    GLuint program = 0;
    if (vertex && fragment) {
        program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glBindAttribLocation(program, 0, "aPosition");
        glBindAttribLocation(program, 1, "aTexcoord");
        glBindAttribLocation(program, 2, "aShade");
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        uniforms->object_space = glGetUniformLocation(program, "uObjectSpace");
        uniforms->rows = glGetUniformLocation(program, "uRows");
        uniforms->projection = glGetUniformLocation(program, "uProjection");
        if (!linked || uniforms->object_space < 0 || uniforms->rows < 0 || uniforms->projection < 0) {
            char message[384] = {0};
            glGetProgramInfoLog(program, sizeof(message), NULL, message);
            fprintf(log, "static_mesh_error=shader_link linked=%d rows=%d detail=%s\n", linked, uniforms->rows, message);
            glDeleteProgram(program);
            program = 0;
        }
    }
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    return program;
}

static void draw_mesh_cache(GLuint buffer, const VitaMeshCacheVertex *vertices, const MeshCacheUniforms *uniforms,
    unsigned count, const VitaMeshCacheView *camera)
{
    const uintptr_t base = buffer ? 0 : (uintptr_t)vertices;
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform1i(uniforms->object_space, buffer != 0);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(*vertices),
        (const void *)(base + offsetof(VitaMeshCacheVertex, position)));
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(*vertices),
        (const void *)(base + offsetof(VitaMeshCacheVertex, uv)));
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(*vertices),
        (const void *)(base + offsetof(VitaMeshCacheVertex, shade)));
    if (buffer) {
        const float *m = camera->matrix;
        const float rows[] = {m[0], m[3], m[6], m[9], m[1], m[4], m[7], m[10], m[2], m[5], m[8], m[11]};
        glUniform4fv(uniforms->rows, 3, rows);
        glUniform4f(uniforms->projection,
            2.0f * camera->focal / CACHE_PROBE_WIDTH, 2.0f * camera->focal / CACHE_PROBE_HEIGHT,
            2.0f * camera->center[0] / CACHE_PROBE_WIDTH - 1, 1 - 2.0f * camera->center[1] / CACHE_PROBE_HEIGHT);
    }
    glDrawArrays(GL_TRIANGLES, 0, count);
}

void vita_graphics_mesh_cache_probe(FILE *log, const VitaMeshCacheVertex *vertices, unsigned count,
    const VitaMeshCacheVertex *reference[2], const VitaMeshCacheView views[2])
{
    const unsigned pixels = CACHE_PROBE_WIDTH * CACHE_PROBE_HEIGHT;
    uint8_t *images = malloc(2 * pixels * 4);
    if (!images) {
        fputs("static_mesh_error=readback_allocation\n", log);
        return;
    }
    GLint framebuffer, viewport[4], previous_program;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
    VitaGraphicsTarget target = {0};
    MeshCacheUniforms uniforms;
    const GLuint program = mesh_cache_program(log, &uniforms);
    GLuint buffer = 0;
    if (!program || !vita_graphics_target_open(&target, log, CACHE_PROBE_WIDTH, CACHE_PROBE_HEIGHT)
        || !vita_graphics_target_begin(&target, CACHE_PROBE_WIDTH, CACHE_PROBE_HEIGHT)) {
        fputs("static_mesh_error=target_or_program\n", log);
        goto cleanup;
    }
    glUseProgram(program);
    bound_color_program = 0;
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    for (unsigned i = 0; i < 3; ++i) {
        glEnableVertexAttribArray(i);
    }
    const uint64_t upload_started = sceKernelGetProcessTimeWide();
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, count * sizeof(*vertices), vertices, GL_STATIC_DRAW);
    const uint64_t upload = sceKernelGetProcessTimeWide() - upload_started;
    fprintf(log, "static_mesh_upload bytes=%lu us=%" PRIu64 " buffer=%u\n",
        (unsigned long)(count * sizeof(*vertices)), upload, buffer);
    if (!buffer || glGetError() != GL_NO_ERROR) {
        fputs("static_mesh_error=upload\n", log);
        goto cleanup;
    }
    for (unsigned view = 0; view < 2; ++view) {
        uint8_t *expected = images, *actual = images + pixels * 4;
        draw_mesh_cache(0, reference[view], &uniforms, count, &views[view]);
        glReadPixels(0, 0, CACHE_PROBE_WIDTH, CACHE_PROBE_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, expected);
        draw_mesh_cache(buffer, NULL, &uniforms, count, &views[view]);
        glReadPixels(0, 0, CACHE_PROBE_WIDTH, CACHE_PROBE_HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, actual);
        const GLenum error = glGetError();
        unsigned lit = 0, actual_lit = 0, different = 0;
        for (unsigned i = 0; i < pixels; ++i) {
            lit += expected[4 * i] != 0;
            actual_lit += actual[4 * i] != 0;
            different += abs(expected[4 * i] - actual[4 * i]) > 4
                || abs(expected[4 * i + 1] - actual[4 * i + 1]) > 4
                || abs(expected[4 * i + 2] - actual[4 * i + 2]) > 4;
        }
        const bool passed = error == GL_NO_ERROR && lit && actual_lit && different * 100 <= lit;
        fprintf(log, "static_mesh_verify=%s view=%u reference_pixels=%u cached_pixels=%u"
            " different=%u gl_error=0x%x\n", passed ? "PASS" : "FAIL", view, lit, actual_lit, different, error);
        if (!passed) {
            goto cleanup;
        }
    }
    uint64_t present_us[2] = {0};
    for (unsigned i = 0; i < CACHE_PROBE_REPEATS; ++i) {
        const unsigned view = i & 1;
        for (unsigned order = 0; order < 2; ++order) {
            const unsigned cached = order ^ view;
            uint8_t pixel[4];
            const uint64_t start = sceKernelGetProcessTimeWide();
            draw_mesh_cache(cached ? buffer : 0, reference[view], &uniforms, count, &views[view]);
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            present_us[cached] += sceKernelGetProcessTimeWide() - start;
        }
    }
    fprintf(log, "static_mesh_timing frames=%u draws=1 reference_us=%" PRIu64 " cached_us=%" PRIu64 " gl_error=0x%x\n",
        CACHE_PROBE_REPEATS, present_us[0], present_us[1], glGetError());

cleanup:
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDeleteBuffers(1, &buffer);
    glUseProgram(previous_program);
    bound_color_program = 0;
    if (program) {
        glDeleteProgram(program);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    vita_graphics_target_close(&target);
    free(images);
}
#endif
