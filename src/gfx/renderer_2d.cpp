#include "gfx/renderer_2d.h"

#include "core/log.h"
#include "core/utf8.h"
#include "gfx/builtin_font/metrics.h"
#include "gfx/gl_headers.h"
#include "platform/vfs.h"
#include "runtime/asset_manager.h"
#include "wad/image_decoder.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_WINDOWS_UTF8
#include <stb_image_write.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gms {

namespace {

constexpr float kPi = 3.14159265358979323846f;

PresentRect fit_to_window(int width, int height, int window_w, int window_h) {
    const float scale = std::min(static_cast<float>(window_w) / static_cast<float>(width),
                                 static_cast<float>(window_h) / static_cast<float>(height));
    const int w = std::max(1, static_cast<int>(std::lround(static_cast<float>(width) * scale)));
    const int h = std::max(1, static_cast<int>(std::lround(static_cast<float>(height) * scale)));
    return {(window_w - w) / 2, (window_h - h) / 2, w, h};
}

#if defined(__EMSCRIPTEN__)
constexpr const char* kVertSrc = R"(#version 300 es
precision highp float;
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;

uniform mat4 u_world;
uniform mat4 u_view;
uniform mat4 u_proj;
uniform float u_lighting_enable;
uniform vec3 u_ambient_color;
uniform vec4 u_light_pos_dir[8];
uniform vec4 u_light_col_type[8];

out vec2 v_uv;
out vec4 v_color;
flat out vec4 v_flat_color;
out float v_fog_dist;

void main() {
    vec4 world_pos = u_world * vec4(a_pos, 1.0);
    vec4 view_pos = u_view * world_pos;
    gl_Position = u_proj * view_pos;
    v_uv = a_uv;
    v_fog_dist = abs(view_pos.z);

    if (u_lighting_enable > 0.5) {
        vec3 wn = mat3(u_world) * a_normal;
        float nlen = length(wn);
        wn = (nlen > 0.0001) ? (wn / nlen) : vec3(0.0, 0.0, 1.0);
        vec3 lit = u_ambient_color;
        for (int i = 0; i < 8; ++i) {
            float ltype = u_light_col_type[i].w;
            if (ltype > 0.5) {
                float dlen = length(u_light_pos_dir[i].xyz);
                vec3 ldir = (dlen > 0.0001) ? (-u_light_pos_dir[i].xyz / dlen) : vec3(0.0, 0.0, 1.0);
                float ndotl = max(dot(wn, ldir), 0.0);
                lit += u_light_col_type[i].rgb * ndotl;
            } else if (ltype < -0.5) {
                vec3 to_l = u_light_pos_dir[i].xyz - world_pos.xyz;
                float dist = length(to_l);
                float range = max(u_light_pos_dir[i].w, 0.0001);
                float atten = max(1.0 - dist / range, 0.0);
                float ndotl = (dist > 0.0001) ? max(dot(wn, to_l / dist), 0.0) : 1.0;
                lit += u_light_col_type[i].rgb * (ndotl * atten);
            }
        }
        v_color = vec4(a_color.rgb * clamp(lit, 0.0, 1.0), a_color.a);
    } else {
        v_color = a_color;
    }
    v_flat_color = v_color;
}
)";

constexpr const char* kFragSrc = R"(#version 300 es
precision mediump float;
in vec2 v_uv;
in vec4 v_color;
flat in vec4 v_flat_color;
in float v_fog_dist;

uniform sampler2D u_tex;
uniform bool u_flat_shading;
uniform float u_alpha_test_enable;
uniform float u_alpha_test_ref;
uniform float u_fog_enable;
uniform float u_fog_start;
uniform float u_fog_end;
uniform vec3 u_fog_color;

out vec4 frag_color;

void main() {
    vec4 col = texture(u_tex, v_uv) * (u_flat_shading ? v_flat_color : v_color);
    if (u_alpha_test_enable > 0.5 && col.a <= u_alpha_test_ref) {
        discard;
    }
    if (u_fog_enable > 0.5) {
        float fog_t = (u_fog_end <= u_fog_start)
            ? 1.0
            : clamp((v_fog_dist - u_fog_start) / (u_fog_end - u_fog_start), 0.0, 1.0);
        col.rgb = mix(col.rgb, u_fog_color, fog_t);
    }
    frag_color = col;
}
)";
#else
constexpr const char* kVertSrc = R"(#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;

uniform mat4 u_world;
uniform mat4 u_view;
uniform mat4 u_proj;
uniform float u_lighting_enable;
uniform vec3 u_ambient_color;
uniform vec4 u_light_pos_dir[8];
uniform vec4 u_light_col_type[8];

out vec2 v_uv;
out vec4 v_color;
flat out vec4 v_flat_color;
out float v_fog_dist;

void main() {
    vec4 world_pos = u_world * vec4(a_pos, 1.0);
    vec4 view_pos = u_view * world_pos;
    gl_Position = u_proj * view_pos;
    v_uv = a_uv;
    v_fog_dist = abs(view_pos.z);

    if (u_lighting_enable > 0.5) {
        vec3 wn = mat3(u_world) * a_normal;
        float nlen = length(wn);
        wn = (nlen > 0.0001) ? (wn / nlen) : vec3(0.0, 0.0, 1.0);
        vec3 lit = u_ambient_color;
        for (int i = 0; i < 8; ++i) {
            float ltype = u_light_col_type[i].w;
            if (ltype > 0.5) {
                float dlen = length(u_light_pos_dir[i].xyz);
                vec3 ldir = (dlen > 0.0001) ? (-u_light_pos_dir[i].xyz / dlen) : vec3(0.0, 0.0, 1.0);
                float ndotl = max(dot(wn, ldir), 0.0);
                lit += u_light_col_type[i].rgb * ndotl;
            } else if (ltype < -0.5) {
                vec3 to_l = u_light_pos_dir[i].xyz - world_pos.xyz;
                float dist = length(to_l);
                float range = max(u_light_pos_dir[i].w, 0.0001);
                float atten = max(1.0 - dist / range, 0.0);
                float ndotl = (dist > 0.0001) ? max(dot(wn, to_l / dist), 0.0) : 1.0;
                lit += u_light_col_type[i].rgb * (ndotl * atten);
            }
        }
        v_color = vec4(a_color.rgb * clamp(lit, 0.0, 1.0), a_color.a);
    } else {
        v_color = a_color;
    }
    v_flat_color = v_color;
}
)";

constexpr const char* kFragSrc = R"(#version 330 core
in vec2 v_uv;
in vec4 v_color;
flat in vec4 v_flat_color;
in float v_fog_dist;

uniform sampler2D u_tex;
uniform bool u_flat_shading;
uniform float u_alpha_test_enable;
uniform float u_alpha_test_ref;
uniform float u_fog_enable;
uniform float u_fog_start;
uniform float u_fog_end;
uniform vec3 u_fog_color;

out vec4 frag_color;

void main() {
    vec4 col = texture(u_tex, v_uv) * (u_flat_shading ? v_flat_color : v_color);
    if (u_alpha_test_enable > 0.5 && col.a <= u_alpha_test_ref) {
        discard;
    }
    if (u_fog_enable > 0.5) {
        float fog_t = (u_fog_end <= u_fog_start)
            ? 1.0
            : clamp((v_fog_dist - u_fog_start) / (u_fog_end - u_fog_start), 0.0, 1.0);
        col.rgb = mix(col.rgb, u_fog_color, fog_t);
    }
    frag_color = col;
}
)";
#endif

Result<GLuint> compile_shader(GLenum stage, const char* src) {
    const GLuint sh = glCreateShader(stage);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (ok == 0) {
        char buf[1024]{};
        glGetShaderInfoLog(sh, static_cast<GLsizei>(sizeof(buf)), nullptr, buf);
        glDeleteShader(sh);
        return Error::make(ErrorCode::GraphicsError, log_format("Shader compile error: %s", buf));
    }
    return sh;
}

constexpr std::uint8_t kBuiltinFontPng[] = {
#include "builtin_font_png.inc"
};

FontAsset make_builtin_font(bool legacy) {
    FontAsset font{};
    font.line_height = legacy ? 15 : 19;
    const std::size_t count = legacy ? builtin_font::kLegacyAdvance.size()
                                     : builtin_font::kAtlasGlyphs.size();
    for (std::size_t i = 0; i < count; ++i) {
        const bool box = i >= 95u;
        const auto rect = builtin_font::kAtlasGlyphs[box ? 95u : i];
        FontGlyph glyph{};
        glyph.character = static_cast<std::uint16_t>(!legacy && box ? 0x25AFu : 32u + i);
        glyph.x = rect.x;
        glyph.y = rect.y;
        glyph.w = rect.width;
        glyph.h = 19;
        glyph.offset = rect.offset;
        glyph.shift = legacy ? builtin_font::kLegacyAdvance[i] : (box ? 8 : 9);
        font.glyphs.push_back(std::move(glyph));
    }
    return font;
}

const FontAsset* resolve_builtin_font(const GameData& data) {
    static const FontAsset modern = make_builtin_font(false);
    static const FontAsset legacy = make_builtin_font(true);
    return data.profile.is_gms2 ? &modern : &legacy;
}

const FontAsset* resolve_font(const GameData& data, const AssetManager* assets, std::int32_t index, bool& out_builtin) {
    if (index == -1) {
        out_builtin = true;
        return resolve_builtin_font(data);
    }
    if (assets != nullptr) {
        const RuntimeFont* rf = assets->get_font(index);
        if (rf == nullptr) {
            out_builtin = false;
            return nullptr;
        }
        if (rf->uses_builtin_atlas) {
            out_builtin = true;
            return resolve_builtin_font(data);
        }
        out_builtin = false;
        return &rf->asset;
    }
    out_builtin = false;
    return index >= 0 && static_cast<std::size_t>(index) < data.fonts.size()
        ? &data.fonts[static_cast<std::size_t>(index)] : nullptr;
}

const FontGlyph* find_glyph(const FontAsset& font, std::uint32_t ch) noexcept {
    // Check sorted binary search first, then linear fallback for dynamic fonts
    const auto it = std::lower_bound(
        font.glyphs.begin(),
        font.glyphs.end(),
        ch,
        [](const FontGlyph& g, std::uint32_t c) { return g.character < c; });
    if (it != font.glyphs.end() && it->character == ch) {
        return &(*it);
    }
    for (const FontGlyph& g : font.glyphs) {
        if (g.character == ch) return &g;
    }
    return nullptr;
}

float compute_font_line_height(const FontAsset& font) noexcept {
    if (font.line_height > 0) {
        return static_cast<float>(font.line_height) * font.scale_y;
    }
    std::uint16_t max_h = 0;
    for (const FontGlyph& g : font.glyphs) {
        if (g.h > max_h) max_h = g.h;
    }
    if (max_h > 0) {
        return static_cast<float>(max_h) * font.scale_y;
    }
    return std::max(12.0f, font.em_size * font.scale_y);
}

std::uint32_t next_utf8_codepoint(std::string_view sv, std::size_t& pos) noexcept {
    const std::uint8_t c0 = static_cast<std::uint8_t>(sv[pos++]);
    if (c0 < 0x80u) return c0;
    if ((c0 & 0xE0u) == 0xC0u && pos < sv.size()) {
        const std::uint8_t c1 = static_cast<std::uint8_t>(sv[pos++]);
        return ((static_cast<std::uint32_t>(c0 & 0x1Fu)) << 6u) | (c1 & 0x3Fu);
    }
    if ((c0 & 0xF0u) == 0xE0u && pos + 1u < sv.size()) {
        const std::uint8_t c1 = static_cast<std::uint8_t>(sv[pos++]);
        const std::uint8_t c2 = static_cast<std::uint8_t>(sv[pos++]);
        return ((static_cast<std::uint32_t>(c0 & 0x0Fu)) << 12u) |
               ((static_cast<std::uint32_t>(c1 & 0x3Fu)) << 6u) |
               (c2 & 0x3Fu);
    }
    if ((c0 & 0xF8u) == 0xF0u && pos + 2u < sv.size()) {
        const std::uint8_t c1 = static_cast<std::uint8_t>(sv[pos++]);
        const std::uint8_t c2 = static_cast<std::uint8_t>(sv[pos++]);
        const std::uint8_t c3 = static_cast<std::uint8_t>(sv[pos++]);
        return ((static_cast<std::uint32_t>(c0 & 0x07u)) << 18u) |
               ((static_cast<std::uint32_t>(c1 & 0x3Fu)) << 12u) |
               ((static_cast<std::uint32_t>(c2 & 0x3Fu)) << 6u) |
               (c3 & 0x3Fu);
    }
    return '?';
}

const FontGlyph* missing_glyph(const FontAsset& font, bool builtin) {
    return find_glyph(font, builtin ? 0x25AFu : static_cast<std::uint32_t>(' '));
}

float measure_single_line_width(const FontAsset& font, bool builtin, std::string_view line) {
    float width = 0.0f;
    std::size_t pos = 0;
    while (pos < line.size()) {
        const std::uint32_t cp = next_utf8_codepoint(line, pos);
        const FontGlyph* g = find_glyph(font, cp);
        if (g == nullptr) g = missing_glyph(font, builtin);
        if (g != nullptr) {
            width += static_cast<float>(g->shift) * font.scale_x;
        }
    }
    return width;
}

std::uint32_t lerp_bgr(std::uint32_t c1, std::uint32_t c2, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const auto r1 = static_cast<float>(c1 & 0xFFu);
    const auto g1 = static_cast<float>((c1 >> 8u) & 0xFFu);
    const auto b1 = static_cast<float>((c1 >> 16u) & 0xFFu);
    const auto r2 = static_cast<float>(c2 & 0xFFu);
    const auto g2 = static_cast<float>((c2 >> 8u) & 0xFFu);
    const auto b2 = static_cast<float>((c2 >> 16u) & 0xFFu);
    const std::uint32_t r = static_cast<std::uint32_t>(std::lround(r1 + (r2 - r1) * t)) & 0xFFu;
    const std::uint32_t g = static_cast<std::uint32_t>(std::lround(g1 + (g2 - g1) * t)) & 0xFFu;
    const std::uint32_t b = static_cast<std::uint32_t>(std::lround(b1 + (b2 - b1) * t)) & 0xFFu;
    return r | (g << 8u) | (b << 16u);
}

// Procedural 64x64 RGBA texture generator for the 14 GM built-in particle shapes.
std::vector<std::uint8_t> build_particle_shape_rgba(int shape_id, int& out_w, int& out_h) {
    if (shape_id == 0) { // pt_shape_pixel
        out_w = 2; out_h = 2;
        return std::vector<std::uint8_t>(2u * 2u * 4u, 255u);
    }
    const int sz = 64;
    out_w = sz; out_h = sz;
    std::vector<std::uint8_t> px(static_cast<std::size_t>(sz) * static_cast<std::size_t>(sz) * 4u, 0u);
    const float half = static_cast<float>(sz) * 0.5f;

    for (int y = 0; y < sz; ++y) {
        const float ny = (static_cast<float>(y) + 0.5f - half) / half;
        for (int x = 0; x < sz; ++x) {
            const float nx = (static_cast<float>(x) + 0.5f - half) / half;
            const float r = std::hypot(nx, ny);
            const float ax = std::fabs(nx);
            const float ay = std::fabs(ny);
            float a = 0.0f;

            switch (shape_id) {
                case 1: // pt_shape_disk
                    a = std::clamp((0.95f - r) * 14.0f, 0.0f, 1.0f);
                    break;
                case 2: // pt_shape_square
                    a = (ax <= 0.92f && ay <= 0.92f) ? 1.0f : 0.0f;
                    break;
                case 3: // pt_shape_line
                    a = (ay <= 0.12f && ax <= 0.95f) ? std::clamp((0.14f - ay) * 20.0f, 0.0f, 1.0f) : 0.0f;
                    break;
                case 4: { // pt_shape_star (5-pointed)
                    const float ang = std::atan2(ny, nx);
                    const float sector = std::fmod(ang + kPi * 2.5f, 2.0f * kPi / 5.0f) - (kPi / 5.0f);
                    const float star_r = 0.38f / std::max(0.2f, std::cos(sector) * 0.85f + std::fabs(std::sin(sector)) * 0.95f);
                    const float rad = std::clamp(0.42f + 0.52f * std::pow(std::max(0.0f, std::cos(ang * 5.0f)), 2.0f), 0.35f, 0.95f);
                    (void)star_r;
                    a = std::clamp((rad - r) * 14.0f, 0.0f, 1.0f);
                    break;
                }
                case 5: // pt_shape_circle (hollow)
                    a = std::clamp((0.12f - std::fabs(r - 0.82f)) * 16.0f, 0.0f, 1.0f);
                    break;
                case 6: // pt_shape_ring (soft hollow)
                    a = std::clamp(1.0f - std::fabs(r - 0.72f) / 0.25f, 0.0f, 1.0f);
                    a = a * a;
                    break;
                case 7: // pt_shape_sphere (radial gradient)
                    a = std::clamp(1.0f - r, 0.0f, 1.0f);
                    a = a * a;
                    break;
                case 8: { // pt_shape_flare (4-way star glow)
                    const float core = std::clamp(1.0f - r * 1.4f, 0.0f, 1.0f);
                    const float rays = std::exp(-ax * 12.0f) * std::clamp(1.0f - ay, 0.0f, 1.0f) +
                                       std::exp(-ay * 12.0f) * std::clamp(1.0f - ax, 0.0f, 1.0f);
                    a = std::clamp(core * core + rays * 0.85f, 0.0f, 1.0f);
                    break;
                }
                case 9: { // pt_shape_spark (bright cross)
                    const float cross = std::max(
                        std::clamp((0.12f - ax) * 10.0f, 0.0f, 1.0f) * std::clamp(1.0f - ay, 0.0f, 1.0f),
                        std::clamp((0.12f - ay) * 10.0f, 0.0f, 1.0f) * std::clamp(1.0f - ax, 0.0f, 1.0f));
                    const float core = std::clamp(1.0f - r * 2.0f, 0.0f, 1.0f);
                    a = std::clamp(std::max(cross, core), 0.0f, 1.0f);
                    break;
                }
                case 10: { // pt_shape_explosion (lumpy puff)
                    const float ang = std::atan2(ny, nx);
                    const float edge = 0.72f + 0.16f * std::sin(ang * 7.0f) + 0.10f * std::cos(ang * 11.0f);
                    a = std::clamp((edge - r) * 3.2f, 0.0f, 1.0f);
                    break;
                }
                case 11: { // pt_shape_cloud (soft multi-lobe)
                    const float d1 = std::hypot(nx - 0.18f, ny + 0.08f);
                    const float d2 = std::hypot(nx + 0.22f, ny + 0.05f);
                    const float d3 = std::hypot(nx, ny - 0.14f);
                    const float d = std::min({r * 0.95f, d1 * 1.15f, d2 * 1.15f, d3 * 1.1f});
                    a = std::clamp(1.0f - d / 0.85f, 0.0f, 1.0f);
                    a = a * (0.6f + 0.4f * a);
                    break;
                }
                case 12: // pt_shape_smoke (very soft radial)
                    a = std::clamp(1.0f - r * 1.05f, 0.0f, 1.0f);
                    a = a * a * 0.75f;
                    break;
                case 13: { // pt_shape_snow (6-way crystal)
                    const float ang = std::atan2(ny, nx);
                    const float spoke = std::pow(std::fabs(std::cos(ang * 3.0f)), 10.0f);
                    const float core = std::clamp(1.0f - r * 1.5f, 0.0f, 1.0f);
                    a = std::clamp(std::max(core, spoke * std::clamp(1.0f - r, 0.0f, 1.0f)), 0.0f, 1.0f);
                    break;
                }
                default:
                    a = std::clamp(1.0f - r, 0.0f, 1.0f);
                    break;
            }

            const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(sz) + static_cast<std::size_t>(x)) * 4u;
            px[idx + 0] = 255u;
            px[idx + 1] = 255u;
            px[idx + 2] = 255u;
            px[idx + 3] = static_cast<std::uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * 255.0f));
        }
    }
    return px;
}

} // namespace

Renderer2D::~Renderer2D() {
    shutdown();
}

std::uint32_t Renderer2D::pack_bgr_alpha(std::uint32_t bgr, float alpha) noexcept {
    const std::uint32_t r = bgr & 0xFFu;
    const std::uint32_t g = (bgr >> 8u) & 0xFFu;
    const std::uint32_t b = (bgr >> 16u) & 0xFFu;
    const float clamped = std::clamp(alpha, 0.0f, 1.0f);
    const std::uint32_t a = static_cast<std::uint32_t>(std::lround(clamped * 255.0f)) & 0xFFu;
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

Status Renderer2D::create_shader_program() {
    const auto vs = compile_shader(GL_VERTEX_SHADER, kVertSrc);
    if (!vs) return vs.error();
    const auto fs = compile_shader(GL_FRAGMENT_SHADER, kFragSrc);
    if (!fs) {
        glDeleteShader(vs.value());
        return fs.error();
    }

    const GLuint prog = glCreateProgram();
    glAttachShader(prog, vs.value());
    glAttachShader(prog, fs.value());
    glLinkProgram(prog);
    glDeleteShader(vs.value());
    glDeleteShader(fs.value());

    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok == 0) {
        char buf[1024]{};
        glGetProgramInfoLog(prog, static_cast<GLsizei>(sizeof(buf)), nullptr, buf);
        glDeleteProgram(prog);
        return Error::make(ErrorCode::GraphicsError, log_format("Program link error: %s", buf));
    }

    program_ = prog;
    u_world_loc_ = glGetUniformLocation(program_, "u_world");
    u_view_loc_ = glGetUniformLocation(program_, "u_view");
    u_proj_loc_ = glGetUniformLocation(program_, "u_proj");
    u_tex_loc_ = glGetUniformLocation(program_, "u_tex");
    u_alpha_test_enable_loc_ = glGetUniformLocation(program_, "u_alpha_test_enable");
    u_alpha_test_ref_loc_ = glGetUniformLocation(program_, "u_alpha_test_ref");
    u_fog_enable_loc_ = glGetUniformLocation(program_, "u_fog_enable");
    u_fog_start_loc_ = glGetUniformLocation(program_, "u_fog_start");
    u_fog_end_loc_ = glGetUniformLocation(program_, "u_fog_end");
    u_fog_color_loc_ = glGetUniformLocation(program_, "u_fog_color");
    u_lighting_enable_loc_ = glGetUniformLocation(program_, "u_lighting_enable");
    u_flat_shading_loc_ = glGetUniformLocation(program_, "u_flat_shading");
    u_ambient_color_loc_ = glGetUniformLocation(program_, "u_ambient_color");
    u_light_pos_dir_loc_ = glGetUniformLocation(program_, "u_light_pos_dir");
    u_light_col_type_loc_ = glGetUniformLocation(program_, "u_light_col_type");
    return Status::ok_result();
}

void Renderer2D::init_particle_textures() {
    for (int i = 0; i < 14; ++i) {
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgba = build_particle_shape_rgba(i, w, h);
        particle_shape_tex_[static_cast<std::size_t>(i)] =
            upload_rgba_texture(w, h, rgba.data(), i == 0 ? GL_NEAREST : GL_LINEAR, false);
    }
}

Status Renderer2D::init(const GameData& data) {
    shutdown();
    data_ = &data;

    const auto font_image = decode_texture_image(kBuiltinFontPng);
    if (!font_image) return font_image.error();
    if (const Status s = create_shader_program(); !s) {
        return s;
    }

    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    gl_.bind_vao(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(kMaxBatchVertices * sizeof(BatchVertex)),
        nullptr,
        GL_STREAM_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BatchVertex), reinterpret_cast<const void*>(offsetof(BatchVertex, x)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(BatchVertex), reinterpret_cast<const void*>(offsetof(BatchVertex, nx)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(BatchVertex), reinterpret_cast<const void*>(offsetof(BatchVertex, u)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(BatchVertex), reinterpret_cast<const void*>(offsetof(BatchVertex, rgba)));

    // 1x1 white texture for untextured primitives
    glGenTextures(1, &white_tex_);
    gl_.bind_texture_2d(white_tex_, 0);
    const std::uint32_t white_px = 0xFFFFFFFFu;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white_px);

    tex_linear_ = (data.options.flags & 0x02u) != 0u;
    texture_filter_ = tex_linear_ ? GL_LINEAR : GL_NEAREST;
    tex_repeat_ = false;
    builtin_font_tex_ = upload_rgba_texture(
        font_image.value().width,
        font_image.value().height,
        font_image.value().rgba.data(),
        texture_filter_);
    init_particle_textures();

    // Handle 0 is reserved for white texture
    texture_handles_.clear();
    texture_handles_.push_back(TextureHandleEntry{white_tex_, 1, 1, 0, 0, 1, 1, false, -1, false});

    textures_.assign(data.textures.size(), GpuTexture{});
    texture_decode_failed_.assign(data.textures.size(), false);
    sheet_to_group_.assign(data.textures.size(), -1);
    texture_groups_.clear();
    group_name_to_idx_.clear();
    texture_explicit_mode_ = false;
    uploaded_texture_count_ = 0u;
    total_texture_uploads_ = 0u;
    resident_texture_bytes_ = 0u;
    peak_resident_texture_bytes_ = 0u;

    if (!data.texture_groups.empty()) {
        texture_groups_.reserve(data.texture_groups.size());
        for (std::size_t gi = 0; gi < data.texture_groups.size(); ++gi) {
            const TextureGroupInfo& src = data.texture_groups[gi];
            TextureGroupRuntime grp{};
            grp.name = src.name;
            grp.load_type = src.load_type;
            grp.texture_page_ids = src.texture_page_ids;
            grp.sprite_ids = src.sprite_ids;
            grp.font_ids = src.font_ids;
            grp.tileset_ids = src.tileset_ids;
            grp.loaded = (src.load_type == 0u);
            grp.fetched = false;
            const std::int32_t gidx = static_cast<std::int32_t>(texture_groups_.size());
            group_name_to_idx_.try_emplace(ascii_to_lower(grp.name), gidx);
            for (std::int32_t sheet_id : grp.texture_page_ids) {
                if (sheet_id >= 0 && static_cast<std::size_t>(sheet_id) < sheet_to_group_.size()) {
                    sheet_to_group_[static_cast<std::size_t>(sheet_id)] = gidx;
                }
            }
            texture_groups_.push_back(std::move(grp));
        }
        for (std::size_t si = 0; si < sheet_to_group_.size(); ++si) {
            if (sheet_to_group_[si] < 0) {
                sheet_to_group_[si] = 0;
                texture_groups_[0].texture_page_ids.push_back(static_cast<std::int32_t>(si));
            }
        }
    } else {
        TextureGroupRuntime def{};
        def.name = "Default";
        def.load_type = 0u;
        def.loaded = true;
        def.fetched = false;
        def.texture_page_ids.reserve(data.textures.size());
        for (std::size_t si = 0; si < data.textures.size(); ++si) {
            def.texture_page_ids.push_back(static_cast<std::int32_t>(si));
            sheet_to_group_[si] = 0;
        }
        def.sprite_ids.reserve(data.sprites.size());
        for (std::size_t si = 0; si < data.sprites.size(); ++si) def.sprite_ids.push_back(static_cast<std::int32_t>(si));
        def.font_ids.reserve(data.fonts.size());
        for (std::size_t fi = 0; fi < data.fonts.size(); ++fi) def.font_ids.push_back(static_cast<std::int32_t>(fi));
        def.tileset_ids.reserve(data.backgrounds.size());
        for (std::size_t bi = 0; bi < data.backgrounds.size(); ++bi) def.tileset_ids.push_back(static_cast<std::int32_t>(bi));
        group_name_to_idx_.emplace(ascii_to_lower(def.name), 0);
        texture_groups_.push_back(std::move(def));
    }

    font_glyph_maps_.resize(data.fonts.size());
    for (std::size_t fi = 0; fi < data.fonts.size(); ++fi) {
        auto& gmap = font_glyph_maps_[fi];
        gmap.reserve(data.fonts[fi].glyphs.size());
        for (std::size_t gi = 0; gi < data.fonts[fi].glyphs.size(); ++gi) {
            gmap[data.fonts[fi].glyphs[gi].character] = gi;
        }
    }

    // Reset D3D, lighting, fog, transform, and surface state
    world_mat_ = Mat4::identity();
    view_mat_ = Mat4::identity();
    proj_mat_ = Mat4::identity();
    proj_is_ortho_ = true;
    transform_stack_.clear();
    d3d_mode_ = false;
    d3d_hidden_ = false;
    d3d_perspective_ = false;
    d3d_culling_ = false;
    d3d_zwrite_ = true;
    d3d_smooth_shading_ = true;
    d3d_depth_ = 0.0f;
    fog_enable_ = false;
    fog_bgr_ = 0u;
    fog_start_ = 0.0f;
    fog_end_ = 0.0f;
    lighting_enable_ = false;
    ambient_bgr_ = 0u;
    lights_.fill(LightState{});
    alpha_test_enable_ = false;
    alpha_test_ref_ = 0;
    circle_precision_ = 24;
    app_surface_enabled_ = true;
    app_surface_draw_enabled_ = true;
    surface_depth_disable_ = false;
    current_target_surface_ = -1;
    requested_app_w_ = 0;
    requested_app_h_ = 0;
    surface_stack_.clear();

    // Phase 5: Compile WAD shaders + fallback SDF shader & create custom VAO/VBO
    active_shader_ = -1;
    sdf_auto_shader_active_ = false;
    corner_id_enabled_ = false;
    stage_tex_handles_.fill(0);
    stage_filter_override_.fill(false);
    stage_filter_val_.fill(false);
    stage_repeat_override_.fill(false);
    stage_repeat_val_.fill(false);
    blend_enabled_ = true;
    blend_ext_ = {5, 6, 5, 6};
    cull_mode_ = 0;
    zfunc_gm_ = 4;
    color_write_ = {true, true, true, true};
    gpu_state_stack_.clear();
    matrix_stack_.clear();

    glGenVertexArrays(1, &custom_vao_);
    glGenBuffers(1, &custom_dyn_vbo_);
    shaders_.init(data);
    gl_.reset_cache();
    gl_.set_stencil({});

    vertices_.reserve(4096u);
    current_prim_mode_ = GL_TRIANGLES;
    initialized_ = true;
    return Status::ok_result();
}

GpuTexture Renderer2D::upload_rgba_texture(int width, int height, const std::uint8_t* rgba, std::int32_t filter, bool repeat) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    gl_.bind_texture_2d(tex, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    const GLint wrap = repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA8,
        static_cast<GLsizei>(width),
        static_cast<GLsizei>(height),
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        rgba);
    return GpuTexture{tex, width, height};
}

bool Renderer2D::upload_texture_sheet(std::uint32_t sheet_id) {
    if (!initialized_ || data_ == nullptr || sheet_id >= textures_.size()) {
        return false;
    }
    if (textures_[sheet_id].handle != 0u) {
        return true;
    }
    if (texture_decode_failed_[sheet_id]) {
        return false;
    }
    const TextureSheet& sheet = data_->textures[sheet_id];
    if (sheet.format == TextureFormat::External || sheet.blob.empty()) {
        texture_decode_failed_[sheet_id] = true;
        return false;
    }
    const auto decoded = decode_texture_image(data_->slice(sheet.blob));
    if (!decoded) {
        log_warn("gfx", log_format("TXTR[%u] decode failed: %s", sheet_id, decoded.error().message.c_str()));
        texture_decode_failed_[sheet_id] = true;
        return false;
    }

    if (!vertices_.empty()) {
        flush();
    }
    const GpuTexture uploaded = upload_rgba_texture(
        decoded.value().width,
        decoded.value().height,
        decoded.value().rgba.data(),
        texture_filter_);
    textures_[sheet_id] = uploaded;
    ++uploaded_texture_count_;
    ++total_texture_uploads_;
    const std::size_t bytes =
        static_cast<std::size_t>(std::max(0, uploaded.width)) *
        static_cast<std::size_t>(std::max(0, uploaded.height)) * 4u;
    resident_texture_bytes_ += bytes;
    peak_resident_texture_bytes_ = std::max(peak_resident_texture_bytes_, resident_texture_bytes_);

    if (sheet_id < sheet_to_group_.size() && sheet_to_group_[sheet_id] >= 0) {
        const std::int32_t gidx = sheet_to_group_[sheet_id];
        texture_groups_[static_cast<std::size_t>(gidx)].loaded = true;
        refresh_group_status(gidx);
    }
    return true;
}

void Renderer2D::delete_texture_sheet(std::uint32_t sheet_id) {
    if (!initialized_ || sheet_id >= textures_.size()) return;
    GpuTexture& tex = textures_[sheet_id];
    if (tex.handle == 0u) return;
    if (!vertices_.empty()) flush();
    if (current_batch_tex_ == tex.handle) current_batch_tex_ = 0u;
    gl_.bind_texture_2d(0u, 0);
    gl_.invalidate_texture_binding(tex.handle);
    glDeleteTextures(1, &tex.handle);
    const std::size_t bytes =
        static_cast<std::size_t>(std::max(0, tex.width)) *
        static_cast<std::size_t>(std::max(0, tex.height)) * 4u;
    resident_texture_bytes_ = (resident_texture_bytes_ >= bytes) ? (resident_texture_bytes_ - bytes) : 0u;
    if (uploaded_texture_count_ > 0u) --uploaded_texture_count_;
    tex = GpuTexture{};
}

void Renderer2D::refresh_group_status(std::int32_t group_idx) noexcept {
    if (group_idx < 0 || static_cast<std::size_t>(group_idx) >= texture_groups_.size() || data_ == nullptr) return;
    TextureGroupRuntime& grp = texture_groups_[static_cast<std::size_t>(group_idx)];
    if (!grp.loaded) {
        grp.fetched = false;
        return;
    }
    bool all_ready = true;
    for (std::int32_t sid : grp.texture_page_ids) {
        if (sid < 0 || static_cast<std::size_t>(sid) >= textures_.size()) continue;
        const TextureSheet& sh = data_->textures[static_cast<std::size_t>(sid)];
        if (sh.format == TextureFormat::External || sh.blob.empty()) continue;
        if (textures_[static_cast<std::size_t>(sid)].handle == 0u) {
            all_ready = false;
            break;
        }
    }
    grp.fetched = all_ready;
}

const GpuTexture* Renderer2D::ensure_texture_loaded(std::uint32_t sheet_id) {
    if (sheet_id >= textures_.size()) return nullptr;
    if (textures_[sheet_id].handle != 0u) return &textures_[sheet_id];
    if (texture_explicit_mode_ && sheet_id < sheet_to_group_.size()) {
        const std::int32_t gidx = sheet_to_group_[sheet_id];
        if (gidx >= 0 && static_cast<std::size_t>(gidx) < texture_groups_.size() &&
            !texture_groups_[static_cast<std::size_t>(gidx)].loaded) {
            return nullptr;
        }
    }
    if (!upload_texture_sheet(sheet_id)) return nullptr;
    return &textures_[sheet_id];
}

const GpuTexture* Renderer2D::ensure_dynamic_image_loaded(std::int32_t dyn_id) {
    if (!initialized_ || assets_ == nullptr || dyn_id < 0) return nullptr;
    auto it = dynamic_gpu_textures_.find(dyn_id);
    if (it != dynamic_gpu_textures_.end() && it->second.handle != 0u) {
        return &it->second;
    }
    const DynamicImage* di = assets_->get_dynamic_image(dyn_id);
    if (di == nullptr || di->rgba.empty()) return nullptr;
    if (!vertices_.empty()) flush();
    GpuTexture uploaded = upload_rgba_texture(di->width, di->height, di->rgba.data(), texture_filter_, tex_repeat_);
    auto [ins_it, _] = dynamic_gpu_textures_.insert_or_assign(dyn_id, uploaded);
    return &ins_it->second;
}

void Renderer2D::release_dynamic_image(std::int32_t dyn_id) {
    const auto it = dynamic_gpu_textures_.find(dyn_id);
    if (it == dynamic_gpu_textures_.end()) return;
    if (current_batch_tex_ == it->second.handle) {
        flush();
        current_batch_tex_ = 0u;
    }
    gl_.bind_texture_2d(0u, 0);
    glDeleteTextures(1, &it->second.handle);
    dynamic_gpu_textures_.erase(it);

    const auto handle = tpag_to_tex_handle_.find(encode_dynamic_image_tpag(dyn_id));
    if (handle != tpag_to_tex_handle_.end()) {
        texture_handles_[static_cast<std::size_t>(handle->second)] = TextureHandleEntry{};
        tpag_to_tex_handle_.erase(handle);
    }
}

std::int32_t Renderer2D::find_texture_group_index(std::string_view name) const noexcept {
    const auto it = group_name_to_idx_.find(ascii_to_lower(name));
    return (it != group_name_to_idx_.end()) ? it->second : -1;
}

bool Renderer2D::texture_group_exists(std::string_view name) const noexcept {
    return find_texture_group_index(name) >= 0;
}

std::int32_t Renderer2D::get_texture_group_status(std::string_view name) const noexcept {
    const std::int32_t gidx = find_texture_group_index(name);
    if (gidx < 0) return -1;
    const TextureGroupRuntime& grp = texture_groups_[static_cast<std::size_t>(gidx)];
    if (grp.fetched) return static_cast<std::int32_t>(TextureGroupStatus::Fetched);
    if (grp.loaded) return static_cast<std::int32_t>(TextureGroupStatus::Loaded);
    return static_cast<std::int32_t>(TextureGroupStatus::Unloaded);
}

bool Renderer2D::load_texture_group(std::string_view name, bool prefetch) {
    const std::int32_t gidx = find_texture_group_index(name);
    if (gidx < 0) return false;
    TextureGroupRuntime& grp = texture_groups_[static_cast<std::size_t>(gidx)];
    grp.loaded = true;
    if (prefetch) {
        for (std::int32_t sid : grp.texture_page_ids) {
            if (sid >= 0) (void)upload_texture_sheet(static_cast<std::uint32_t>(sid));
        }
    }
    refresh_group_status(gidx);
    return true;
}

bool Renderer2D::unload_texture_group(std::string_view name) {
    const std::int32_t gidx = find_texture_group_index(name);
    if (gidx < 0) return false;
    TextureGroupRuntime& grp = texture_groups_[static_cast<std::size_t>(gidx)];
    if (grp.load_type == 0u) return false;
    for (std::int32_t sid : grp.texture_page_ids) {
        if (sid >= 0) delete_texture_sheet(static_cast<std::uint32_t>(sid));
    }
    grp.loaded = false;
    grp.fetched = false;
    return true;
}

bool Renderer2D::prefetch_texture_page(std::uint32_t sheet_id) { return upload_texture_sheet(sheet_id); }
bool Renderer2D::prefetch_texture_group(std::string_view name) { return load_texture_group(name, true); }

void Renderer2D::flush_texture_page(std::uint32_t sheet_id) {
    delete_texture_sheet(sheet_id);
    if (sheet_id < sheet_to_group_.size() && sheet_to_group_[sheet_id] >= 0) {
        refresh_group_status(sheet_to_group_[sheet_id]);
    }
}

bool Renderer2D::flush_texture_group(std::string_view name) {
    const std::int32_t gidx = find_texture_group_index(name);
    if (gidx < 0) return false;
    TextureGroupRuntime& grp = texture_groups_[static_cast<std::size_t>(gidx)];
    for (std::int32_t sid : grp.texture_page_ids) {
        if (sid >= 0) delete_texture_sheet(static_cast<std::uint32_t>(sid));
    }
    refresh_group_status(gidx);
    return true;
}

bool Renderer2D::is_texture_page_ready(std::uint32_t sheet_id) const noexcept {
    return sheet_id < textures_.size() && textures_[sheet_id].handle != 0u;
}

bool Renderer2D::is_texture_group_ready(std::string_view name) const noexcept {
    const std::int32_t gidx = find_texture_group_index(name);
    if (gidx < 0) return false;
    return texture_groups_[static_cast<std::size_t>(gidx)].fetched;
}

// ---------------------------------------------------------------------------
// Surface Pool (FBO + Color Texture + Depth/Stencil Renderbuffer)
// ---------------------------------------------------------------------------

void Renderer2D::create_surface_gpu(GpuSurface& surf, int width, int height, bool with_depth) {
    destroy_surface_gpu(surf);
    const int w = std::max(1, width);
    const int h = std::max(1, height);

    glGenTextures(1, &surf.color_tex);
    gl_.bind_texture_2d(surf.color_tex, 0);
    const GLint filter = tex_linear_ ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &surf.fbo);
    GLint prev_fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, surf.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, surf.color_tex, 0);

    if (with_depth) {
        glGenRenderbuffers(1, &surf.depth_rbo);
        glBindRenderbuffer(GL_RENDERBUFFER, surf.depth_rbo);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, surf.depth_rbo);
        glBindRenderbuffer(GL_RENDERBUFFER, 0);
    }

    // Clear newly allocated surface to transparent black + depth 1.0
    const bool scissor = gl_.scissor_enabled();
    gl_.set_scissor(false);
    GLboolean color_mask[4]{};
    GLboolean depth_mask{};
    glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    const GLfloat transparent[4]{};
    glClearBufferfv(GL_COLOR, 0, transparent);
    if (with_depth) {
        glStencilMask(0xffffffffu);
        glClearBufferfi(GL_DEPTH_STENCIL, 0, 1.0f, 0);
        glStencilMask(gl_.stencil().write_mask);
    }
    glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
    glDepthMask(depth_mask);
    gl_.set_scissor(scissor, gl_.scissor_x(), gl_.scissor_y(), gl_.scissor_w(), gl_.scissor_h());

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));

    surf.width = w;
    surf.height = h;
    surf.has_depth = with_depth;
    surf.alive = true;
}

void Renderer2D::destroy_surface_gpu(GpuSurface& surf) {
    if (surf.depth_rbo != 0u) {
        glDeleteRenderbuffers(1, &surf.depth_rbo);
        surf.depth_rbo = 0u;
    }
    if (surf.fbo != 0u) {
        glDeleteFramebuffers(1, &surf.fbo);
        surf.fbo = 0u;
    }
    if (surf.color_tex != 0u) {
        if (current_batch_tex_ == surf.color_tex) current_batch_tex_ = 0u;
        gl_.bind_texture_2d(0, 0);
        glDeleteTextures(1, &surf.color_tex);
        surf.color_tex = 0u;
    }
    surf.width = 0;
    surf.height = 0;
    surf.alive = false;
}

Renderer2D::GpuSurface* Renderer2D::find_surface(std::int32_t id) noexcept {
    if (id == 0) {
        return app_surface_.alive ? &app_surface_ : nullptr;
    }
    const auto it = user_surfaces_.find(id);
    if (it == user_surfaces_.end() || !it->second.alive) return nullptr;
    return &it->second;
}

const Renderer2D::GpuSurface* Renderer2D::find_surface(std::int32_t id) const noexcept {
    if (id == 0) {
        return app_surface_.alive ? &app_surface_ : nullptr;
    }
    const auto it = user_surfaces_.find(id);
    if (it == user_surfaces_.end() || !it->second.alive) return nullptr;
    return &it->second;
}

void Renderer2D::destroy_app_surface() {
    destroy_surface_gpu(app_surface_);
    app_w_ = 0;
    app_h_ = 0;
}

void Renderer2D::ensure_app_surface(int width, int height) {
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    if (app_surface_.alive && app_w_ == w && app_h_ == h) {
        return;
    }
    app_surface_.id = 0;
    create_surface_gpu(app_surface_, w, h, true);
    app_w_ = w;
    app_h_ = h;
    // Update cached texture handle for surface 0 if already registered
    auto it = surface_to_tex_handle_.find(0);
    if (it != surface_to_tex_handle_.end() &&
        static_cast<std::size_t>(it->second) < texture_handles_.size()) {
        TextureHandleEntry& e = texture_handles_[static_cast<std::size_t>(it->second)];
        e.gl_tex = app_surface_.color_tex;
        e.width = w;
        e.height = h;
    }
}

void Renderer2D::shutdown() {
    if (!initialized_) return;

    destroy_app_surface();
    destroy_surface_gpu(display_surface_);
    destroy_surface_gpu(fx_scratch_surf_);
    glDeleteSamplers(static_cast<GLsizei>(fx_samplers_.size()), fx_samplers_.data());
    fx_samplers_.fill(0u);
    fx_layer_surface_ = -1;
    if (fx_program_ != 0u) {
        glDeleteProgram(fx_program_);
        fx_program_ = 0u;
    }
    if (fx_vao_ != 0u) {
        glDeleteVertexArrays(1, &fx_vao_);
        fx_vao_ = 0u;
    }
    for (auto& [id, surf] : user_surfaces_) {
        destroy_surface_gpu(surf);
    }
    user_surfaces_.clear();
    surface_stack_.clear();
    current_target_surface_ = -1;

    texture_handles_.clear();
    tpag_to_tex_handle_.clear();
    surface_to_tex_handle_.clear();

    for (auto& [id, gt] : dynamic_gpu_textures_) {
        if (gt.handle != 0u) glDeleteTextures(1, &gt.handle);
    }
    dynamic_gpu_textures_.clear();

    for (const GpuTexture& t : textures_) {
        if (t.handle != 0u) glDeleteTextures(1, &t.handle);
    }
    textures_.clear();
    texture_decode_failed_.clear();
    sheet_to_group_.clear();
    texture_groups_.clear();
    group_name_to_idx_.clear();
    uploaded_texture_count_ = 0u;
    total_texture_uploads_ = 0u;
    resident_texture_bytes_ = 0u;
    peak_resident_texture_bytes_ = 0u;

    for (GpuTexture& pt : particle_shape_tex_) {
        if (pt.handle != 0u) {
            glDeleteTextures(1, &pt.handle);
            pt = {};
        }
    }
    if (builtin_font_tex_.handle != 0u) {
        glDeleteTextures(1, &builtin_font_tex_.handle);
        builtin_font_tex_ = {};
    }
    font_glyph_maps_.clear();
    if (white_tex_ != 0u) { glDeleteTextures(1, &white_tex_); white_tex_ = 0u; }
    for (auto& [vb_id, vbo] : frozen_vbos_) {
        if (vbo != 0u) glDeleteBuffers(1, &vbo);
    }
    frozen_vbos_.clear();
    if (custom_dyn_vbo_ != 0u) { glDeleteBuffers(1, &custom_dyn_vbo_); custom_dyn_vbo_ = 0u; }
    if (custom_vao_ != 0u) { glDeleteVertexArrays(1, &custom_vao_); custom_vao_ = 0u; }
    shaders_.shutdown();
    active_shader_ = -1;
    sdf_auto_shader_active_ = false;
    if (vbo_ != 0u) { glDeleteBuffers(1, &vbo_); vbo_ = 0u; }
    if (vao_ != 0u) { glDeleteVertexArrays(1, &vao_); vao_ = 0u; }
    if (program_ != 0u) { glDeleteProgram(program_); program_ = 0u; }

    gl_.reset_cache();
    initialized_ = false;
}

std::int32_t Renderer2D::surface_create(int width, int height) {
    if (!initialized_) return -1;
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    flush();
    const std::int32_t id = next_surface_id_++;
    GpuSurface surf{};
    surf.id = id;
    create_surface_gpu(surf, w, h, !surface_depth_disable_);
    user_surfaces_[id] = surf;
    return id;
}

void Renderer2D::surface_free(std::int32_t id) {
    if (!initialized_ || id <= 0) return; // application_surface (0) is never freed by user code
    auto it = user_surfaces_.find(id);
    if (it == user_surfaces_.end()) return;
    if (current_target_surface_ == id ||
        std::any_of(surface_stack_.begin(), surface_stack_.end(),
                    [id](const SurfaceStackEntry& saved) { return saved.target_id == id; })) return;
    flush();
    destroy_surface_gpu(it->second);
    user_surfaces_.erase(it);
    auto th = surface_to_tex_handle_.find(id);
    if (th != surface_to_tex_handle_.end()) {
        if (static_cast<std::size_t>(th->second) < texture_handles_.size()) {
            texture_handles_[static_cast<std::size_t>(th->second)].gl_tex = 0u;
        }
        surface_to_tex_handle_.erase(th);
    }
}

bool Renderer2D::surface_exists(std::int32_t id) const noexcept {
    if (!initialized_) return false;
    return find_surface(id) != nullptr;
}

bool Renderer2D::surface_resize(std::int32_t id, int w, int h) {
    if (!initialized_ || w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;
    if (id == application_surface_id()) {
        requested_app_w_ = w;
        requested_app_h_ = h;
        return true;
    }
    GpuSurface* surf = find_surface(id);
    if (surf == nullptr || current_target_surface_ == id ||
        std::any_of(surface_stack_.begin(), surface_stack_.end(),
                    [id](const SurfaceStackEntry& saved) { return saved.target_id == id; })) return false;
    if (surf->width == w && surf->height == h) return true;
    flush();
    create_surface_gpu(*surf, w, h, surf->has_depth);
    auto th = surface_to_tex_handle_.find(id);
    if (th != surface_to_tex_handle_.end() &&
        static_cast<std::size_t>(th->second) < texture_handles_.size()) {
        TextureHandleEntry& e = texture_handles_[static_cast<std::size_t>(th->second)];
        e.gl_tex = surf->color_tex;
        e.width = w;
        e.height = h;
    }
    return true;
}

int Renderer2D::surface_get_width(std::int32_t id) const noexcept {
    const GpuSurface* s = find_surface(id);
    return (s != nullptr) ? s->width : 0;
}

int Renderer2D::surface_get_height(std::int32_t id) const noexcept {
    const GpuSurface* s = find_surface(id);
    return (s != nullptr) ? s->height : 0;
}

bool Renderer2D::surface_set_target(std::int32_t id) {
    if (!initialized_) return false;
    GpuSurface* surf = find_surface(id);
    if (surf == nullptr) return false;
    flush();

    SurfaceStackEntry saved{};
    saved.target_id = current_target_surface_;
    saved.vp_x = gl_.viewport_x();
    saved.vp_y = gl_.viewport_y();
    saved.vp_w = gl_.viewport_w();
    saved.vp_h = gl_.viewport_h();
    saved.scissor_en = gl_.scissor_enabled();
    saved.sc_x = gl_.scissor_x();
    saved.sc_y = gl_.scissor_y();
    saved.sc_w = gl_.scissor_w();
    saved.sc_h = gl_.scissor_h();
    saved.view_mat = view_mat_;
    saved.proj_mat = proj_mat_;
    saved.proj_is_ortho = proj_is_ortho_;
    saved.va_x = cur_va_x_;
    saved.va_y = cur_va_y_;
    saved.va_w = cur_va_w_;
    saved.va_h = cur_va_h_;
    saved.va_a = cur_va_a_;
    saved.in_gui = in_gui_;
    surface_stack_.push_back(saved);

    current_target_surface_ = id;
    in_gui_ = false;
    gl_.bind_framebuffer(surf->fbo);
    gl_.set_scissor(false);
    gl_.set_viewport(0, 0, surf->width, surf->height);
    gl_.set_blend_enabled(blend_enabled_);
    gl_.set_depth_test(d3d_hidden_);
    gl_.set_depth_write(d3d_zwrite_);
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
    set_view_area(0.0f, 0.0f, static_cast<float>(surf->width), static_cast<float>(surf->height), 0.0f);
    return true;
}

bool Renderer2D::surface_reset_target() {
    if (!initialized_ || surface_stack_.empty()) return false;
    flush();
    const SurfaceStackEntry saved = surface_stack_.back();
    surface_stack_.pop_back();

    current_target_surface_ = saved.target_id;
    in_gui_ = saved.in_gui;
    const GpuSurface* surf = find_surface(current_target_surface_);
    gl_.bind_framebuffer(surf != nullptr ? surf->fbo : display_surface_.fbo);
    if (saved.vp_w > 0 && saved.vp_h > 0) {
        gl_.set_viewport(saved.vp_x, saved.vp_y, saved.vp_w, saved.vp_h);
    } else if (surf != nullptr) {
        gl_.set_viewport(0, 0, surf->width, surf->height);
    }
    gl_.set_scissor(saved.scissor_en, saved.sc_x, saved.sc_y, saved.sc_w, saved.sc_h);
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
    view_mat_ = saved.view_mat;
    proj_mat_ = saved.proj_mat;
    proj_is_ortho_ = saved.proj_is_ortho;
    cur_va_x_ = saved.va_x;
    cur_va_y_ = saved.va_y;
    cur_va_w_ = saved.va_w;
    cur_va_h_ = saved.va_h;
    cur_va_a_ = saved.va_a;
    return true;
}

std::int32_t Renderer2D::surface_get_texture(std::int32_t id) {
    const GpuSurface* s = find_surface(id);
    if (s == nullptr) return 0;
    auto it = surface_to_tex_handle_.find(id);
    if (it != surface_to_tex_handle_.end()) {
        TextureHandleEntry& e = texture_handles_[static_cast<std::size_t>(it->second)];
        e.gl_tex = s->color_tex;
        e.width = s->width;
        e.height = s->height;
        return it->second;
    }
    TextureHandleEntry e{};
    e.gl_tex = s->color_tex;
    e.width = s->width;
    e.height = s->height;
    // Offscreen surfaces (app_surface_ and user_surfaces_) are rendered top-down (v=0 is top, v=1 is bottom).
    e.u0 = 0.0f; e.v0 = 0.0f; e.u1 = 1.0f; e.v1 = 1.0f;
    e.is_surface = true;
    e.surface_id = id;
    const std::int32_t hid = static_cast<std::int32_t>(texture_handles_.size());
    texture_handles_.push_back(e);
    surface_to_tex_handle_[id] = hid;
    return hid;
}

std::uint32_t Renderer2D::surface_getpixel_ext(std::int32_t id, int x, int y) {
    return read_pixel(find_surface(id), x, y);
}

std::uint32_t Renderer2D::draw_getpixel_ext(int x, int y) {
    return read_pixel(current_target_surface_ < 0 ? &display_surface_ : find_surface(current_target_surface_), x, y);
}

std::uint32_t Renderer2D::read_pixel(const GpuSurface* s, int x, int y) {
    if (!initialized_) return 0u;
    if (s == nullptr || x < 0 || y < 0 || x >= s->width || y >= s->height) return 0u;
    flush();
    GLint saved_read_fbo = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved_read_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s->fbo);
    std::uint8_t px[4]{0, 0, 0, 0};
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    const int gl_y = (s == &display_surface_) ? (s->height - 1 - y) : y;
    glReadPixels(x, gl_y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(saved_read_fbo));
    return static_cast<std::uint32_t>(px[0]) |
           (static_cast<std::uint32_t>(px[1]) << 8u) |
           (static_cast<std::uint32_t>(px[2]) << 16u) |
           (static_cast<std::uint32_t>(px[3]) << 24u);
}

std::uint32_t Renderer2D::surface_getpixel(std::int32_t id, int x, int y) {
    return surface_getpixel_ext(id, x, y) & 0x00FFFFFFu;
}

void Renderer2D::surface_copy(std::int32_t dst_id, float x, float y, std::int32_t src_id) {
    const GpuSurface* src = find_surface(src_id);
    if (src == nullptr) return;
    surface_copy_part(dst_id, x, y, src_id, 0.0f, 0.0f, static_cast<float>(src->width), static_cast<float>(src->height));
}

void Renderer2D::surface_copy_part(
    std::int32_t dst_id, float x, float y, std::int32_t src_id,
    float xs, float ys, float ws, float hs) {
    if (!initialized_ || dst_id == src_id) return;
    if (!surface_exists(dst_id) || !surface_exists(src_id)) return;
    if (!surface_set_target(dst_id)) return;
    const bool prev_fog = fog_enable_;
    const bool prev_light = lighting_enable_;
    const bool prev_at = alpha_test_enable_;
    const bool prev_depth = d3d_hidden_;
    const std::int32_t prev_shader = active_shader_;
    const Mat4 prev_world = world_mat_;
    fog_enable_ = false;
    lighting_enable_ = false;
    alpha_test_enable_ = false;
    active_shader_ = -1;
    world_mat_ = Mat4::identity();
    gl_.set_depth_test(false);
    gl_.set_blend_enabled(false);
    draw_surface_part_ext(src_id, xs, ys, ws, hs, x, y, 1.0f, 1.0f, 0xFFFFFFu, 1.0f);
    flush();
    gl_.set_blend_enabled(blend_enabled_);
    gl_.set_depth_test(prev_depth);
    fog_enable_ = prev_fog;
    lighting_enable_ = prev_light;
    alpha_test_enable_ = prev_at;
    active_shader_ = prev_shader;
    world_mat_ = prev_world;
    surface_reset_target();
}

bool Renderer2D::read_surface_rgba(
    std::int32_t id, int x, int y, int w, int h, std::vector<std::uint8_t>& out_rgba) {
    if (!initialized_) return false;
    const GpuSurface* s = find_surface(id);
    if (s == nullptr) return false;
    const int rx = std::clamp(x, 0, s->width);
    const int ry = std::clamp(y, 0, s->height);
    const int rw = std::clamp(w, 0, s->width - rx);
    const int rh = std::clamp(h, 0, s->height - ry);
    if (rw <= 0 || rh <= 0) return false;
    read_surface_pixels(*s, rx, ry, rw, rh, out_rgba);
    return true;
}

void Renderer2D::read_surface_pixels(const GpuSurface& surface, int rx, int ry, int rw, int rh,
                                     std::vector<std::uint8_t>& out_rgba) {
    flush();
    const std::size_t total = static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh) * 4u;
    GLint saved_read_fbo = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved_read_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, surface.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (&surface == &display_surface_) {
        std::vector<std::uint8_t> raw(total);
        glReadPixels(rx, surface.height - (ry + rh), rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(saved_read_fbo));
        const std::size_t row_bytes = static_cast<std::size_t>(rw) * 4u;
        out_rgba.resize(total);
        for (int row = 0; row < rh; ++row) {
            std::memcpy(
                out_rgba.data() + static_cast<std::size_t>(row) * row_bytes,
                raw.data() + static_cast<std::size_t>(rh - 1 - row) * row_bytes,
                row_bytes);
        }
    } else {
        out_rgba.resize(total);
        glReadPixels(rx, ry, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, out_rgba.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(saved_read_fbo));
    }
}

bool Renderer2D::surface_save(std::int32_t id, const VirtualFileSystem& vfs, std::string_view filename) {
    const GpuSurface* s = find_surface(id);
    if (s == nullptr) return false;
    return save_surface_region(*s, vfs, filename, 0, 0, s->width, s->height);
}

bool Renderer2D::surface_save_part(std::int32_t id, const VirtualFileSystem& vfs, std::string_view filename,
                                   int x, int y, int w, int h) {
    const GpuSurface* s = find_surface(id);
    return s != nullptr && save_surface_region(*s, vfs, filename, x, y, w, h);
}

bool Renderer2D::screen_save(const VirtualFileSystem& vfs, std::string_view filename) {
    return screen_save_part(vfs, filename, 0, 0, display_surface_.width, display_surface_.height);
}

bool Renderer2D::screen_save_part(const VirtualFileSystem& vfs, std::string_view filename, int x, int y, int w, int h) {
    return save_surface_region(display_surface_, vfs, filename, x, y, w, h);
}

bool Renderer2D::save_surface_region(const GpuSurface& surface, const VirtualFileSystem& vfs, std::string_view filename,
                                     int x, int y, int w, int h) {
    if (!initialized_ || !surface.alive || w <= 0 || h <= 0) return false;
    const int x0 = std::clamp(x, 0, surface.width);
    const int y0 = std::clamp(y, 0, surface.height);
    const int x1 = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(x) + w, 0, surface.width));
    const int y1 = static_cast<int>(std::clamp<std::int64_t>(static_cast<std::int64_t>(y) + h, 0, surface.height));
    const int rw = x1 - x0;
    const int rh = y1 - y0;
    if (rw <= 0 || rh <= 0) return false;
    std::vector<std::uint8_t> rgba;
    read_surface_pixels(surface, x0, y0, rw, rh, rgba);
    if (&surface == &display_surface_) {
        for (std::size_t i = 3; i < rgba.size(); i += 4u) rgba[i] = 255u;
    }
    std::vector<std::uint8_t> png;
    const auto append = [](void* context, void* bytes, int size) {
        auto& output = *static_cast<std::vector<std::uint8_t>*>(context);
        const auto* first = static_cast<const std::uint8_t*>(bytes);
        output.insert(output.end(), first, first + size);
    };
    return stbi_write_png_to_func(append, &png, rw, rh, 4, rgba.data(), rw * 4) != 0 &&
           vfs.write_save_file(filename, png);
}

void Renderer2D::draw_surface_general(
    std::int32_t id,
    float left, float top, float width, float height,
    float x, float y,
    float xscale, float yscale, float angle_deg,
    std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4,
    float alpha) {
    if (!initialized_) return;
    const GpuSurface* s = find_surface(id);
    if (s == nullptr || s->width <= 0 || s->height <= 0) return;

    const float inv_w = 1.0f / static_cast<float>(s->width);
    const float inv_h = 1.0f / static_cast<float>(s->height);
    const float u0 = left * inv_w;
    const float u1 = (left + width) * inv_w;
    // Offscreen FBO surfaces are stored top-down (v=0 is top y=0, v=1 is bottom y=height).
    const float v0 = top * inv_h;
    const float v1 = (top + height) * inv_h;

    const float w_s = width * xscale;
    const float h_s = height * yscale;
    const std::uint32_t p1 = pack_bgr_alpha(c1, alpha);
    const std::uint32_t p2 = pack_bgr_alpha(c2, alpha);
    const std::uint32_t p3 = pack_bgr_alpha(c3, alpha);
    const std::uint32_t p4 = pack_bgr_alpha(c4, alpha);

    if (std::fabs(angle_deg) < 1e-4f) {
        push_quad(s->color_tex,
                  x, y, u0, v0, p1,
                  x + w_s, y, u1, v0, p2,
                  x + w_s, y + h_s, u1, v1, p3,
                  x, y + h_s, u0, v1, p4);
        return;
    }

    const float rad = angle_deg * (kPi / 180.0f);
    const float c = std::cos(rad);
    const float sn = std::sin(rad);
    auto rx = [&](float dx, float dy) { return x + dx * c + dy * sn; };
    auto ry = [&](float dx, float dy) { return y - dx * sn + dy * c; };

    push_quad(s->color_tex,
              rx(0, 0), ry(0, 0), u0, v0, p1,
              rx(w_s, 0), ry(w_s, 0), u1, v0, p2,
              rx(w_s, h_s), ry(w_s, h_s), u1, v1, p3,
              rx(0, h_s), ry(0, h_s), u0, v1, p4);
}

void Renderer2D::draw_surface_ext(
    std::int32_t id, float x, float y, float xscale, float yscale,
    float angle_deg, std::uint32_t bgr, float alpha) {
    const GpuSurface* s = find_surface(id);
    if (s == nullptr) return;
    draw_surface_general(id, 0.0f, 0.0f, static_cast<float>(s->width), static_cast<float>(s->height),
                         x, y, xscale, yscale, angle_deg, bgr, bgr, bgr, bgr, alpha);
}

void Renderer2D::draw_surface_part_ext(
    std::int32_t id, float left, float top, float width, float height,
    float x, float y, float xscale, float yscale, std::uint32_t bgr, float alpha) {
    draw_surface_general(id, left, top, width, height, x, y, xscale, yscale, 0.0f, bgr, bgr, bgr, bgr, alpha);
}

void Renderer2D::draw_surface_stretched_ext(
    std::int32_t id, float x, float y, float w, float h, std::uint32_t bgr, float alpha) {
    const GpuSurface* s = find_surface(id);
    if (s == nullptr || s->width <= 0 || s->height <= 0) return;
    draw_surface_general(id, 0.0f, 0.0f, static_cast<float>(s->width), static_cast<float>(s->height),
                         x, y, w / static_cast<float>(s->width), h / static_cast<float>(s->height),
                         0.0f, bgr, bgr, bgr, bgr, alpha);
}

void Renderer2D::draw_surface_tiled_ext(
    std::int32_t id, float x, float y, float xscale, float yscale,
    std::uint32_t bgr, float alpha, float view_x, float view_y, float view_w, float view_h) {
    const GpuSurface* s = find_surface(id);
    if (s == nullptr) return;
    const float sw = static_cast<float>(s->width) * std::fabs(xscale);
    const float sh = static_cast<float>(s->height) * std::fabs(yscale);
    if (sw < 1.0f || sh < 1.0f) return;
    const float sx = x - std::floor((x - view_x) / sw) * sw - sw;
    const float sy = y - std::floor((y - view_y) / sh) * sh - sh;
    const float ex = view_x + view_w + sw;
    const float ey = view_y + view_h + sh;
    for (float ty = sy; ty < ey; ty += sh) {
        for (float tx = sx; tx < ex; tx += sw) {
            draw_surface_ext(id, tx, ty, xscale, yscale, 0.0f, bgr, alpha);
        }
    }
}

// ---------------------------------------------------------------------------
// Unified Texture Handles (for d3d_draw_*, draw_primitive_begin_texture, etc.)
// ---------------------------------------------------------------------------

std::int32_t Renderer2D::register_tpag_texture(std::int32_t tpag_index) {
    if (!initialized_ || tpag_index == -1) return 0;
    auto it = tpag_to_tex_handle_.find(tpag_index);
    if (it != tpag_to_tex_handle_.end()) {
        const auto sheet = texture_handles_[it->second].sheet_id;
        if (sheet >= 0 && !ensure_texture_loaded(sheet)) return 0;
        return it->second;
    }

    if (is_dynamic_image_tpag(tpag_index)) {
        const GpuTexture* gt = ensure_dynamic_image_loaded(decode_dynamic_image_tpag(tpag_index));
        if (gt == nullptr) return 0;
        TextureHandleEntry e{};
        e.gl_tex = gt->handle;
        e.width = gt->width;
        e.height = gt->height;
        const std::int32_t hid = static_cast<std::int32_t>(texture_handles_.size());
        texture_handles_.push_back(e);
        tpag_to_tex_handle_[tpag_index] = hid;
        return hid;
    }

    if (data_ == nullptr || tpag_index < 0 || static_cast<std::size_t>(tpag_index) >= data_->tpag_items.size()) {
        return 0;
    }
    const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(tpag_index)];
    const GpuTexture* sheet_tex = ensure_texture_loaded(tp.sheet_id);
    if (sheet_tex == nullptr) return 0;

    const auto uvs = data_->tpag_uvs(tpag_index);
    TextureHandleEntry e{};
    e.sheet_id = tp.sheet_id;
    e.width = sheet_tex->width;
    e.height = sheet_tex->height;
    e.u0 = uvs[0];
    e.v0 = uvs[1];
    e.u1 = uvs[2];
    e.v1 = uvs[3];
    const std::int32_t hid = static_cast<std::int32_t>(texture_handles_.size());
    texture_handles_.push_back(e);
    tpag_to_tex_handle_[tpag_index] = hid;
    return hid;
}

std::int32_t Renderer2D::get_sprite_texture(std::int32_t sprite_index, std::int32_t subimg) {
    const SpriteAsset* spr = (assets_ != nullptr)
        ? assets_->get_sprite_asset(sprite_index)
        : (data_ != nullptr && sprite_index >= 0 && static_cast<std::size_t>(sprite_index) < data_->sprites.size()
            ? &data_->sprites[static_cast<std::size_t>(sprite_index)] : nullptr);
    if (spr == nullptr || spr->frame_tpag_indices.empty()) return 0;
    const std::int32_t n = static_cast<std::int32_t>(spr->frame_tpag_indices.size());
    std::int32_t f = subimg % n;
    if (f < 0) f += n;
    return register_tpag_texture(spr->frame_tpag_indices[static_cast<std::size_t>(f)]);
}

std::int32_t Renderer2D::get_background_texture(std::int32_t bg_index) {
    std::int32_t tpag = -1;
    if (assets_ != nullptr) {
        const RuntimeBackground* rb = assets_->get_background(bg_index);
        if (rb != nullptr) tpag = rb->asset.tpag_index;
    } else if (data_ != nullptr && bg_index >= 0 && static_cast<std::size_t>(bg_index) < data_->backgrounds.size()) {
        tpag = data_->backgrounds[static_cast<std::size_t>(bg_index)].tpag_index;
    }
    return register_tpag_texture(tpag);
}

std::int32_t Renderer2D::get_font_texture(std::int32_t font_index) {
    std::int32_t tpag = -1;
    if (assets_ != nullptr) {
        const RuntimeFont* rf = assets_->get_font(font_index);
        if (rf != nullptr) tpag = rf->asset.tpag_index;
    } else if (data_ != nullptr && font_index >= 0 && static_cast<std::size_t>(font_index) < data_->fonts.size()) {
        tpag = data_->fonts[static_cast<std::size_t>(font_index)].tpag_index;
    }
    return register_tpag_texture(tpag);
}

float Renderer2D::texture_get_width(std::int32_t tex_id) const noexcept {
    if (tex_id <= 0 || static_cast<std::size_t>(tex_id) >= texture_handles_.size()) return 1.0f;
    return 1.0f; // In GM, texture_get_width returns UV normalized width (1.0 for standalone textures)
}

float Renderer2D::texture_get_height(std::int32_t tex_id) const noexcept {
    if (tex_id <= 0 || static_cast<std::size_t>(tex_id) >= texture_handles_.size()) return 1.0f;
    return 1.0f;
}

float Renderer2D::texture_get_texel_width(std::int32_t tex_id) const noexcept {
    if (tex_id <= 0 || static_cast<std::size_t>(tex_id) >= texture_handles_.size()) return 1.0f;
    const int w = texture_handles_[static_cast<std::size_t>(tex_id)].width;
    return (w > 0) ? (1.0f / static_cast<float>(w)) : 1.0f;
}

float Renderer2D::texture_get_texel_height(std::int32_t tex_id) const noexcept {
    if (tex_id <= 0 || static_cast<std::size_t>(tex_id) >= texture_handles_.size()) return 1.0f;
    const int h = texture_handles_[static_cast<std::size_t>(tex_id)].height;
    return (h > 0) ? (1.0f / static_cast<float>(h)) : 1.0f;
}

void Renderer2D::set_texture_interpolation(bool linear) {
    if (tex_linear_ == linear) return;
    flush();
    tex_linear_ = linear;
    texture_filter_ = linear ? GL_LINEAR : GL_NEAREST;
}

void Renderer2D::set_texture_repeat(bool repeat) {
    if (tex_repeat_ == repeat) return;
    flush();
    tex_repeat_ = repeat;
}

std::uint32_t Renderer2D::resolve_texture_handle(std::int32_t tex_id) const noexcept {
    if (tex_id <= 0 || static_cast<std::size_t>(tex_id) >= texture_handles_.size()) return white_tex_;
    const auto& entry = texture_handles_[static_cast<std::size_t>(tex_id)];
    auto texture = entry.gl_tex;
    if (entry.is_surface) {
        const auto* surface = find_surface(entry.surface_id);
        texture = surface ? surface->color_tex : 0u;
    } else if (entry.sheet_id >= 0) {
        texture = textures_[static_cast<std::size_t>(entry.sheet_id)].handle;
    }
    return texture ? texture : white_tex_;
}

// ---------------------------------------------------------------------------
// Frame, View, GUI & Presentation
// ---------------------------------------------------------------------------

void Renderer2D::set_ortho_2d(float left, float right, float bottom, float top) {
    flush();
    view_mat_ = Mat4::identity();
    proj_mat_ = Mat4::ortho_2d(left, right, bottom, top);
    proj_is_ortho_ = true;
}

void Renderer2D::set_view_area(float x, float y, float w, float h, float angle_deg) {
    flush();
    cur_va_x_ = x;
    cur_va_y_ = y;
    cur_va_w_ = (std::fabs(w) > 1e-4f) ? w : 640.0f;
    cur_va_h_ = (std::fabs(h) > 1e-4f) ? h : 480.0f;
    cur_va_a_ = angle_deg;
    if (d3d_mode_ && d3d_perspective_) {
        d3d_set_projection_perspective(x, y, cur_va_w_, cur_va_h_, angle_deg);
    } else if (std::fabs(angle_deg) >= 1e-4f || d3d_mode_) {
        d3d_set_projection_ortho(x, y, cur_va_w_, cur_va_h_, angle_deg);
    } else {
        set_ortho_2d(x, x + cur_va_w_, y + cur_va_h_, y);
    }
}

void Renderer2D::begin_frame(int app_width, int app_height, int window_width, int window_height) {
    if (!initialized_) return;
    frame_draw_calls_ = 0;
    surface_stack_.clear();
    const int ww = std::max(1, window_width);
    const int wh = std::max(1, window_height);
    if (display_surface_.width != ww || display_surface_.height != wh) {
        create_surface_gpu(display_surface_, ww, wh, true);
    }
    if (app_surface_enabled_) {
        ensure_app_surface(requested_app_w_ > 0 ? requested_app_w_ : app_width,
                           requested_app_h_ > 0 ? requested_app_h_ : app_height);
    } else {
        if (app_surface_.alive) destroy_app_surface();
        app_w_ = ww;
        app_h_ = wh;
    }
    last_present_rect_ = fit_to_window(app_w_, app_h_, ww, wh);
    gl_.set_blend_enabled(true);
    gl_.set_blend_mode(blend_mode_);
    gl_.set_depth_write(d3d_zwrite_);
    gl_.set_color_write(true, true, true, true);
    begin_display();
    if (d3d_mode_ || d3d_hidden_) {
        gl_.clear(false, true, true);
    }
}

void Renderer2D::begin_room() {
    flush();
    current_target_surface_ = app_surface_.alive ? 0 : -1;
    gl_.bind_framebuffer(app_surface_.alive ? app_surface_.fbo : display_surface_.fbo);
    gl_.set_scissor(false);
    gl_.set_viewport(0, 0, app_w_, app_h_);
    gl_.set_depth_test(d3d_hidden_);
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
    world_mat_ = Mat4::identity();
    set_view_area(0.0f, 0.0f, static_cast<float>(app_w_), static_cast<float>(app_h_), 0.0f);
}

void Renderer2D::begin_display() {
    flush();
    while (!surface_stack_.empty()) surface_reset_target();
    current_target_surface_ = -1;
    in_gui_ = false;
    gl_.bind_framebuffer(display_surface_.fbo);
    gl_.set_scissor(false);
    gl_.set_viewport(0, 0, display_surface_.width, display_surface_.height);
    gl_.set_depth_test(false);
    gl_.set_cull_mode(0, false);
    world_mat_ = Mat4::identity();
    set_ortho_2d(0, static_cast<float>(display_surface_.width),
                 static_cast<float>(display_surface_.height), 0);
}

void Renderer2D::composite_application_surface() {
    if (!app_surface_.alive || !app_surface_draw_enabled_) return;
    flush();
    const PresentRect& pr = last_present_rect_;

    const std::int32_t prev_target = current_target_surface_;
    const std::int32_t prev_shader = active_shader_;
    const bool prev_fog = fog_enable_;
    const bool prev_light = lighting_enable_;
    const bool prev_at = alpha_test_enable_;
    const bool prev_rep = tex_repeat_;
    const float prev_depth = d3d_depth_;
    const Mat4 prev_world = world_mat_;
    const Mat4 prev_view = view_mat_;
    const Mat4 prev_proj = proj_mat_;

    current_target_surface_ = -1;
    active_shader_ = -1;
    fog_enable_ = false;
    lighting_enable_ = false;
    alpha_test_enable_ = false;
    tex_repeat_ = false;
    d3d_depth_ = 0.0f;
    world_mat_ = Mat4::identity();

    gl_.bind_framebuffer(display_surface_.fbo);
    gl_.set_scissor(false);
    gl_.set_viewport(0, 0, display_surface_.width, display_surface_.height);
    gl_.set_depth_test(false);
    gl_.set_cull_mode(0, false);
    gl_.set_blend_enabled(false);
    set_ortho_2d(0.0f, static_cast<float>(display_surface_.width),
                 static_cast<float>(display_surface_.height), 0.0f);

    const float x0 = static_cast<float>(pr.x);
    const float y0 = static_cast<float>(pr.y);
    const float x1 = static_cast<float>(pr.x + pr.width);
    const float y1 = static_cast<float>(pr.y + pr.height);
    // app_surface_ is top-down (v=0 top, v=1 bottom); display_surface_ ortho maps y0 to top.
    if (gl_.stencil().enabled) glDisable(GL_STENCIL_TEST);
    push_quad(app_surface_.color_tex,
              x0, y0, 0.0f, 0.0f, 0xFFFFFFFFu,
              x1, y0, 1.0f, 0.0f, 0xFFFFFFFFu,
              x1, y1, 1.0f, 1.0f, 0xFFFFFFFFu,
              x0, y1, 0.0f, 1.0f, 0xFFFFFFFFu);
    flush();
    if (gl_.stencil().enabled) glEnable(GL_STENCIL_TEST);

    current_target_surface_ = prev_target;
    active_shader_ = prev_shader;
    fog_enable_ = prev_fog;
    lighting_enable_ = prev_light;
    alpha_test_enable_ = prev_at;
    tex_repeat_ = prev_rep;
    d3d_depth_ = prev_depth;
    world_mat_ = prev_world;
    view_mat_ = prev_view;
    proj_mat_ = prev_proj;
    gl_.set_blend_enabled(blend_enabled_);
    gl_.set_blend_mode(blend_mode_);
    gl_.set_depth_test(d3d_hidden_);
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
}

void Renderer2D::begin_view(
    float view_x, float view_y, float view_w, float view_h,
    int port_x, int port_y, int port_w, int port_h,
    float angle_deg, std::int32_t target_surface_id) {
    if (!initialized_) return;
    flush();
    in_gui_ = false;

    const GpuSurface* custom_surf = (target_surface_id > 0) ? find_surface(target_surface_id) : nullptr;
    if (custom_surf != nullptr) {
        current_target_surface_ = target_surface_id;
        gl_.bind_framebuffer(custom_surf->fbo);
        gl_.set_viewport(0, 0, custom_surf->width, custom_surf->height);
        gl_.set_scissor(false);
    } else {
        current_target_surface_ = app_surface_.alive ? 0 : -1;
        const int gl_y = target_is_y_flipped() ? port_y : (app_h_ - (port_y + port_h));
        gl_.bind_framebuffer(app_surface_.alive ? app_surface_.fbo : display_surface_.fbo);
        gl_.set_viewport(port_x, gl_y, std::max(1, port_w), std::max(1, port_h));
        gl_.set_scissor(true, port_x, gl_y, std::max(0, port_w), std::max(0, port_h));
    }
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());

    if (d3d_mode_ || d3d_hidden_) {
        gl_.clear(false, true, true);
    }
    world_mat_ = Mat4::identity();
    set_view_area(view_x, view_y, view_w, view_h, angle_deg);
}

void Renderer2D::begin_view_matrices(
    const Mat4& view_mat, const Mat4& proj_mat,
    int port_x, int port_y, int port_w, int port_h,
    std::int32_t target_surface_id) {
    if (!initialized_) return;
    flush();
    in_gui_ = false;

    const GpuSurface* custom_surf = (target_surface_id > 0) ? find_surface(target_surface_id) : nullptr;
    if (custom_surf != nullptr) {
        current_target_surface_ = target_surface_id;
        gl_.bind_framebuffer(custom_surf->fbo);
        gl_.set_viewport(0, 0, custom_surf->width, custom_surf->height);
        gl_.set_scissor(false);
    } else {
        current_target_surface_ = app_surface_.alive ? 0 : -1;
        const int gl_y = target_is_y_flipped() ? port_y : (app_h_ - (port_y + port_h));
        gl_.bind_framebuffer(app_surface_.alive ? app_surface_.fbo : display_surface_.fbo);
        gl_.set_viewport(port_x, gl_y, std::max(1, port_w), std::max(1, port_h));
        gl_.set_scissor(true, port_x, gl_y, std::max(0, port_w), std::max(0, port_h));
    }
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());

    if (d3d_mode_ || d3d_hidden_) {
        gl_.clear(false, true, true);
    }
    world_mat_ = Mat4::identity();
    apply_camera_matrices(view_mat, proj_mat);
}

void Renderer2D::apply_camera_matrices(const Mat4& view, const Mat4& projection) {
    flush();
    view_mat_ = view;
    // GameMaker cameras store the surface projection. The renderer stores the
    // display projection and converts to the current target at draw time.
    proj_mat_ = projection.flipped_clip_y();
    proj_is_ortho_ = false;
}

void Renderer2D::begin_gui(float gui_w, float gui_h) {
    if (!initialized_) return;
    flush();
    in_gui_ = true;
    current_target_surface_ = -1;
    const PresentRect& pr = last_present_rect_;
    const int y = display_surface_.height - pr.y - pr.height;
    gl_.bind_framebuffer(display_surface_.fbo);
    gl_.set_viewport(pr.x, y, pr.width, pr.height);
    gl_.set_scissor(true, pr.x, y, pr.width, pr.height);
    gl_.set_depth_test(false);
    gl_.set_cull_mode(0);
    world_mat_ = Mat4::identity();
    set_ortho_2d(0.0f, gui_w, gui_h, 0.0f);
}

void Renderer2D::set_blend_mode(BlendMode mode) {
    flush();
    blend_mode_ = mode;
    switch (mode) {
        case BlendMode::Normal:   blend_ext_ = {5, 6, 5, 6}; break;
        case BlendMode::Add:      blend_ext_ = {5, 2, 5, 2}; break;
        case BlendMode::Max:      blend_ext_ = {5, 4, 5, 4}; break;
        case BlendMode::Subtract: blend_ext_ = {1, 4, 1, 4}; break;
    }
    if (initialized_) {
        gl_.set_blend_mode(mode);
    }
}

void Renderer2D::set_blend_mode_ext(int gm_src, int gm_dst) {
    flush();
    blend_ext_ = {gm_src, gm_dst, gm_src, gm_dst};
    if (initialized_) {
        gl_.set_blend_func_ext(gm_src, gm_dst);
    }
}

void Renderer2D::set_blend_mode_ext_sepalpha(int gm_src, int gm_dst, int gm_src_a, int gm_dst_a) {
    flush();
    blend_ext_ = {gm_src, gm_dst, gm_src_a, gm_dst_a};
    if (initialized_) {
        gl_.set_blend_func_ext_sepalpha(gm_src, gm_dst, gm_src_a, gm_dst_a);
    }
}

void Renderer2D::set_alpha_test(bool enabled) {
    if (alpha_test_enable_ == enabled) return;
    flush();
    alpha_test_enable_ = enabled;
}

void Renderer2D::set_alpha_test_ref(int ref_0_255) {
    const int clamped = std::clamp(ref_0_255, 0, 255);
    if (alpha_test_ref_ == clamped) return;
    flush();
    alpha_test_ref_ = clamped;
}

void Renderer2D::set_color_write_enable(bool r, bool g, bool b, bool a) {
    flush();
    color_write_ = {r, g, b, a};
    if (initialized_) {
        gl_.set_color_write(r, g, b, a);
    }
}

void Renderer2D::set_circle_precision(int prec) noexcept {
    // GM clamps precision to [4, 64] and rounds to multiple of 4
    int p = std::clamp(prec, 4, 64);
    p = (p / 4) * 4;
    circle_precision_ = std::max(4, p);
}

void Renderer2D::clear_color(std::uint32_t bgr, float alpha) {
    if (!initialized_) return;
    flush();
    const float r = static_cast<float>(bgr & 0xFFu) / 255.0f;
    const float g = static_cast<float>((bgr >> 8u) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((bgr >> 16u) & 0xFFu) / 255.0f;
    gl_.set_clear_color(r, g, b, alpha);
    gl_.clear(true, d3d_mode_ || d3d_hidden_, false);
}

void Renderer2D::apply_current_sampler_params(std::uint32_t tex_handle, int stage) {
    if (tex_handle == 0u || tex_handle == white_tex_) return;
    const bool use_linear = (stage >= 0 && stage < ShaderManager::kMaxTextureStages && stage_filter_override_[static_cast<std::size_t>(stage)])
        ? stage_filter_val_[static_cast<std::size_t>(stage)]
        : tex_linear_;
    const bool use_repeat = (stage >= 0 && stage < ShaderManager::kMaxTextureStages && stage_repeat_override_[static_cast<std::size_t>(stage)])
        ? stage_repeat_val_[static_cast<std::size_t>(stage)]
        : tex_repeat_;
    const GLint filter = use_linear ? GL_LINEAR : GL_NEAREST;
    const GLint wrap = use_repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
}

void Renderer2D::upload_default_shader_uniforms(const Mat4& eff_proj) {
    gl_.bind_program(program_);
    glUniformMatrix4fv(u_world_loc_, 1, GL_FALSE, world_mat_.data());
    glUniformMatrix4fv(u_view_loc_, 1, GL_FALSE, view_mat_.data());
    glUniformMatrix4fv(u_proj_loc_, 1, GL_FALSE, eff_proj.data());
    glUniform1i(u_tex_loc_, 0);
    glUniform1i(u_flat_shading_loc_, d3d_smooth_shading_ ? 0 : 1);

    glUniform1f(u_alpha_test_enable_loc_, alpha_test_enable_ ? 1.0f : 0.0f);
    glUniform1f(u_alpha_test_ref_loc_, (static_cast<float>(alpha_test_ref_) + 0.5f) / 255.0f);

    glUniform1f(u_fog_enable_loc_, fog_enable_ ? 1.0f : 0.0f);
    if (fog_enable_) {
        glUniform1f(u_fog_start_loc_, fog_start_);
        glUniform1f(u_fog_end_loc_, fog_end_);
        glUniform3f(u_fog_color_loc_,
                    static_cast<float>(fog_bgr_ & 0xFFu) / 255.0f,
                    static_cast<float>((fog_bgr_ >> 8u) & 0xFFu) / 255.0f,
                    static_cast<float>((fog_bgr_ >> 16u) & 0xFFu) / 255.0f);
    }

    glUniform1f(u_lighting_enable_loc_, lighting_enable_ ? 1.0f : 0.0f);
    if (lighting_enable_) {
        glUniform3f(u_ambient_color_loc_,
                    static_cast<float>(ambient_bgr_ & 0xFFu) / 255.0f,
                    static_cast<float>((ambient_bgr_ >> 8u) & 0xFFu) / 255.0f,
                    static_cast<float>((ambient_bgr_ >> 16u) & 0xFFu) / 255.0f);
        float pos_dir[32]{};
        float col_type[32]{};
        for (int i = 0; i < 8; ++i) {
            const LightState& L = lights_[static_cast<std::size_t>(i)];
            pos_dir[i * 4 + 0] = L.x;
            pos_dir[i * 4 + 1] = L.y;
            pos_dir[i * 4 + 2] = L.z;
            pos_dir[i * 4 + 3] = L.range;
            col_type[i * 4 + 0] = L.r;
            col_type[i * 4 + 1] = L.g;
            col_type[i * 4 + 2] = L.b;
            col_type[i * 4 + 3] = !L.enabled ? 0.0f : (L.is_point ? -1.0f : 1.0f);
        }
        glUniform4fv(u_light_pos_dir_loc_, 8, pos_dir);
        glUniform4fv(u_light_col_type_loc_, 8, col_type);
    }
}

void Renderer2D::flush() {
    if (!initialized_ || vertices_.empty()) return;

    const Mat4 eff_proj = effective_proj_mat();
    const CompiledShader* custom_sh = nullptr;
    if (active_shader_ >= 0) {
        custom_sh = shaders_.get_shader(active_shader_);
    } else if (sdf_auto_shader_active_) {
        custom_sh = shaders_.get_sdf_shader();
    }

    if (custom_sh != nullptr && custom_sh->compiled && custom_sh->program != 0u) {
        gl_.bind_program(custom_sh->program);
        float light_dirs[32]{};
        float light_pos[32]{};
        float light_cols[32]{};
        if (lighting_enable_) {
            fill_gm_light_arrays(light_dirs, light_pos, light_cols);
        }
        shaders_.upload_gm_builtins(
            *custom_sh,
            world_mat_, view_mat_, eff_proj,
            alpha_test_enable_, (static_cast<float>(alpha_test_ref_) + 0.5f) / 255.0f,
            fog_enable_, fog_start_, fog_end_, fog_bgr_,
            lighting_enable_, ambient_bgr_,
            light_dirs, light_pos, light_cols);
        bind_extra_texture_stages();
    } else {
        upload_default_shader_uniforms(eff_proj);
    }

    const std::uint32_t tex = (current_batch_tex_ != 0u) ? current_batch_tex_ : white_tex_;
    gl_.bind_texture_2d(tex, 0);
    apply_current_sampler_params(tex, 0);

    gl_.bind_vao(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    if (!d3d_smooth_shading_) {
        // Direct3D uses the leading vertex's lit color. GL and WebGL use the
        // last vertex for flat varyings. Keep triangle winding and UVs intact.
        if (current_prim_mode_ == GL_TRIANGLES) {
            for (std::size_t i = 0; i + 2u < vertices_.size(); i += 3u) {
                std::rotate(vertices_.begin() + i, vertices_.begin() + i + 1u, vertices_.begin() + i + 3u);
            }
        } else if (current_prim_mode_ == GL_LINES) {
            for (std::size_t i = 0; i + 1u < vertices_.size(); i += 2u) {
                std::swap(vertices_[i], vertices_[i + 1u]);
            }
        }
    }
    glBufferSubData(
        GL_ARRAY_BUFFER,
        0,
        static_cast<GLsizeiptr>(vertices_.size() * sizeof(BatchVertex)),
        vertices_.data());
    glDrawArrays(static_cast<GLenum>(current_prim_mode_), 0, static_cast<GLsizei>(vertices_.size()));
    vertices_.clear();
    ++frame_draw_calls_;
}

void Renderer2D::end_frame_and_present(int window_width, int window_height, bool keep_aspect) {
    if (!initialized_ || !display_surface_.alive) return;
    flush();
    // Unwind any unclosed user surface targets so the frame presents cleanly
    while (!surface_stack_.empty()) {
        surface_reset_target();
    }
    gl_.set_scissor(false);

    const int ww = std::max(1, window_width);
    const int wh = std::max(1, window_height);

    gl_.bind_framebuffer(0);
    gl_.set_viewport(0, 0, ww, wh);
    gl_.set_color_write(true, true, true, true);
    gl_.set_clear_color(0.0f, 0.0f, 0.0f, 1.0f);
    gl_.clear(true, false, false);

    PresentRect pr{0, 0, ww, wh};
    if (keep_aspect) pr = fit_to_window(display_surface_.width, display_surface_.height, ww, wh);

    // Temporarily save and neutralize 3D/fog/lighting/alpha-test/shader state for clean screen blit
    const std::int32_t prev_target = current_target_surface_;
    const std::int32_t prev_shader = active_shader_;
    const bool prev_fog = fog_enable_;
    const bool prev_light = lighting_enable_;
    const bool prev_at = alpha_test_enable_;
    const bool prev_rep = tex_repeat_;
    const float prev_depth = d3d_depth_;
    const Mat4 prev_world = world_mat_;
    const Mat4 prev_view = view_mat_;
    const Mat4 prev_proj = proj_mat_;

    current_target_surface_ = -1;
    active_shader_ = -1;
    fog_enable_ = false;
    lighting_enable_ = false;
    alpha_test_enable_ = false;
    tex_repeat_ = false;
    d3d_depth_ = 0.0f;
    world_mat_ = Mat4::identity();
    gl_.set_depth_test(false);
    gl_.set_cull_mode(0, false);
    gl_.set_blend_enabled(false);
    set_ortho_2d(0.0f, static_cast<float>(ww), static_cast<float>(wh), 0.0f);

    const float x0 = static_cast<float>(pr.x);
    const float y0 = static_cast<float>(pr.y);
    const float x1 = static_cast<float>(pr.x + pr.width);
    const float y1 = static_cast<float>(pr.y + pr.height);
    if (gl_.stencil().enabled) glDisable(GL_STENCIL_TEST);
    push_quad(
        display_surface_.color_tex,
        x0, y0, 0.0f, 1.0f, 0xFFFFFFFFu,
        x1, y0, 1.0f, 1.0f, 0xFFFFFFFFu,
        x1, y1, 1.0f, 0.0f, 0xFFFFFFFFu,
        x0, y1, 0.0f, 0.0f, 0xFFFFFFFFu);
    flush();
    if (gl_.stencil().enabled) glEnable(GL_STENCIL_TEST);

    current_target_surface_ = prev_target;
    active_shader_ = prev_shader;
    fog_enable_ = prev_fog;
    lighting_enable_ = prev_light;
    alpha_test_enable_ = prev_at;
    tex_repeat_ = prev_rep;
    d3d_depth_ = prev_depth;
    world_mat_ = prev_world;
    view_mat_ = prev_view;
    proj_mat_ = prev_proj;
    gl_.set_blend_enabled(blend_enabled_);
    gl_.set_blend_mode(blend_mode_);
    gl_.set_depth_test(d3d_hidden_);
    gl_.set_cull_mode(cull_mode_, target_is_y_flipped());
}

Status Renderer2D::save_app_surface_png(const std::filesystem::path& path) const {
    const GpuSurface& surface = app_surface_.alive ? app_surface_ : display_surface_;
    if (!initialized_ || !surface.alive || app_w_ <= 0 || app_h_ <= 0) {
        return Error::make(ErrorCode::GraphicsError, "Application surface is not active");
    }

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(app_w_) * static_cast<std::size_t>(app_h_) * 4u);
    GLint saved_read_fbo = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved_read_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, surface.fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, app_w_, app_h_, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(saved_read_fbo));

    const std::size_t row_bytes = static_cast<std::size_t>(app_w_) * 4u;
    const std::uint8_t* png_src = pixels.data();
    std::vector<std::uint8_t> flipped;
    if (&surface == &display_surface_) {
        flipped.resize(pixels.size());
        for (int y = 0; y < app_h_; ++y) {
            std::memcpy(
                flipped.data() + static_cast<std::size_t>(y) * row_bytes,
                pixels.data() + static_cast<std::size_t>(app_h_ - 1 - y) * row_bytes,
                row_bytes);
        }
        png_src = flipped.data();
    }

    const std::string utf8 = path_to_utf8(path);
    if (stbi_write_png(utf8.c_str(), app_w_, app_h_, 4, png_src, static_cast<int>(row_bytes)) == 0) {
        return Error::make(ErrorCode::IoError, log_format("Failed to write PNG '%s'", utf8.c_str()));
    }
    return Status::ok_result();
}

void Renderer2D::set_batch_state(std::uint32_t tex_handle, std::uint32_t prim_mode) {
    const std::uint32_t effective_tex = (tex_handle != 0u) ? tex_handle : white_tex_;
    if (current_batch_tex_ != effective_tex || current_prim_mode_ != prim_mode) {
        flush();
        current_batch_tex_ = effective_tex;
        current_prim_mode_ = prim_mode;
    }
}

void Renderer2D::push_quad(
    std::uint32_t tex_handle,
    float x0, float y0, float u0, float v0, std::uint32_t c0,
    float x1, float y1, float u1, float v1, std::uint32_t c1,
    float x2, float y2, float u2, float v2, std::uint32_t c2,
    float x3, float y3, float u3, float v3, std::uint32_t c3) {
    set_batch_state(tex_handle, GL_TRIANGLES);
    if (vertices_.size() + 6u > kMaxBatchVertices) {
        flush();
    }
    const float z = d3d_depth_;
    vertices_.push_back(BatchVertex{x0, y0, z, 0, 0, 1, u0, v0, c0});
    vertices_.push_back(BatchVertex{x1, y1, z, 0, 0, 1, u1, v1, c1});
    vertices_.push_back(BatchVertex{x2, y2, z, 0, 0, 1, u2, v2, c2});
    vertices_.push_back(BatchVertex{x0, y0, z, 0, 0, 1, u0, v0, c0});
    vertices_.push_back(BatchVertex{x2, y2, z, 0, 0, 1, u2, v2, c2});
    vertices_.push_back(BatchVertex{x3, y3, z, 0, 0, 1, u3, v3, c3});
}

void Renderer2D::push_triangle(
    std::uint32_t tex_handle,
    float x0, float y0, std::uint32_t c0,
    float x1, float y1, std::uint32_t c1,
    float x2, float y2, std::uint32_t c2) {
    set_batch_state(tex_handle, GL_TRIANGLES);
    if (vertices_.size() + 3u > kMaxBatchVertices) {
        flush();
    }
    const float z = d3d_depth_;
    vertices_.push_back(BatchVertex{x0, y0, z, 0, 0, 1, 0.0f, 0.0f, c0});
    vertices_.push_back(BatchVertex{x1, y1, z, 0, 0, 1, 0.0f, 0.0f, c1});
    vertices_.push_back(BatchVertex{x2, y2, z, 0, 0, 1, 0.0f, 0.0f, c2});
}

// ---------------------------------------------------------------------------
// TPAG / Dynamic Image Resolution & Sprites, Backgrounds, Tiles, Particles
// ---------------------------------------------------------------------------

bool Renderer2D::resolve_tpag_or_dynamic(
    std::int32_t tpag_index,
    std::uint32_t& out_tex, int& out_tex_w, int& out_tex_h,
    float& out_u0, float& out_v0, float& out_u1, float& out_v1,
    float& out_tx, float& out_ty, float& out_tw, float& out_th,
    float& out_bw, float& out_bh) {
    if (is_dynamic_image_tpag(tpag_index)) {
        const GpuTexture* gt = ensure_dynamic_image_loaded(decode_dynamic_image_tpag(tpag_index));
        if (gt == nullptr) return false;
        out_tex = gt->handle;
        out_tex_w = gt->width;
        out_tex_h = gt->height;
        out_u0 = 0.0f; out_v0 = 0.0f; out_u1 = 1.0f; out_v1 = 1.0f;
        out_tx = 0.0f; out_ty = 0.0f;
        out_tw = static_cast<float>(gt->width);
        out_th = static_cast<float>(gt->height);
        out_bw = out_tw;
        out_bh = out_th;
        return true;
    }
    if (data_ == nullptr || tpag_index < 0 || static_cast<std::size_t>(tpag_index) >= data_->tpag_items.size()) {
        return false;
    }
    const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(tpag_index)];
    const GpuTexture* tex_ptr = ensure_texture_loaded(tp.sheet_id);
    if (tex_ptr == nullptr || tex_ptr->width <= 0 || tex_ptr->height <= 0) return false;

    const float inv_w = 1.0f / static_cast<float>(tex_ptr->width);
    const float inv_h = 1.0f / static_cast<float>(tex_ptr->height);
    out_tex = tex_ptr->handle;
    out_tex_w = tex_ptr->width;
    out_tex_h = tex_ptr->height;
    out_u0 = static_cast<float>(tp.src_x) * inv_w;
    out_v0 = static_cast<float>(tp.src_y) * inv_h;
    out_u1 = static_cast<float>(tp.src_x + tp.src_w) * inv_w;
    out_v1 = static_cast<float>(tp.src_y + tp.src_h) * inv_h;
    out_tx = static_cast<float>(tp.target_x);
    out_ty = static_cast<float>(tp.target_y);
    out_tw = static_cast<float>(tp.target_w);
    out_th = static_cast<float>(tp.target_h);
    out_bw = static_cast<float>(tp.bound_w > 0 ? tp.bound_w : tp.target_w);
    out_bh = static_cast<float>(tp.bound_h > 0 ? tp.bound_h : tp.target_h);
    return true;
}

void Renderer2D::draw_tpag(
    std::int32_t tpag_index,
    float x, float y, float xscale, float yscale, float angle_deg,
    std::uint32_t bgr, float alpha, float origin_x, float origin_y) {
    if (!initialized_) return;
    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float u0, v0, u1, v1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(tpag_index, tex, tw_px, th_px, u0, v0, u1, v1, tx, ty, tw, th, bw, bh)) {
        return;
    }

    const float lx0 = (tx - origin_x) * xscale;
    const float ly0 = (ty - origin_y) * yscale;
    const float lx1 = (tx + tw - origin_x) * xscale;
    const float ly1 = (ty + th - origin_y) * yscale;
    const std::uint32_t col = pack_bgr_alpha(bgr, alpha);

    if (std::fabs(angle_deg) < 1e-4f) {
        push_quad(tex,
                  x + lx0, y + ly0, u0, v0, col,
                  x + lx1, y + ly0, u1, v0, col,
                  x + lx1, y + ly1, u1, v1, col,
                  x + lx0, y + ly1, u0, v1, col);
        return;
    }

    const float rad = angle_deg * (kPi / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    auto rot_x = [&](float dx, float dy) { return x + dx * c + dy * s; };
    auto rot_y = [&](float dx, float dy) { return y - dx * s + dy * c; };

    push_quad(tex,
              rot_x(lx0, ly0), rot_y(lx0, ly0), u0, v0, col,
              rot_x(lx1, ly0), rot_y(lx1, ly0), u1, v0, col,
              rot_x(lx1, ly1), rot_y(lx1, ly1), u1, v1, col,
              rot_x(lx0, ly1), rot_y(lx0, ly1), u0, v1, col);
}

void Renderer2D::draw_swf_sprite(
    const SpriteAsset& spr,
    std::int32_t frame_idx,
    float x, float y, float xscale, float yscale,
    float angle_deg, std::uint32_t bgr, float alpha) {
    if (!initialized_ || !spr.swf.has_value() || spr.swf->frames.empty()) return;
    const SwfSpriteData& swf = *spr.swf;
    const std::int32_t fc = static_cast<std::int32_t>(swf.frames.size());
    std::int32_t fi = frame_idx % fc;
    if (fi < 0) fi += fc;
    const SwfFrame& frame = swf.frames[static_cast<std::size_t>(fi)];
    if (frame.objects.empty()) return;

    const float rad = angle_deg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const float ox = static_cast<float>(spr.origin_x);
    const float oy = static_cast<float>(spr.origin_y);
    const float tint_r = static_cast<float>(bgr & 0xFFu) / 255.0f;
    const float tint_g = static_cast<float>((bgr >> 8u) & 0xFFu) / 255.0f;
    const float tint_b = static_cast<float>((bgr >> 16u) & 0xFFu) / 255.0f;
    const float tint_a = std::clamp(alpha, 0.0f, 1.0f);
    constexpr float kTwip = 1.0f / 20.0f;

    auto resolve_color = [&](std::uint32_t rgba, const SwfFrameObject& obj) -> std::uint32_t {
        float r = static_cast<float>(rgba & 0xFFu);
        float g = static_cast<float>((rgba >> 8u) & 0xFFu);
        float b = static_cast<float>((rgba >> 16u) & 0xFFu);
        float a = static_cast<float>((rgba >> 24u) & 0xFFu);
        r = std::clamp((r * (static_cast<float>(obj.col_mul[0]) / 256.0f) + static_cast<float>(obj.col_add[0])) * tint_r, 0.0f, 255.0f);
        g = std::clamp((g * (static_cast<float>(obj.col_mul[1]) / 256.0f) + static_cast<float>(obj.col_add[1])) * tint_g, 0.0f, 255.0f);
        b = std::clamp((b * (static_cast<float>(obj.col_mul[2]) / 256.0f) + static_cast<float>(obj.col_add[2])) * tint_b, 0.0f, 255.0f);
        a = std::clamp((a * (static_cast<float>(obj.col_mul[3]) / 256.0f) + static_cast<float>(obj.col_add[3])) * tint_a, 0.0f, 255.0f);
        return (static_cast<std::uint32_t>(std::lround(r)) & 0xFFu) |
               ((static_cast<std::uint32_t>(std::lround(g)) & 0xFFu) << 8u) |
               ((static_cast<std::uint32_t>(std::lround(b)) & 0xFFu) << 16u) |
               ((static_cast<std::uint32_t>(std::lround(a)) & 0xFFu) << 24u);
    };

    for (const SwfFrameObject& obj : frame.objects) {
        const SwfDictItem* item = nullptr;
        if (obj.index >= 0 && static_cast<std::size_t>(obj.index) < swf.dictionary.size()) {
            item = &swf.dictionary[static_cast<std::size_t>(obj.index)];
        } else {
            for (const SwfDictItem& d : swf.dictionary) {
                if (d.id == obj.id) { item = &d; break; }
            }
        }
        if (!item || item->type != 1) continue;

        const auto& m = obj.matrix;
        auto xform = [&](float px, float py, float& out_x, float& out_y) {
            const float lx = ((m[0] * px + m[1] * py + m[2]) * kTwip - ox) * xscale;
            const float ly = ((m[3] * px + m[4] * py + m[5]) * kTwip - oy) * yscale;
            out_x = x + lx * cs + ly * sn;
            out_y = y - lx * sn + ly * cs;
        };

        for (const SwfStyleGroup& sg : item->style_groups) {
            for (const SwfSubShape& ss : sg.sub_shapes) {
                // Fill triangles
                if (!ss.triangles.empty() && !ss.points.empty()) {
                    std::uint32_t base_rgba = 0xFFFFFFFFu;
                    const std::int32_t fs_idx = (ss.fill_style0 > 0) ? ss.fill_style0
                                              : ((ss.fill_style1 > 0) ? ss.fill_style1 : 0);
                    if (fs_idx > 0 && static_cast<std::size_t>(fs_idx - 1) < sg.fill_styles.size()) {
                        const SwfFillStyle& fs = sg.fill_styles[static_cast<std::size_t>(fs_idx - 1)];
                        if (fs.type == 1) {
                            base_rgba = fs.color;
                        } else if (fs.type == 2 && !fs.records.empty()) {
                            base_rgba = fs.records[fs.records.size() / 2u].color;
                        }
                    }
                    const std::uint32_t col = resolve_color(base_rgba, obj);
                    const std::size_t npts = ss.points.size() / 2u;
                    for (std::size_t ti = 0; ti + 2u < ss.triangles.size(); ti += 3u) {
                        const std::uint32_t i0 = ss.triangles[ti + 0u];
                        const std::uint32_t i1 = ss.triangles[ti + 1u];
                        const std::uint32_t i2 = ss.triangles[ti + 2u];
                        if (i0 >= npts || i1 >= npts || i2 >= npts) continue;
                        float x0, y0, x1, y1, x2, y2;
                        xform(ss.points[i0 * 2u], ss.points[i0 * 2u + 1u], x0, y0);
                        xform(ss.points[i1 * 2u], ss.points[i1 * 2u + 1u], x1, y1);
                        xform(ss.points[i2 * 2u], ss.points[i2 * 2u + 1u], x2, y2);
                        push_triangle(white_tex_, x0, y0, col, x1, y1, col, x2, y2, col);
                    }
                }
                // Stroke line triangles
                if (!ss.line_triangles.empty() && !ss.line_points.empty()) {
                    std::uint32_t line_rgba = 0xFF000000u;
                    if (ss.line_style > 0 && static_cast<std::size_t>(ss.line_style - 1) < sg.line_colors.size()) {
                        line_rgba = sg.line_colors[static_cast<std::size_t>(ss.line_style - 1)];
                    }
                    const std::uint32_t col = resolve_color(line_rgba, obj);
                    const std::size_t npts = ss.line_points.size() / 2u;
                    for (std::size_t ti = 0; ti + 2u < ss.line_triangles.size(); ti += 3u) {
                        const std::uint32_t i0 = ss.line_triangles[ti + 0u];
                        const std::uint32_t i1 = ss.line_triangles[ti + 1u];
                        const std::uint32_t i2 = ss.line_triangles[ti + 2u];
                        if (i0 >= npts || i1 >= npts || i2 >= npts) continue;
                        float x0, y0, x1, y1, x2, y2;
                        xform(ss.line_points[i0 * 2u], ss.line_points[i0 * 2u + 1u], x0, y0);
                        xform(ss.line_points[i1 * 2u], ss.line_points[i1 * 2u + 1u], x1, y1);
                        xform(ss.line_points[i2 * 2u], ss.line_points[i2 * 2u + 1u], x2, y2);
                        push_triangle(white_tex_, x0, y0, col, x1, y1, col, x2, y2, col);
                    }
                }
            }
        }
    }
}

void Renderer2D::draw_sprite(
    std::int32_t sprite_index, std::int32_t subimg,
    float x, float y, float xscale, float yscale, float angle_deg,
    std::uint32_t bgr, float alpha) {
    if (!initialized_) return;
    const SpriteAsset* spr = (assets_ != nullptr)
        ? assets_->get_sprite_asset(sprite_index)
        : (data_ != nullptr && sprite_index >= 0 && static_cast<std::size_t>(sprite_index) < data_->sprites.size()
            ? &data_->sprites[static_cast<std::size_t>(sprite_index)] : nullptr);
    if (spr == nullptr) return;
    if (spr->swf.has_value()) {
        draw_swf_sprite(*spr, subimg, x, y, xscale, yscale, angle_deg, bgr, alpha);
        return;
    }
    if (spr->frame_tpag_indices.empty()) return;

    const std::int32_t n = static_cast<std::int32_t>(spr->frame_tpag_indices.size());
    std::int32_t frame = subimg % n;
    if (frame < 0) frame += n;

    if (spr->nine_slice.has_value() && spr->nine_slice->enabled &&
        (std::fabs(xscale - 1.0f) > 1e-4f || std::fabs(yscale - 1.0f) > 1e-4f)) {
        draw_sprite_nineslice(
            *spr, frame, x, y,
            static_cast<float>(spr->width) * xscale,
            static_cast<float>(spr->height) * yscale,
            angle_deg, bgr, alpha, true);
        return;
    }

    draw_tpag(
        spr->frame_tpag_indices[static_cast<std::size_t>(frame)],
        x, y, xscale, yscale, angle_deg, bgr, alpha,
        static_cast<float>(spr->origin_x), static_cast<float>(spr->origin_y));
}

void Renderer2D::draw_sprite_general(
    std::int32_t sprite_index, std::int32_t subimg,
    float left, float top, float width, float height,
    float x, float y, float xscale, float yscale, float angle_deg,
    std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4, float alpha) {
    if (!initialized_) return;
    const SpriteAsset* spr = (assets_ != nullptr)
        ? assets_->get_sprite_asset(sprite_index)
        : (data_ != nullptr && sprite_index >= 0 && static_cast<std::size_t>(sprite_index) < data_->sprites.size()
            ? &data_->sprites[static_cast<std::size_t>(sprite_index)] : nullptr);
    if (spr == nullptr || spr->frame_tpag_indices.empty()) return;

    const std::int32_t n = static_cast<std::int32_t>(spr->frame_tpag_indices.size());
    std::int32_t frame = subimg % n;
    if (frame < 0) frame += n;

    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(spr->frame_tpag_indices[static_cast<std::size_t>(frame)],
                                 tex, tw_px, th_px, su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh)) {
        return;
    }

    const float c_l = std::max(left, tx);
    const float c_t = std::max(top, ty);
    const float c_r = std::min(left + width, tx + tw);
    const float c_b = std::min(top + height, ty + th);
    if (c_r <= c_l || c_b <= c_t || tw <= 0.0f || th <= 0.0f) return;

    const float du = (su1 - su0) / tw;
    const float dv = (sv1 - sv0) / th;
    const float u0 = su0 + (c_l - tx) * du;
    const float v0 = sv0 + (c_t - ty) * dv;
    const float u1 = su0 + (c_r - tx) * du;
    const float v1 = sv0 + (c_b - ty) * dv;

    const float lx0 = (c_l - left) * xscale;
    const float ly0 = (c_t - top) * yscale;
    const float lx1 = (c_r - left) * xscale;
    const float ly1 = (c_b - top) * yscale;

    const std::uint32_t p1 = pack_bgr_alpha(c1, alpha);
    const std::uint32_t p2 = pack_bgr_alpha(c2, alpha);
    const std::uint32_t p3 = pack_bgr_alpha(c3, alpha);
    const std::uint32_t p4 = pack_bgr_alpha(c4, alpha);

    if (std::fabs(angle_deg) < 1e-4f) {
        push_quad(tex,
                  x + lx0, y + ly0, u0, v0, p1,
                  x + lx1, y + ly0, u1, v0, p2,
                  x + lx1, y + ly1, u1, v1, p3,
                  x + lx0, y + ly1, u0, v1, p4);
        return;
    }

    const float rad = angle_deg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    auto rx = [&](float dx, float dy) { return x + dx * cs + dy * sn; };
    auto ry = [&](float dx, float dy) { return y - dx * sn + dy * cs; };
    push_quad(tex,
              rx(lx0, ly0), ry(lx0, ly0), u0, v0, p1,
              rx(lx1, ly0), ry(lx1, ly0), u1, v0, p2,
              rx(lx1, ly1), ry(lx1, ly1), u1, v1, p3,
              rx(lx0, ly1), ry(lx0, ly1), u0, v1, p4);
}

void Renderer2D::draw_sprite_part(
    std::int32_t sprite_index, std::int32_t subimg,
    float left, float top, float width, float height,
    float x, float y, float xscale, float yscale,
    std::uint32_t bgr, float alpha) {
    draw_sprite_general(sprite_index, subimg, left, top, width, height, x, y, xscale, yscale, 0.0f, bgr, bgr, bgr, bgr, alpha);
}

void Renderer2D::draw_sprite_pos(
    std::int32_t sprite_index, std::int32_t subimg,
    float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, float alpha) {
    if (!initialized_) return;
    const SpriteAsset* spr = (assets_ != nullptr)
        ? assets_->get_sprite_asset(sprite_index)
        : (data_ != nullptr && sprite_index >= 0 && static_cast<std::size_t>(sprite_index) < data_->sprites.size()
            ? &data_->sprites[static_cast<std::size_t>(sprite_index)] : nullptr);
    if (spr == nullptr || spr->frame_tpag_indices.empty()) return;
    const std::int32_t n = static_cast<std::int32_t>(spr->frame_tpag_indices.size());
    std::int32_t frame = subimg % n;
    if (frame < 0) frame += n;

    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float u0, v0, u1, v1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(spr->frame_tpag_indices[static_cast<std::size_t>(frame)],
                                 tex, tw_px, th_px, u0, v0, u1, v1, tx, ty, tw, th, bw, bh)) {
        return;
    }
    const std::uint32_t col = pack_bgr_alpha(0xFFFFFFu, alpha);
    push_quad(tex,
              x1, y1, u0, v0, col,
              x2, y2, u1, v0, col,
              x3, y3, u1, v1, col,
              x4, y4, u0, v1, col);
}

void Renderer2D::draw_sprite_stretched(
    std::int32_t sprite_index, std::int32_t subimg,
    float x, float y, float width, float height, std::uint32_t bgr, float alpha) {
    const SpriteAsset* spr = (assets_ != nullptr)
        ? assets_->get_sprite_asset(sprite_index)
        : (data_ != nullptr && sprite_index >= 0 && static_cast<std::size_t>(sprite_index) < data_->sprites.size()
            ? &data_->sprites[static_cast<std::size_t>(sprite_index)] : nullptr);
    if (spr == nullptr || spr->width == 0u || spr->height == 0u || spr->frame_tpag_indices.empty()) return;
    const std::int32_t n = static_cast<std::int32_t>(spr->frame_tpag_indices.size());
    std::int32_t frame = subimg % n;
    if (frame < 0) frame += n;
    if (spr->nine_slice.has_value() && spr->nine_slice->enabled) {
        draw_sprite_nineslice(*spr, frame, x, y, width, height, 0.0f, bgr, alpha, false);
        return;
    }
    const float sx = width / static_cast<float>(spr->width);
    const float sy = height / static_cast<float>(spr->height);
    draw_tpag(spr->frame_tpag_indices[static_cast<std::size_t>(frame)], x, y, sx, sy, 0.0f, bgr, alpha, 0.0f, 0.0f);
}

void Renderer2D::draw_sprite_tiled(
    std::int32_t sprite_index, std::int32_t subimg,
    float x, float y, float xscale, float yscale, std::uint32_t bgr, float alpha,
    float view_x, float view_y, float view_w, float view_h) {
    const SpriteAsset* spr = (assets_ != nullptr)
        ? assets_->get_sprite_asset(sprite_index)
        : (data_ != nullptr && sprite_index >= 0 && static_cast<std::size_t>(sprite_index) < data_->sprites.size()
            ? &data_->sprites[static_cast<std::size_t>(sprite_index)] : nullptr);
    if (spr == nullptr) return;
    const float sw = static_cast<float>(spr->width) * std::fabs(xscale);
    const float sh = static_cast<float>(spr->height) * std::fabs(yscale);
    if (sw < 1.0f || sh < 1.0f) return;

    const float start_x = x - std::floor((x - view_x) / sw) * sw - sw;
    const float start_y = y - std::floor((y - view_y) / sh) * sh - sh;
    const float end_x = view_x + view_w + sw;
    const float end_y = view_y + view_h + sh;
    for (float ty = start_y; ty < end_y; ty += sh) {
        for (float tx = start_x; tx < end_x; tx += sw) {
            draw_sprite(sprite_index, subimg, tx, ty, xscale, yscale, 0.0f, bgr, alpha);
        }
    }
}

void Renderer2D::draw_background(
    std::int32_t bg_index,
    float x, float y, bool tile_x, bool tile_y, bool stretch,
    float view_x, float view_y, float view_w, float view_h,
    std::uint32_t bgr, float alpha, float xscale, float yscale, float angle_deg) {
    if (!initialized_) return;
    std::int32_t tpag = -1;
    if (assets_ != nullptr) {
        const RuntimeBackground* rb = assets_->get_background(bg_index);
        if (rb != nullptr) tpag = rb->asset.tpag_index;
    } else if (data_ != nullptr && bg_index >= 0 && static_cast<std::size_t>(bg_index) < data_->backgrounds.size()) {
        tpag = data_->backgrounds[static_cast<std::size_t>(bg_index)].tpag_index;
    }
    if (tpag == -1) return;

    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float u0, v0, u1, v1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(tpag, tex, tw_px, th_px, u0, v0, u1, v1, tx, ty, tw, th, bw, bh)) return;
    if (bw < 1.0f || bh < 1.0f) return;

    if (stretch) {
        draw_tpag(tpag, view_x, view_y, view_w / bw, view_h / bh, 0.0f, bgr, alpha, 0.0f, 0.0f);
        return;
    }
    if (!tile_x && !tile_y) {
        draw_tpag(tpag, x, y, xscale, yscale, angle_deg, bgr, alpha, 0.0f, 0.0f);
        return;
    }

    const float step_w = bw * std::fabs(xscale);
    const float step_h = bh * std::fabs(yscale);
    if (step_w < 1.0f || step_h < 1.0f) return;

    float sx = x, ex = x + step_w;
    if (tile_x) {
        sx = x - std::ceil((x - view_x) / step_w) * step_w;
        ex = view_x + view_w;
    }
    float sy = y, ey = y + step_h;
    if (tile_y) {
        sy = y - std::ceil((y - view_y) / step_h) * step_h;
        ey = view_y + view_h;
    }
    for (float cur_y = sy; cur_y < ey; cur_y += step_h) {
        for (float cur_x = sx; cur_x < ex; cur_x += step_w) {
            draw_tpag(tpag, cur_x, cur_y, xscale, yscale, 0.0f, bgr, alpha, 0.0f, 0.0f);
        }
    }
}

void Renderer2D::draw_background_general(
    std::int32_t bg_index,
    float left, float top, float width, float height,
    float x, float y, float xscale, float yscale, float angle_deg,
    std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4, float alpha) {
    if (!initialized_) return;
    std::int32_t tpag = -1;
    if (assets_ != nullptr) {
        const RuntimeBackground* rb = assets_->get_background(bg_index);
        if (rb != nullptr) tpag = rb->asset.tpag_index;
    } else if (data_ != nullptr && bg_index >= 0 && static_cast<std::size_t>(bg_index) < data_->backgrounds.size()) {
        tpag = data_->backgrounds[static_cast<std::size_t>(bg_index)].tpag_index;
    }
    if (tpag == -1) return;

    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(tpag, tex, tw_px, th_px, su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh)) return;

    const float c_l = std::max(left, tx);
    const float c_t = std::max(top, ty);
    const float c_r = std::min(left + width, tx + tw);
    const float c_b = std::min(top + height, ty + th);
    if (c_r <= c_l || c_b <= c_t || tw <= 0.0f || th <= 0.0f) return;

    const float du = (su1 - su0) / tw;
    const float dv = (sv1 - sv0) / th;
    const float u0 = su0 + (c_l - tx) * du;
    const float v0 = sv0 + (c_t - ty) * dv;
    const float u1 = su0 + (c_r - tx) * du;
    const float v1 = sv0 + (c_b - ty) * dv;

    const float lx0 = (c_l - left) * xscale;
    const float ly0 = (c_t - top) * yscale;
    const float lx1 = (c_r - left) * xscale;
    const float ly1 = (c_b - top) * yscale;

    const std::uint32_t p1 = pack_bgr_alpha(c1, alpha);
    const std::uint32_t p2 = pack_bgr_alpha(c2, alpha);
    const std::uint32_t p3 = pack_bgr_alpha(c3, alpha);
    const std::uint32_t p4 = pack_bgr_alpha(c4, alpha);

    if (std::fabs(angle_deg) < 1e-4f) {
        push_quad(tex,
                  x + lx0, y + ly0, u0, v0, p1,
                  x + lx1, y + ly0, u1, v0, p2,
                  x + lx1, y + ly1, u1, v1, p3,
                  x + lx0, y + ly1, u0, v1, p4);
        return;
    }

    const float rad = angle_deg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    auto rx = [&](float dx, float dy) { return x + dx * cs + dy * sn; };
    auto ry = [&](float dx, float dy) { return y - dx * sn + dy * cs; };
    push_quad(tex,
              rx(lx0, ly0), ry(lx0, ly0), u0, v0, p1,
              rx(lx1, ly0), ry(lx1, ly0), u1, v0, p2,
              rx(lx1, ly1), ry(lx1, ly1), u1, v1, p3,
              rx(lx0, ly1), ry(lx0, ly1), u0, v1, p4);
}

void Renderer2D::draw_background_part_ext(
    std::int32_t bg_index,
    float left, float top, float width, float height,
    float x, float y, float xscale, float yscale, std::uint32_t bgr, float alpha) {
    draw_background_general(bg_index, left, top, width, height, x, y, xscale, yscale, 0.0f, bgr, bgr, bgr, bgr, alpha);
}

void Renderer2D::draw_room_tile(const RoomTile& tile) {
    if (!initialized_) return;
    std::int32_t tpag = -1;
    if (assets_ != nullptr) {
        const RuntimeBackground* rb = assets_->get_background(tile.asset_id);
        if (rb != nullptr) tpag = rb->asset.tpag_index;
    } else if (data_ != nullptr && tile.asset_id >= 0 && static_cast<std::size_t>(tile.asset_id) < data_->backgrounds.size()) {
        tpag = data_->backgrounds[static_cast<std::size_t>(tile.asset_id)].tpag_index;
    }
    if (tpag == -1) return;

    std::uint32_t tex = 0;
    int tw_px = 0, th_px = 0;
    float su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh;
    if (!resolve_tpag_or_dynamic(tpag, tex, tw_px, th_px, su0, sv0, su1, sv1, tx, ty, tw, th, bw, bh)) return;
    if (tw_px <= 0 || th_px <= 0) return;

    const float inv_w = 1.0f / static_cast<float>(tw_px);
    const float inv_h = 1.0f / static_cast<float>(th_px);
    const float base_u = su0;
    const float base_v = sv0;
    const float u0 = base_u + static_cast<float>(tile.src_x) * inv_w;
    const float v0 = base_v + static_cast<float>(tile.src_y) * inv_h;
    const float u1 = base_u + static_cast<float>(tile.src_x + tile.width) * inv_w;
    const float v1 = base_v + static_cast<float>(tile.src_y + tile.height) * inv_h;

    const float dx0 = static_cast<float>(tile.x);
    const float dy0 = static_cast<float>(tile.y);
    const float dx1 = dx0 + static_cast<float>(tile.width) * tile.scale_x;
    const float dy1 = dy0 + static_cast<float>(tile.height) * tile.scale_y;

    const float alpha = static_cast<float>((tile.color >> 24u) & 0xFFu) / 255.0f;
    const std::uint32_t col = pack_bgr_alpha(tile.color & 0x00FFFFFFu, alpha);

    push_quad(tex,
              dx0, dy0, u0, v0, col,
              dx1, dy0, u1, v0, col,
              dx1, dy1, u1, v1, col,
              dx0, dy1, u0, v1, col);
}

void Renderer2D::draw_particle_shape(
    int shape_id, float x, float y, float xscale, float yscale, float angle_deg, std::uint32_t bgr, float alpha) {
    if (!initialized_) return;
    const int idx = std::clamp(shape_id, 0, 13);
    const GpuTexture& pt = particle_shape_tex_[static_cast<std::size_t>(idx)];
    if (pt.handle == 0u) return;

    const float hw = static_cast<float>(pt.width) * 0.5f * xscale;
    const float hh = static_cast<float>(pt.height) * 0.5f * yscale;
    const std::uint32_t col = pack_bgr_alpha(bgr, alpha);

    if (std::fabs(angle_deg) < 1e-4f) {
        push_quad(pt.handle,
                  x - hw, y - hh, 0.0f, 0.0f, col,
                  x + hw, y - hh, 1.0f, 0.0f, col,
                  x + hw, y + hh, 1.0f, 1.0f, col,
                  x - hw, y + hh, 0.0f, 1.0f, col);
        return;
    }

    const float rad = angle_deg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    auto rx = [&](float dx, float dy) { return x + dx * cs + dy * sn; };
    auto ry = [&](float dx, float dy) { return y - dx * sn + dy * cs; };
    push_quad(pt.handle,
              rx(-hw, -hh), ry(-hw, -hh), 0.0f, 0.0f, col,
              rx(hw, -hh), ry(hw, -hh), 1.0f, 0.0f, col,
              rx(hw, hh), ry(hw, hh), 1.0f, 1.0f, col,
              rx(-hw, hh), ry(-hw, hh), 0.0f, 1.0f, col);
}

// ---------------------------------------------------------------------------
// Text Layout & Bitmap/Sprite/TTF Font Rendering
// ---------------------------------------------------------------------------

std::vector<std::string> Renderer2D::split_text_lines(
    const GameData& data, const FontAsset& font, bool builtin, std::string_view text, float max_w) {
    const bool hash_newline = !data.profile.is_gms2;

    std::vector<std::string> raw_lines;
    std::string cur;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '\r') {
            if (i + 1u < text.size() && text[i + 1u] == '\n') ++i;
            raw_lines.push_back(std::move(cur));
            cur.clear();
        } else if (ch == '\n') {
            raw_lines.push_back(std::move(cur));
            cur.clear();
        } else if (hash_newline && ch == '\\' && i + 1u < text.size() && text[i + 1u] == '#') {
            cur.push_back('#');
            ++i;
        } else if (hash_newline && ch == '#') {
            raw_lines.push_back(std::move(cur));
            cur.clear();
        } else {
            cur.push_back(ch);
        }
    }
    raw_lines.push_back(std::move(cur));

    if (max_w <= 0.0f) return raw_lines;

    std::vector<std::string> wrapped;
    for (const std::string& rline : raw_lines) {
        if (rline.empty() || measure_single_line_width(font, builtin, rline) <= max_w) {
            wrapped.push_back(rline);
            continue;
        }
        std::string line_acc;
        std::size_t pos = 0;
        while (pos < rline.size()) {
            std::size_t next_sp = rline.find(' ', pos);
            if (next_sp == std::string::npos) next_sp = rline.size();
            const std::string word = rline.substr(pos, next_sp - pos);
            const std::string candidate = line_acc.empty() ? word : (line_acc + " " + word);
            if (!line_acc.empty() && measure_single_line_width(font, builtin, candidate) > max_w) {
                wrapped.push_back(std::move(line_acc));
                line_acc = word;
            } else {
                line_acc = candidate;
            }
            pos = (next_sp < rline.size()) ? (next_sp + 1u) : rline.size();
        }
        wrapped.push_back(std::move(line_acc));
    }
    return wrapped;
}

void Renderer2D::measure_text_cpu(
    const GameData& data, std::int32_t font_idx, std::string_view text,
    float& out_w, float& out_h, float sep, float max_w, const AssetManager* assets) {
    bool builtin = false;
    const FontAsset* font = resolve_font(data, assets, font_idx, builtin);
    if (font == nullptr) {
        out_w = out_h = 0.0f;
        return;
    }
    float extra_sx = 1.0f, extra_sy = 1.0f;
    if (builtin && font_idx >= 0 && assets != nullptr) {
        if (const RuntimeFont* rf = assets->get_font(font_idx); rf != nullptr) {
            extra_sx = rf->asset.scale_x;
            extra_sy = rf->asset.scale_y;
        }
    }
    const std::vector<std::string> lines = split_text_lines(data, *font, builtin, text, max_w > 0.0f ? (max_w / extra_sx) : max_w);
    const float lh = compute_font_line_height(*font) * extra_sy;
    const float line_step = (sep >= 0.0f) ? sep : lh;

    float max_line_w = 0.0f;
    for (const std::string& l : lines) {
        max_line_w = std::max(max_line_w, measure_single_line_width(*font, builtin, l) * extra_sx);
    }
    out_w = max_line_w;
    out_h = lines.empty() ? 0.0f : (static_cast<float>(lines.size() - 1u) * line_step + lh);
}

void Renderer2D::draw_text(
    std::string_view text, float x, float y,
    float xscale, float yscale, float angle_deg,
    std::uint32_t bgr, float alpha, float sep, float max_w) {
    const std::uint32_t c = (bgr == 0xFFFFFFFFu) ? draw_color_ : (bgr & 0x00FFFFFFu);
    const float a = (alpha < 0.0f) ? draw_alpha_ : alpha;
    draw_text_color(text, x, y, xscale, yscale, angle_deg, c, c, c, c, a, sep, max_w);
}

void Renderer2D::draw_text_color(
    std::string_view text, float x, float y,
    float xscale, float yscale, float angle_deg,
    std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4,
    float alpha, float sep, float max_w) {
    if (!initialized_ || data_ == nullptr || text.empty()) return;

    const std::uint32_t p1 = pack_bgr_alpha(c1, alpha);
    const std::uint32_t p2 = pack_bgr_alpha(c2, alpha);
    const std::uint32_t p3 = pack_bgr_alpha(c3, alpha);
    const std::uint32_t p4 = pack_bgr_alpha(c4, alpha);

    // Check sprite-based font first (font_add_sprite / font_add_sprite_ext)
    const RuntimeFont* rf = (assets_ != nullptr && draw_font_ >= 0) ? assets_->get_font(draw_font_) : nullptr;
    if (rf != nullptr && rf->is_sprite_font) {
        const SpriteAsset* spr = assets_->get_sprite_asset(rf->sprite_index);
        if (spr == nullptr) return;
        const std::vector<std::string> lines = split_text_lines(*data_, rf->asset, false, text, max_w);
        const float base_lh = compute_font_line_height(rf->asset);
        const float line_step = (sep >= 0.0f) ? sep : base_lh;
        const float total_h = lines.empty() ? 0.0f : (static_cast<float>(lines.size() - 1u) * line_step + base_lh);
        float start_ly = 0.0f;
        if (draw_valign_ == 1) start_ly = -total_h * 0.5f;
        else if (draw_valign_ == 2) start_ly = -total_h;

        const float rad = angle_deg * (kPi / 180.0f);
        const float cs = std::cos(rad);
        const float sn = std::sin(rad);
        const bool rotated = std::fabs(angle_deg) >= 1e-4f;
        auto xform_x = [&](float lx, float ly) {
            const float sx = lx * xscale, sy = ly * yscale;
            return rotated ? (x + sx * cs + sy * sn) : (x + sx);
        };
        auto xform_y = [&](float lx, float ly) {
            const float sx = lx * xscale, sy = ly * yscale;
            return rotated ? (y - sx * sn + sy * cs) : (y + sy);
        };

        for (std::size_t li = 0; li < lines.size(); ++li) {
            const std::string& line = lines[li];
            const float lw = measure_single_line_width(rf->asset, false, line);
            float pen_x = (draw_halign_ == 1) ? (-lw * 0.5f) : ((draw_halign_ == 2) ? -lw : 0.0f);
            const float pen_y = start_ly + static_cast<float>(li) * line_step;

            std::size_t pos = 0;
            while (pos < line.size()) {
                const std::uint32_t cp = next_utf8_codepoint(line, pos);
                auto it = rf->sprite_glyphs.find(cp);
                if (it == rf->sprite_glyphs.end()) {
                    if (cp == ' ') pen_x += static_cast<float>(std::max<std::uint32_t>(1u, spr->width / 2u) + static_cast<std::uint32_t>(std::max(0, rf->sep)));
                    continue;
                }
                const auto& sg = it->second;
                if (cp != ' ' && sg.frame >= 0 && static_cast<std::size_t>(sg.frame) < spr->frame_tpag_indices.size()) {
                    draw_sprite_general(
                        rf->sprite_index, sg.frame,
                        static_cast<float>(sg.xoff), 0.0f,
                        static_cast<float>(sg.width), static_cast<float>(spr->height),
                        xform_x(pen_x, pen_y), xform_y(pen_x, pen_y),
                        xscale, yscale, angle_deg, c1, c2, c3, c4, alpha);
                }
                pen_x += static_cast<float>(sg.shift);
            }
        }
        return;
    }

    bool builtin = false;
    const FontAsset* selected = resolve_font(*data_, assets_, draw_font_, builtin);
    if (selected == nullptr) return;
    const FontAsset& font = *selected;

    float extra_sx = 1.0f, extra_sy = 1.0f;
    if (builtin && rf != nullptr && rf->uses_builtin_atlas) {
        extra_sx = rf->asset.scale_x;
        extra_sy = rf->asset.scale_y;
    }

    std::uint32_t tex_handle = builtin_font_tex_.handle;
    int tex_w = builtin_font_tex_.width;
    int tex_h = builtin_font_tex_.height;
    float atlas_u0 = 0.0f, atlas_v0 = 0.0f;

    if (!builtin) {
        std::uint32_t resolved_tex = 0;
        int rw = 0, rh = 0;
        float u0, v0, u1, v1, tx, ty, tw, th, bw, bh;
        if (!resolve_tpag_or_dynamic(font.tpag_index, resolved_tex, rw, rh, u0, v0, u1, v1, tx, ty, tw, th, bw, bh)) {
            return;
        }
        tex_handle = resolved_tex;
        tex_w = rw;
        tex_h = rh;
        atlas_u0 = u0;
        atlas_v0 = v0;
    }
    if (tex_handle == 0u || tex_w <= 0 || tex_h <= 0) return;

    const float inv_w = 1.0f / static_cast<float>(tex_w);
    const float inv_h = 1.0f / static_cast<float>(tex_h);

    const float eff_xs = xscale * extra_sx;
    const float eff_ys = yscale * extra_sy;

    const std::vector<std::string> lines = split_text_lines(*data_, font, builtin, text, max_w > 0.0f ? (max_w / extra_sx) : max_w);
    const float base_lh = compute_font_line_height(font);
    const float line_step = (sep >= 0.0f) ? (sep / extra_sy) : base_lh;
    const float total_h = lines.empty() ? 0.0f : (static_cast<float>(lines.size() - 1u) * line_step + base_lh);

    float start_ly = 0.0f;
    if (draw_valign_ == 1) start_ly = -total_h * 0.5f;
    else if (draw_valign_ == 2) start_ly = -total_h;

    const float rad = angle_deg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const bool rotated = std::fabs(angle_deg) >= 1e-4f;

    auto xform_x = [&](float lx, float ly) {
        const float sx = lx * eff_xs, sy = ly * eff_ys;
        return rotated ? (x + sx * cs + sy * sn) : (x + sx);
    };
    auto xform_y = [&](float lx, float ly) {
        const float sx = lx * eff_xs, sy = ly * eff_ys;
        return rotated ? (y - sx * sn + sy * cs) : (y + sy);
    };

    const bool use_sdf = !builtin && (rf != nullptr ? rf->sdf_enabled : (font.sdf_spread > 0u));
    const float sdf_spread = use_sdf
        ? static_cast<float>(rf != nullptr ? rf->sdf_spread : font.sdf_spread)
        : 0.0f;
    const bool activate_auto_sdf = use_sdf && (active_shader_ < 0) && (shaders_.get_sdf_shader() != nullptr);
    const bool prev_tex_linear = tex_linear_;
    if (activate_auto_sdf) {
        flush();
        sdf_auto_shader_active_ = true;
        // SDF rendering requires bilinear filtering to interpolate signed distances smoothly.
        tex_linear_ = true;
    }

    for (std::size_t li = 0; li < lines.size(); ++li) {
        const std::string& line = lines[li];
        const float lw = measure_single_line_width(font, builtin, line);
        float pen_x = (draw_halign_ == 1) ? (-lw * 0.5f) : ((draw_halign_ == 2) ? -lw : 0.0f);
        const float pen_y = start_ly + static_cast<float>(li) * line_step;

        std::size_t pos = 0;
        while (pos < line.size()) {
            const std::uint32_t cp = next_utf8_codepoint(line, pos);
            const FontGlyph* g = nullptr;
            if (builtin) {
                g = find_glyph(font, cp);
            } else if (rf != nullptr) {
                const auto git = rf->glyph_lookup.find(cp);
                if (git != rf->glyph_lookup.end() && git->second < font.glyphs.size()) {
                    g = &font.glyphs[git->second];
                }
            } else if (cp <= 0xFFFFu && draw_font_ >= 0 && static_cast<std::size_t>(draw_font_) < font_glyph_maps_.size()) {
                const auto& gmap = font_glyph_maps_[static_cast<std::size_t>(draw_font_)];
                const auto git = gmap.find(static_cast<std::uint16_t>(cp));
                if (git != gmap.end()) g = &font.glyphs[git->second];
            }
            if (g == nullptr) {
                g = missing_glyph(font, builtin);
                if (g == nullptr) continue;
            }

            if (g->w > 0 && g->h > 0) {
                const float glyph_scale_x = builtin && !data_->profile.is_gms2
                    ? static_cast<float>(g->shift) / (g->character < 127u ? 9.0f : 8.0f)
                    : font.scale_x;
                const float gx0 = pen_x + (static_cast<float>(g->offset) - sdf_spread) * glyph_scale_x;
                const float gy0 = pen_y - sdf_spread * font.scale_y;
                const float gx1 = gx0 + static_cast<float>(g->w) * glyph_scale_x;
                const float gy1 = gy0 + (builtin ? static_cast<float>(font.line_height)
                                                 : static_cast<float>(g->h) * font.scale_y);

                const float u0 = atlas_u0 + static_cast<float>(g->x) * inv_w;
                const float v0 = atlas_v0 + static_cast<float>(g->y) * inv_h;
                const float u1 = atlas_u0 + static_cast<float>(g->x + g->w) * inv_w;
                const float v1 = atlas_v0 + static_cast<float>(g->y + g->h) * inv_h;

                push_quad(
                    tex_handle,
                    xform_x(gx0, gy0), xform_y(gx0, gy0), u0, v0, p1,
                    xform_x(gx1, gy0), xform_y(gx1, gy0), u1, v0, p2,
                    xform_x(gx1, gy1), xform_y(gx1, gy1), u1, v1, p3,
                    xform_x(gx0, gy1), xform_y(gx0, gy1), u0, v1, p4);
            }

            pen_x += static_cast<float>(g->shift) * font.scale_x;
        }
    }

    if (activate_auto_sdf) {
        flush();
        sdf_auto_shader_active_ = false;
        tex_linear_ = prev_tex_linear;
    }
}

// ---------------------------------------------------------------------------
// 2D Primitives
// ---------------------------------------------------------------------------

void Renderer2D::draw_rectangle(
    float x1, float y1, float x2, float y2, bool outline,
    std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, std::uint32_t c4, float alpha) {
    if (!initialized_) return;
    const std::uint32_t p1 = pack_bgr_alpha(c1, alpha);
    const std::uint32_t p2 = pack_bgr_alpha(c2, alpha);
    const std::uint32_t p3 = pack_bgr_alpha(c3, alpha);
    const std::uint32_t p4 = pack_bgr_alpha(c4, alpha);

    if (!outline) {
        push_quad(white_tex_,
                  x1, y1, 0.0f, 0.0f, p1,
                  x2 + 1.0f, y1, 1.0f, 0.0f, p2,
                  x2 + 1.0f, y2 + 1.0f, 1.0f, 1.0f, p3,
                  x1, y2 + 1.0f, 0.0f, 1.0f, p4);
        return;
    }

    draw_line(x1, y1, x2, y1, 1.0f, c1, c2, alpha);
    draw_line(x2, y1, x2, y2, 1.0f, c2, c3, alpha);
    draw_line(x2, y2, x1, y2, 1.0f, c3, c4, alpha);
    draw_line(x1, y2, x1, y1, 1.0f, c4, c1, alpha);
}

void Renderer2D::draw_roundrect(
    float x1, float y1, float x2, float y2, float rx, float ry, bool outline,
    std::uint32_t c1, std::uint32_t c2, float alpha) {
    if (!initialized_) return;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    const float w = x2 - x1;
    const float h = y2 - y1;
    rx = std::clamp(rx, 0.0f, w * 0.5f);
    ry = std::clamp(ry, 0.0f, h * 0.5f);
    if (rx < 1.0f || ry < 1.0f) {
        draw_rectangle(x1, y1, x2, y2, outline, c1, c2, c2, c2, alpha);
        return;
    }

    const int segs = std::max(3, circle_precision_ / 4);
    std::vector<std::pair<float, float>> pts;
    pts.reserve(static_cast<std::size_t>(segs + 1) * 4u);

    auto add_arc = [&](float cx, float cy, float a0, float a1) {
        for (int i = 0; i <= segs; ++i) {
            const float a = a0 + (a1 - a0) * (static_cast<float>(i) / static_cast<float>(segs));
            pts.emplace_back(cx + std::cos(a) * rx, cy + std::sin(a) * ry);
        }
    };
    add_arc(x2 - rx, y1 + ry, -kPi * 0.5f, 0.0f);
    add_arc(x2 - rx, y2 - ry, 0.0f, kPi * 0.5f);
    add_arc(x1 + rx, y2 - ry, kPi * 0.5f, kPi);
    add_arc(x1 + rx, y1 + ry, kPi, kPi * 1.5f);

    const float cx = (x1 + x2) * 0.5f;
    const float cy = (y1 + y2) * 0.5f;
    const std::uint32_t pi = pack_bgr_alpha(c1, alpha);
    const std::uint32_t po = pack_bgr_alpha(c2, alpha);

    for (std::size_t i = 0; i < pts.size(); ++i) {
        const auto& a = pts[i];
        const auto& b = pts[(i + 1u) % pts.size()];
        if (outline) {
            draw_line(a.first, a.second, b.first, b.second, 1.0f, c2, c2, alpha);
        } else {
            push_triangle(white_tex_, cx, cy, pi, a.first, a.second, po, b.first, b.second, po);
        }
    }
}

void Renderer2D::draw_circle(
    float cx, float cy, float radius, bool outline,
    std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments) {
    draw_ellipse(cx - radius, cy - radius, cx + radius, cy + radius, outline, c_inner, c_outer, alpha, segments);
}

void Renderer2D::draw_ellipse(
    float x1, float y1, float x2, float y2, bool outline,
    std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments) {
    if (!initialized_) return;
    const int n = std::max(4, segments > 0 ? segments : circle_precision_);
    const float cx = (x1 + x2) * 0.5f;
    const float cy = (y1 + y2) * 0.5f;
    const float rx = std::fabs(x2 - x1) * 0.5f;
    const float ry = std::fabs(y2 - y1) * 0.5f;
    const std::uint32_t pi = pack_bgr_alpha(c_inner, alpha);
    const std::uint32_t po = pack_bgr_alpha(c_outer, alpha);

    for (int i = 0; i < n; ++i) {
        const float a0 = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(n);
        const float a1 = (2.0f * kPi * static_cast<float>(i + 1)) / static_cast<float>(n);
        const float px0 = cx + std::cos(a0) * rx;
        const float py0 = cy + std::sin(a0) * ry;
        const float px1 = cx + std::cos(a1) * rx;
        const float py1 = cy + std::sin(a1) * ry;
        if (outline) {
            draw_line(px0, py0, px1, py1, 1.0f, c_outer, c_outer, alpha);
        } else {
            push_triangle(white_tex_, cx, cy, pi, px0, py0, po, px1, py1, po);
        }
    }
}

void Renderer2D::draw_line(
    float x1, float y1, float x2, float y2, float width,
    std::uint32_t c1, std::uint32_t c2, float alpha) {
    if (!initialized_) return;
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f) {
        draw_point(x1, y1, c1, alpha);
        return;
    }
    const float half_w = std::max(0.5f, width * 0.5f);
    const float nx = (-dy / len) * half_w;
    const float ny = (dx / len) * half_w;
    const std::uint32_t p1 = pack_bgr_alpha(c1, alpha);
    const std::uint32_t p2 = pack_bgr_alpha(c2, alpha);

    push_quad(white_tex_,
              x1 + nx, y1 + ny, 0.0f, 0.0f, p1,
              x2 + nx, y2 + ny, 1.0f, 0.0f, p2,
              x2 - nx, y2 - ny, 1.0f, 1.0f, p2,
              x1 - nx, y1 - ny, 0.0f, 1.0f, p1);
}

void Renderer2D::draw_triangle(
    float x1, float y1, float x2, float y2, float x3, float y3, bool outline,
    std::uint32_t c1, std::uint32_t c2, std::uint32_t c3, float alpha) {
    if (!initialized_) return;
    if (outline) {
        draw_line(x1, y1, x2, y2, 1.0f, c1, c2, alpha);
        draw_line(x2, y2, x3, y3, 1.0f, c2, c3, alpha);
        draw_line(x3, y3, x1, y1, 1.0f, c3, c1, alpha);
        return;
    }
    push_triangle(white_tex_,
                  x1, y1, pack_bgr_alpha(c1, alpha),
                  x2, y2, pack_bgr_alpha(c2, alpha),
                  x3, y3, pack_bgr_alpha(c3, alpha));
}

void Renderer2D::draw_point(float x, float y, std::uint32_t bgr, float alpha) {
    draw_rectangle(x, y, x, y, false, bgr, bgr, bgr, bgr, alpha);
}

void Renderer2D::draw_arrow(float x1, float y1, float x2, float y2, float size) {
    if (!initialized_) return;
    draw_line(x1, y1, x2, y2, 1.0f, draw_color_, draw_color_, draw_alpha_);
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f || size <= 0.0f) return;
    const float ux = dx / len;
    const float uy = dy / len;
    const float hs = std::min(size, len);
    const float bx = x2 - ux * hs;
    const float by = y2 - uy * hs;
    const float px = -uy * (hs * 0.35f);
    const float py = ux * (hs * 0.35f);
    draw_triangle(x2, y2, bx + px, by + py, bx - px, by - py, false, draw_color_, draw_color_, draw_color_, draw_alpha_);
}

void Renderer2D::draw_healthbar(
    float x1, float y1, float x2, float y2, float amount,
    std::uint32_t backcol, std::uint32_t mincol, std::uint32_t maxcol,
    int direction, bool showback, bool showborder) {
    if (!initialized_) return;
    if (x1 > x2) std::swap(x1, x2);
    if (y1 > y2) std::swap(y1, y2);
    const float frac = std::clamp(amount, 0.0f, 100.0f) / 100.0f;

    if (showback) {
        draw_rectangle(x1, y1, x2, y2, false, backcol, backcol, backcol, backcol, draw_alpha_);
    }
    if (frac > 0.0f) {
        const std::uint32_t fill = lerp_bgr(mincol, maxcol, frac);
        float fx1 = x1, fy1 = y1, fx2 = x2, fy2 = y2;
        switch (direction) {
            case 0: fx2 = x1 + (x2 - x1) * frac; break; // left to right
            case 1: fx1 = x2 - (x2 - x1) * frac; break; // right to left
            case 2: fy2 = y1 + (y2 - y1) * frac; break; // top to bottom
            case 3: fy1 = y2 - (y2 - y1) * frac; break; // bottom to top
            default: fx2 = x1 + (x2 - x1) * frac; break;
        }
        draw_rectangle(fx1, fy1, fx2, fy2, false, fill, fill, fill, fill, draw_alpha_);
    }
    if (showborder) {
        draw_rectangle(x1, y1, x2, y2, true, 0u, 0u, 0u, 0u, draw_alpha_);
    }
}

} // namespace gms
