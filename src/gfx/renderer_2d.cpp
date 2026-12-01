#include "gfx/renderer_2d.h"

#include "core/log.h"
#include "gfx/builtin_font/metrics.h"
#include "gfx/gl_headers.h"
#include "platform/vfs.h"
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

#if defined(__EMSCRIPTEN__)
constexpr const char* kVertSrc = R"(#version 300 es
precision mediump float;
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
uniform mat4 u_mvp;
out vec2 v_uv;
out vec4 v_color;
void main() {
    gl_Position = u_mvp * vec4(a_pos, 0.0, 1.0);
    v_uv = a_uv;
    v_color = a_color;
}
)";

constexpr const char* kFragSrc = R"(#version 300 es
precision mediump float;
in vec2 v_uv;
in vec4 v_color;
uniform sampler2D u_tex;
out vec4 frag_color;
void main() {
    frag_color = texture(u_tex, v_uv) * v_color;
}
)";
#else
constexpr const char* kVertSrc = R"(#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
uniform mat4 u_mvp;
out vec2 v_uv;
out vec4 v_color;
void main() {
    gl_Position = u_mvp * vec4(a_pos, 0.0, 1.0);
    v_uv = a_uv;
    v_color = a_color;
}
)";

constexpr const char* kFragSrc = R"(#version 330 core
in vec2 v_uv;
in vec4 v_color;
uniform sampler2D u_tex;
out vec4 frag_color;
void main() {
    frag_color = texture(u_tex, v_uv) * v_color;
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

const FontAsset* resolve_font(const GameData& data, std::int32_t index) {
    if (index == -1) {
        static const FontAsset modern = make_builtin_font(false);
        static const FontAsset legacy = make_builtin_font(true);
        return data.profile.is_gms2 ? &modern : &legacy;
    }
    return index >= 0 && static_cast<std::size_t>(index) < data.fonts.size()
        ? &data.fonts[static_cast<std::size_t>(index)] : nullptr;
}

const FontGlyph* find_glyph(const FontAsset& font, std::uint32_t ch) noexcept {
    const auto it = std::lower_bound(
        font.glyphs.begin(),
        font.glyphs.end(),
        ch,
        [](const FontGlyph& g, std::uint32_t c) { return g.character < c; });
    if (it != font.glyphs.end() && it->character == ch) {
        return &(*it);
    }
    return nullptr;
}

float compute_font_line_height(const FontAsset& font) noexcept {
    if (font.line_height > 0) {
        return static_cast<float>(font.line_height) * font.scale_y;
    }
    std::uint16_t max_h = 0;
    for (const FontGlyph& g : font.glyphs) {
        if (g.h > max_h) {
            max_h = g.h;
        }
    }
    if (max_h > 0) {
        return static_cast<float>(max_h) * font.scale_y;
    }
    return std::max(12.0f, font.em_size * font.scale_y);
}

// Decodes one UTF-8 codepoint from sv starting at pos.
std::uint32_t next_utf8_codepoint(std::string_view sv, std::size_t& pos) noexcept {
    const std::uint8_t c0 = static_cast<std::uint8_t>(sv[pos++]);
    if (c0 < 0x80u) {
        return c0;
    }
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
        if (g == nullptr) {
            g = missing_glyph(font, builtin);
        }
        if (g != nullptr) {
            width += static_cast<float>(g->shift) * font.scale_x;
        }
    }
    return width;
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
    u_mvp_loc_ = glGetUniformLocation(program_, "u_mvp");
    u_tex_loc_ = glGetUniformLocation(program_, "u_tex");
    return Status::ok_result();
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
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(BatchVertex), reinterpret_cast<const void*>(offsetof(BatchVertex, x)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(BatchVertex), reinterpret_cast<const void*>(offsetof(BatchVertex, u)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(BatchVertex), reinterpret_cast<const void*>(offsetof(BatchVertex, rgba)));

    // 1x1 white texture for untextured primitives
    glGenTextures(1, &white_tex_);
    gl_.bind_texture_2d(white_tex_, 0);
    const std::uint32_t white_px = 0xFFFFFFFFu;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white_px);

    texture_filter_ = (data.options.flags & 0x02u) != 0u ? GL_LINEAR : GL_NEAREST;
    builtin_font_tex_ = upload_rgba_texture(
        font_image.value().width,
        font_image.value().height,
        font_image.value().rgba.data(),
        texture_filter_);

    // Defer decoding and GPU upload of embedded TXTR pages until drawn or explicitly
    // loaded/prefetched by texture group (WAD 17 TextureLoadManager residency model).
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
            group_name_to_idx_[grp.name] = gidx;
            for (std::int32_t sheet_id : grp.texture_page_ids) {
                if (sheet_id >= 0 && static_cast<std::size_t>(sheet_id) < sheet_to_group_.size()) {
                    sheet_to_group_[static_cast<std::size_t>(sheet_id)] = gidx;
                }
            }
            texture_groups_.push_back(std::move(grp));
        }
        // Any sheet not explicitly listed in TGIN falls back to group 0 ("Default").
        for (std::size_t si = 0; si < sheet_to_group_.size(); ++si) {
            if (sheet_to_group_[si] < 0) {
                sheet_to_group_[si] = 0;
                texture_groups_[0].texture_page_ids.push_back(static_cast<std::int32_t>(si));
            }
        }
    } else {
        // Synthesize a "Default" texture group for WAD 8-16 packages without TGIN.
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
        for (std::size_t si = 0; si < data.sprites.size(); ++si) {
            def.sprite_ids.push_back(static_cast<std::int32_t>(si));
        }
        def.font_ids.reserve(data.fonts.size());
        for (std::size_t fi = 0; fi < data.fonts.size(); ++fi) {
            def.font_ids.push_back(static_cast<std::int32_t>(fi));
        }
        def.tileset_ids.reserve(data.backgrounds.size());
        for (std::size_t bi = 0; bi < data.backgrounds.size(); ++bi) {
            def.tileset_ids.push_back(static_cast<std::int32_t>(bi));
        }
        group_name_to_idx_[def.name] = 0;
        texture_groups_.push_back(std::move(def));
    }

    // Build fast glyph lookup maps for each FONT
    font_glyph_maps_.resize(data.fonts.size());
    for (std::size_t fi = 0; fi < data.fonts.size(); ++fi) {
        auto& gmap = font_glyph_maps_[fi];
        gmap.reserve(data.fonts[fi].glyphs.size());
        for (std::size_t gi = 0; gi < data.fonts[fi].glyphs.size(); ++gi) {
            gmap[data.fonts[fi].glyphs[gi].character] = gi;
        }
    }

    vertices_.reserve(4096u);
    current_prim_mode_ = GL_TRIANGLES;
    initialized_ = true;
    return Status::ok_result();
}

GpuTexture Renderer2D::upload_rgba_texture(int width, int height, const std::uint8_t* rgba, std::int32_t filter) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    gl_.bind_texture_2d(tex, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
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

    // Flush any queued vertices before binding the newly uploaded texture handle.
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
    if (!initialized_ || sheet_id >= textures_.size()) {
        return;
    }
    GpuTexture& tex = textures_[sheet_id];
    if (tex.handle == 0u) {
        return;
    }
    if (!vertices_.empty()) {
        flush();
    }
    if (current_batch_tex_ == tex.handle) {
        current_batch_tex_ = 0u;
    }
    gl_.bind_texture_2d(0u, 0);
    glDeleteTextures(1, &tex.handle);
    const std::size_t bytes =
        static_cast<std::size_t>(std::max(0, tex.width)) *
        static_cast<std::size_t>(std::max(0, tex.height)) * 4u;
    if (resident_texture_bytes_ >= bytes) {
        resident_texture_bytes_ -= bytes;
    } else {
        resident_texture_bytes_ = 0u;
    }
    if (uploaded_texture_count_ > 0u) {
        --uploaded_texture_count_;
    }
    tex = GpuTexture{};
}

void Renderer2D::refresh_group_status(std::int32_t group_idx) noexcept {
    if (group_idx < 0 || static_cast<std::size_t>(group_idx) >= texture_groups_.size() || data_ == nullptr) {
        return;
    }
    TextureGroupRuntime& grp = texture_groups_[static_cast<std::size_t>(group_idx)];
    if (!grp.loaded) {
        grp.fetched = false;
        return;
    }
    bool all_ready = true;
    for (std::int32_t sid : grp.texture_page_ids) {
        if (sid < 0 || static_cast<std::size_t>(sid) >= textures_.size()) {
            continue;
        }
        const TextureSheet& sh = data_->textures[static_cast<std::size_t>(sid)];
        if (sh.format == TextureFormat::External || sh.blob.empty()) {
            continue;
        }
        if (textures_[static_cast<std::size_t>(sid)].handle == 0u) {
            all_ready = false;
            break;
        }
    }
    grp.fetched = all_ready;
}

const GpuTexture* Renderer2D::ensure_texture_loaded(std::uint32_t sheet_id) {
    if (sheet_id >= textures_.size()) {
        return nullptr;
    }
    if (textures_[sheet_id].handle != 0u) {
        return &textures_[sheet_id];
    }
    if (texture_explicit_mode_ && sheet_id < sheet_to_group_.size()) {
        const std::int32_t gidx = sheet_to_group_[sheet_id];
        if (gidx >= 0 && static_cast<std::size_t>(gidx) < texture_groups_.size() &&
            !texture_groups_[static_cast<std::size_t>(gidx)].loaded) {
            return nullptr;
        }
    }
    if (!upload_texture_sheet(sheet_id)) {
        return nullptr;
    }
    return &textures_[sheet_id];
}

std::int32_t Renderer2D::find_texture_group_index(std::string_view name) const noexcept {
    const auto it = group_name_to_idx_.find(std::string(name));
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
            if (sid >= 0) {
                (void)upload_texture_sheet(static_cast<std::uint32_t>(sid));
            }
        }
    }
    refresh_group_status(gidx);
    return true;
}

bool Renderer2D::unload_texture_group(std::string_view name) {
    const std::int32_t gidx = find_texture_group_index(name);
    if (gidx < 0) return false;
    TextureGroupRuntime& grp = texture_groups_[static_cast<std::size_t>(gidx)];
    // Match WAD 17 TextureLoadManager::UnloadGroup: load_type == 0 (InFile) cannot be unloaded.
    if (grp.load_type == 0u) {
        return false;
    }
    for (std::int32_t sid : grp.texture_page_ids) {
        if (sid >= 0) {
            delete_texture_sheet(static_cast<std::uint32_t>(sid));
        }
    }
    grp.loaded = false;
    grp.fetched = false;
    return true;
}

bool Renderer2D::prefetch_texture_page(std::uint32_t sheet_id) {
    return upload_texture_sheet(sheet_id);
}

bool Renderer2D::prefetch_texture_group(std::string_view name) {
    return load_texture_group(name, true);
}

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
        if (sid >= 0) {
            delete_texture_sheet(static_cast<std::uint32_t>(sid));
        }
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

void Renderer2D::destroy_app_surface() {
    if (app_fbo_ != 0) {
        glDeleteFramebuffers(1, &app_fbo_);
        app_fbo_ = 0;
    }
    if (app_color_tex_ != 0) {
        glDeleteTextures(1, &app_color_tex_);
        app_color_tex_ = 0;
    }
    app_w_ = 0;
    app_h_ = 0;
}

void Renderer2D::shutdown() {
    if (!initialized_) {
        return;
    }
    destroy_app_surface();
    for (const GpuTexture& t : textures_) {
        if (t.handle != 0) {
            glDeleteTextures(1, &t.handle);
        }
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
    glDeleteTextures(1, &builtin_font_tex_.handle);
    builtin_font_tex_ = {};
    font_glyph_maps_.clear();
    if (white_tex_ != 0) {
        glDeleteTextures(1, &white_tex_);
        white_tex_ = 0;
    }
    if (vbo_ != 0) {
        glDeleteBuffers(1, &vbo_);
        vbo_ = 0;
    }
    if (vao_ != 0) {
        glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
    }
    if (program_ != 0) {
        glDeleteProgram(program_);
        program_ = 0;
    }
    gl_.reset_cache();
    initialized_ = false;
}

void Renderer2D::ensure_app_surface(int width, int height) {
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    if (app_fbo_ != 0 && app_w_ == w && app_h_ == h) {
        return;
    }
    destroy_app_surface();

    glGenTextures(1, &app_color_tex_);
    gl_.bind_texture_2d(app_color_tex_, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &app_fbo_);
    gl_.bind_framebuffer(app_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, app_color_tex_, 0);

    app_w_ = w;
    app_h_ = h;
}

void Renderer2D::set_ortho(float left, float right, float bottom, float top) {
    flush();
    const float rl = right - left;
    const float tb = top - bottom;
    std::memset(current_mvp_, 0, sizeof(current_mvp_));
    current_mvp_[0] = (rl != 0.0f) ? (2.0f / rl) : 1.0f;
    current_mvp_[5] = (tb != 0.0f) ? (2.0f / tb) : 1.0f;
    current_mvp_[10] = -1.0f;
    current_mvp_[12] = (rl != 0.0f) ? (-(right + left) / rl) : 0.0f;
    current_mvp_[13] = (tb != 0.0f) ? (-(top + bottom) / tb) : 0.0f;
    current_mvp_[15] = 1.0f;
}

void Renderer2D::begin_frame(int app_width, int app_height) {
    if (!initialized_) return;
    frame_draw_calls_ = 0;
    ensure_app_surface(app_width, app_height);
    gl_.bind_framebuffer(app_fbo_);
    glDisable(GL_SCISSOR_TEST);
    gl_.set_viewport(0, 0, app_w_, app_h_);
    gl_.set_blend_enabled(true);
    gl_.set_blend_mode(blend_mode_);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    set_ortho(0.0f, static_cast<float>(app_w_), static_cast<float>(app_h_), 0.0f);
}

void Renderer2D::begin_view(
    float view_x,
    float view_y,
    float view_w,
    float view_h,
    int port_x,
    int port_y,
    int port_w,
    int port_h) {
    if (!initialized_) return;
    flush();
    // Convert top-left GameMaker port_y to bottom-left OpenGL viewport Y inside app_fbo_
    const int gl_y = app_h_ - (port_y + port_h);
    gl_.bind_framebuffer(app_fbo_);
    gl_.set_viewport(port_x, gl_y, std::max(1, port_w), std::max(1, port_h));
    // glClear ignores the viewport. The scissor confines room and GML clears to this port.
    glScissor(port_x, gl_y, std::max(0, port_w), std::max(0, port_h));
    glEnable(GL_SCISSOR_TEST);
    set_ortho(view_x, view_x + view_w, view_y + view_h, view_y);
}

void Renderer2D::begin_gui(float gui_w, float gui_h) {
    if (!initialized_) return;
    flush();
    glDisable(GL_SCISSOR_TEST);
    gl_.bind_framebuffer(app_fbo_);
    gl_.set_viewport(0, 0, app_w_, app_h_);
    set_ortho(0.0f, gui_w, gui_h, 0.0f);
}

void Renderer2D::set_blend_mode(BlendMode mode) {
    if (blend_mode_ == mode) return;
    flush();
    blend_mode_ = mode;
    if (initialized_) {
        gl_.set_blend_mode(mode);
    }
}

void Renderer2D::clear_color(std::uint32_t bgr, float alpha) {
    if (!initialized_) return;
    flush();
    const float r = static_cast<float>(bgr & 0xFFu) / 255.0f;
    const float g = static_cast<float>((bgr >> 8u) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((bgr >> 16u) & 0xFFu) / 255.0f;
    gl_.set_clear_color(r, g, b, alpha);
    gl_.clear(true, false, false);
}

void Renderer2D::flush() {
    if (!initialized_ || vertices_.empty()) {
        return;
    }

    gl_.bind_program(program_);
    glUniformMatrix4fv(u_mvp_loc_, 1, GL_FALSE, current_mvp_);
    glUniform1i(u_tex_loc_, 0);
    gl_.bind_texture_2d(current_batch_tex_ != 0 ? current_batch_tex_ : white_tex_, 0);
    gl_.bind_vao(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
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
    if (!initialized_) return;
    flush();
    glDisable(GL_SCISSOR_TEST);

    const int ww = std::max(1, window_width);
    const int wh = std::max(1, window_height);

    gl_.bind_framebuffer(0);
    gl_.set_viewport(0, 0, ww, wh);
    gl_.set_clear_color(0.0f, 0.0f, 0.0f, 1.0f);
    gl_.clear(true, false, false);

    PresentRect pr{0, 0, ww, wh};
    if (keep_aspect && app_w_ > 0 && app_h_ > 0) {
        const float sx = static_cast<float>(ww) / static_cast<float>(app_w_);
        const float sy = static_cast<float>(wh) / static_cast<float>(app_h_);
        const float s = std::min(sx, sy);
        pr.width = std::max(1, static_cast<int>(std::lround(static_cast<float>(app_w_) * s)));
        pr.height = std::max(1, static_cast<int>(std::lround(static_cast<float>(app_h_) * s)));
        pr.x = (ww - pr.width) / 2;
        pr.y = (wh - pr.height) / 2;
    }
    last_present_rect_ = pr;

    gl_.set_blend_enabled(false);
    set_ortho(0.0f, static_cast<float>(ww), static_cast<float>(wh), 0.0f);

    const float x0 = static_cast<float>(pr.x);
    const float y0 = static_cast<float>(pr.y);
    const float x1 = static_cast<float>(pr.x + pr.width);
    const float y1 = static_cast<float>(pr.y + pr.height);
    // FBO texture v=1 is top of app surface, v=0 is bottom
    push_quad(
        app_color_tex_,
        x0, y0, 0.0f, 1.0f, 0xFFFFFFFFu,
        x1, y0, 1.0f, 1.0f, 0xFFFFFFFFu,
        x1, y1, 1.0f, 0.0f, 0xFFFFFFFFu,
        x0, y1, 0.0f, 0.0f, 0xFFFFFFFFu);
    flush();
    gl_.set_blend_enabled(true);
    gl_.set_blend_mode(blend_mode_);
}

Status Renderer2D::save_app_surface_png(const std::filesystem::path& path) const {
    if (!initialized_ || app_fbo_ == 0 || app_w_ <= 0 || app_h_ <= 0) {
        return Error::make(ErrorCode::GraphicsError, "Application surface is not active");
    }

    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(app_w_) * static_cast<std::size_t>(app_h_) * 4u);
    GLint saved_read_fbo = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &saved_read_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, app_fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, app_w_, app_h_, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(saved_read_fbo));

    // Flip vertically from OpenGL bottom-up to PNG top-down
    const std::size_t row_bytes = static_cast<std::size_t>(app_w_) * 4u;
    std::vector<std::uint8_t> flipped(pixels.size());
    for (int y = 0; y < app_h_; ++y) {
        std::memcpy(
            flipped.data() + static_cast<std::size_t>(y) * row_bytes,
            pixels.data() + static_cast<std::size_t>(app_h_ - 1 - y) * row_bytes,
            row_bytes);
    }

    const std::string utf8 = path_to_utf8(path);
    if (stbi_write_png(utf8.c_str(), app_w_, app_h_, 4, flipped.data(), static_cast<int>(row_bytes)) == 0) {
        return Error::make(ErrorCode::IoError, log_format("Failed to write PNG '%s'", utf8.c_str()));
    }
    return Status::ok_result();
}

void Renderer2D::set_batch_state(std::uint32_t tex_handle, std::uint32_t prim_mode) {
    const std::uint32_t effective_tex = (tex_handle != 0) ? tex_handle : white_tex_;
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
    vertices_.push_back(BatchVertex{x0, y0, u0, v0, c0});
    vertices_.push_back(BatchVertex{x1, y1, u1, v1, c1});
    vertices_.push_back(BatchVertex{x2, y2, u2, v2, c2});
    vertices_.push_back(BatchVertex{x0, y0, u0, v0, c0});
    vertices_.push_back(BatchVertex{x2, y2, u2, v2, c2});
    vertices_.push_back(BatchVertex{x3, y3, u3, v3, c3});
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
    vertices_.push_back(BatchVertex{x0, y0, 0.0f, 0.0f, c0});
    vertices_.push_back(BatchVertex{x1, y1, 0.0f, 0.0f, c1});
    vertices_.push_back(BatchVertex{x2, y2, 0.0f, 0.0f, c2});
}

// ---------------------------------------------------------------------------
// High-Level Sprites, Backgrounds, Tiles & Text
// ---------------------------------------------------------------------------

void Renderer2D::draw_tpag(
    std::int32_t tpag_index,
    float x,
    float y,
    float xscale,
    float yscale,
    float angle_deg,
    std::uint32_t bgr,
    float alpha,
    float origin_x,
    float origin_y) {
    if (!initialized_ || data_ == nullptr || tpag_index < 0 ||
        static_cast<std::size_t>(tpag_index) >= data_->tpag_items.size()) {
        return;
    }
    const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(tpag_index)];
    const GpuTexture* tex_ptr = ensure_texture_loaded(tp.sheet_id);
    if (tex_ptr == nullptr) {
        return;
    }
    const GpuTexture& tex = *tex_ptr;
    const float inv_w = 1.0f / static_cast<float>(tex.width);
    const float inv_h = 1.0f / static_cast<float>(tex.height);

    const float u0 = static_cast<float>(tp.src_x) * inv_w;
    const float v0 = static_cast<float>(tp.src_y) * inv_h;
    const float u1 = static_cast<float>(tp.src_x + tp.src_w) * inv_w;
    const float v1 = static_cast<float>(tp.src_y + tp.src_h) * inv_h;

    const float lx0 = (static_cast<float>(tp.target_x) - origin_x) * xscale;
    const float ly0 = (static_cast<float>(tp.target_y) - origin_y) * yscale;
    const float lx1 = (static_cast<float>(tp.target_x + tp.target_w) - origin_x) * xscale;
    const float ly1 = (static_cast<float>(tp.target_y + tp.target_h) - origin_y) * yscale;

    const std::uint32_t col = pack_bgr_alpha(bgr, alpha);

    if (std::fabs(angle_deg) < 1e-4f) {
        push_quad(
            tex.handle,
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

    push_quad(
        tex.handle,
        rot_x(lx0, ly0), rot_y(lx0, ly0), u0, v0, col,
        rot_x(lx1, ly0), rot_y(lx1, ly0), u1, v0, col,
        rot_x(lx1, ly1), rot_y(lx1, ly1), u1, v1, col,
        rot_x(lx0, ly1), rot_y(lx0, ly1), u0, v1, col);
}

void Renderer2D::draw_sprite(
    std::int32_t sprite_index,
    std::int32_t subimg,
    float x,
    float y,
    float xscale,
    float yscale,
    float angle_deg,
    std::uint32_t bgr,
    float alpha) {
    if (!initialized_ || data_ == nullptr || sprite_index < 0 ||
        static_cast<std::size_t>(sprite_index) >= data_->sprites.size()) {
        return;
    }
    const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(sprite_index)];
    if (spr.frame_tpag_indices.empty()) {
        return;
    }
    const std::int32_t n = static_cast<std::int32_t>(spr.frame_tpag_indices.size());
    std::int32_t frame = subimg % n;
    if (frame < 0) frame += n;

    draw_tpag(
        spr.frame_tpag_indices[static_cast<std::size_t>(frame)],
        x,
        y,
        xscale,
        yscale,
        angle_deg,
        bgr,
        alpha,
        static_cast<float>(spr.origin_x),
        static_cast<float>(spr.origin_y));
}

void Renderer2D::draw_sprite_part(
    std::int32_t sprite_index,
    std::int32_t subimg,
    float left,
    float top,
    float width,
    float height,
    float x,
    float y,
    float xscale,
    float yscale,
    std::uint32_t bgr,
    float alpha) {
    if (!initialized_ || data_ == nullptr || sprite_index < 0 ||
        static_cast<std::size_t>(sprite_index) >= data_->sprites.size()) {
        return;
    }
    const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(sprite_index)];
    if (spr.frame_tpag_indices.empty()) return;
    const std::int32_t n = static_cast<std::int32_t>(spr.frame_tpag_indices.size());
    std::int32_t frame = subimg % n;
    if (frame < 0) frame += n;

    const std::int32_t tpag_idx = spr.frame_tpag_indices[static_cast<std::size_t>(frame)];
    if (tpag_idx < 0 || static_cast<std::size_t>(tpag_idx) >= data_->tpag_items.size()) return;
    const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(tpag_idx)];
    const GpuTexture* tex_ptr = ensure_texture_loaded(tp.sheet_id);
    if (tex_ptr == nullptr) return;
    const GpuTexture& tex = *tex_ptr;

    // Clip requested rect [left, left+width) against trimmed TPAG target rect
    const float t_l = static_cast<float>(tp.target_x);
    const float t_t = static_cast<float>(tp.target_y);
    const float t_r = t_l + static_cast<float>(tp.target_w);
    const float t_b = t_t + static_cast<float>(tp.target_h);

    const float c_l = std::max(left, t_l);
    const float c_t = std::max(top, t_t);
    const float c_r = std::min(left + width, t_r);
    const float c_b = std::min(top + height, t_b);
    if (c_r <= c_l || c_b <= c_t) return;

    const float sx_scale = (tp.target_w > 0) ? (static_cast<float>(tp.src_w) / static_cast<float>(tp.target_w)) : 1.0f;
    const float sy_scale = (tp.target_h > 0) ? (static_cast<float>(tp.src_h) / static_cast<float>(tp.target_h)) : 1.0f;

    const float inv_w = 1.0f / static_cast<float>(tex.width);
    const float inv_h = 1.0f / static_cast<float>(tex.height);

    const float u0 = (static_cast<float>(tp.src_x) + (c_l - t_l) * sx_scale) * inv_w;
    const float v0 = (static_cast<float>(tp.src_y) + (c_t - t_t) * sy_scale) * inv_h;
    const float u1 = (static_cast<float>(tp.src_x) + (c_r - t_l) * sx_scale) * inv_w;
    const float v1 = (static_cast<float>(tp.src_y) + (c_b - t_t) * sy_scale) * inv_h;

    const float dx0 = x + (c_l - left) * xscale;
    const float dy0 = y + (c_t - top) * yscale;
    const float dx1 = x + (c_r - left) * xscale;
    const float dy1 = y + (c_b - top) * yscale;
    const std::uint32_t col = pack_bgr_alpha(bgr, alpha);

    push_quad(
        tex.handle,
        dx0, dy0, u0, v0, col,
        dx1, dy0, u1, v0, col,
        dx1, dy1, u1, v1, col,
        dx0, dy1, u0, v1, col);
}

void Renderer2D::draw_sprite_stretched(
    std::int32_t sprite_index,
    std::int32_t subimg,
    float x,
    float y,
    float width,
    float height,
    std::uint32_t bgr,
    float alpha) {
    if (data_ == nullptr || sprite_index < 0 ||
        static_cast<std::size_t>(sprite_index) >= data_->sprites.size()) {
        return;
    }
    const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(sprite_index)];
    if (spr.width == 0u || spr.height == 0u) return;
    const float sx = width / static_cast<float>(spr.width);
    const float sy = height / static_cast<float>(spr.height);
    const std::int32_t n = static_cast<std::int32_t>(spr.frame_tpag_indices.size());
    if (n == 0) return;
    std::int32_t frame = subimg % n;
    if (frame < 0) frame += n;
    draw_tpag(spr.frame_tpag_indices[static_cast<std::size_t>(frame)], x, y, sx, sy, 0.0f, bgr, alpha, 0.0f, 0.0f);
}

void Renderer2D::draw_sprite_tiled(
    std::int32_t sprite_index,
    std::int32_t subimg,
    float x,
    float y,
    float xscale,
    float yscale,
    std::uint32_t bgr,
    float alpha,
    float view_x,
    float view_y,
    float view_w,
    float view_h) {
    if (data_ == nullptr || sprite_index < 0 ||
        static_cast<std::size_t>(sprite_index) >= data_->sprites.size()) {
        return;
    }
    const SpriteAsset& spr = data_->sprites[static_cast<std::size_t>(sprite_index)];
    const float sw = static_cast<float>(spr.width) * std::fabs(xscale);
    const float sh = static_cast<float>(spr.height) * std::fabs(yscale);
    if (sw < 1.0f || sh < 1.0f) return;

    float start_x = x - std::floor((x - view_x) / sw) * sw - sw;
    float start_y = y - std::floor((y - view_y) / sh) * sh - sh;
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
    float x,
    float y,
    bool tile_x,
    bool tile_y,
    bool stretch,
    float view_x,
    float view_y,
    float view_w,
    float view_h,
    std::uint32_t bgr,
    float alpha) {
    if (!initialized_ || data_ == nullptr || bg_index < 0 ||
        static_cast<std::size_t>(bg_index) >= data_->backgrounds.size()) {
        return;
    }
    const BackgroundAsset& bg = data_->backgrounds[static_cast<std::size_t>(bg_index)];
    if (bg.tpag_index < 0 || static_cast<std::size_t>(bg.tpag_index) >= data_->tpag_items.size()) {
        return;
    }
    const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(bg.tpag_index)];
    const float bw = static_cast<float>(tp.bound_w > 0 ? tp.bound_w : tp.target_w);
    const float bh = static_cast<float>(tp.bound_h > 0 ? tp.bound_h : tp.target_h);
    if (bw < 1.0f || bh < 1.0f) return;

    if (stretch) {
        draw_tpag(bg.tpag_index, view_x, view_y, view_w / bw, view_h / bh, 0.0f, bgr, alpha, 0.0f, 0.0f);
        return;
    }

    if (!tile_x && !tile_y) {
        draw_tpag(bg.tpag_index, x, y, 1.0f, 1.0f, 0.0f, bgr, alpha, 0.0f, 0.0f);
        return;
    }

    float sx = x;
    float ex = x + bw;
    if (tile_x) {
        sx = x - std::ceil((x - view_x) / bw) * bw;
        ex = view_x + view_w;
    }

    float sy = y;
    float ey = y + bh;
    if (tile_y) {
        sy = y - std::ceil((y - view_y) / bh) * bh;
        ey = view_y + view_h;
    }

    for (float ty = sy; ty < ey; ty += bh) {
        for (float tx = sx; tx < ex; tx += bw) {
            draw_tpag(bg.tpag_index, tx, ty, 1.0f, 1.0f, 0.0f, bgr, alpha, 0.0f, 0.0f);
        }
    }
}

void Renderer2D::draw_room_tile(const RoomTile& tile) {
    if (!initialized_ || data_ == nullptr || tile.asset_id < 0 ||
        static_cast<std::size_t>(tile.asset_id) >= data_->backgrounds.size()) {
        return;
    }
    const BackgroundAsset& bg = data_->backgrounds[static_cast<std::size_t>(tile.asset_id)];
    if (bg.tpag_index < 0 || static_cast<std::size_t>(bg.tpag_index) >= data_->tpag_items.size()) {
        return;
    }
    const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(bg.tpag_index)];
    const GpuTexture* tex_ptr = ensure_texture_loaded(tp.sheet_id);
    if (tex_ptr == nullptr) {
        return;
    }
    const GpuTexture& tex = *tex_ptr;
    const float inv_w = 1.0f / static_cast<float>(tex.width);
    const float inv_h = 1.0f / static_cast<float>(tex.height);

    const float u0 = static_cast<float>(tp.src_x + tile.src_x) * inv_w;
    const float v0 = static_cast<float>(tp.src_y + tile.src_y) * inv_h;
    const float u1 = static_cast<float>(tp.src_x + tile.src_x + tile.width) * inv_w;
    const float v1 = static_cast<float>(tp.src_y + tile.src_y + tile.height) * inv_h;

    const float dx0 = static_cast<float>(tile.x);
    const float dy0 = static_cast<float>(tile.y);
    const float dx1 = dx0 + static_cast<float>(tile.width) * tile.scale_x;
    const float dy1 = dy0 + static_cast<float>(tile.height) * tile.scale_y;

    const float alpha = static_cast<float>((tile.color >> 24u) & 0xFFu) / 255.0f;
    const std::uint32_t col = pack_bgr_alpha(tile.color & 0x00FFFFFFu, alpha);

    push_quad(
        tex.handle,
        dx0, dy0, u0, v0, col,
        dx1, dy0, u1, v0, col,
        dx1, dy1, u1, v1, col,
        dx0, dy1, u0, v1, col);
}

// ---------------------------------------------------------------------------
// Text Layout & Bitmap Font Rendering
// ---------------------------------------------------------------------------

std::vector<std::string> Renderer2D::split_text_lines(
    const GameData& data,
    const FontAsset& font,
    bool builtin,
    std::string_view text,
    float max_w) {
    const bool hash_newline = !data.profile.is_gms2;

    // First split on explicit newlines (\n, \r\n, and '#' in GMS1)
    std::vector<std::string> raw_lines;
    std::string cur;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '\r') {
            if (i + 1u < text.size() && text[i + 1u] == '\n') {
                ++i;
            }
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

    if (max_w <= 0.0f) {
        return raw_lines;
    }

    // Word wrap when max_w > 0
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
    const GameData& data,
    std::int32_t font_idx,
    std::string_view text,
    float& out_w,
    float& out_h,
    float sep,
    float max_w) {
    const FontAsset* font = resolve_font(data, font_idx);
    if (font == nullptr) {
        out_w = out_h = 0.0f;
        return;
    }
    const bool builtin = font_idx == -1;
    const std::vector<std::string> lines = split_text_lines(data, *font, builtin, text, max_w);
    const float lh = compute_font_line_height(*font);
    const float line_step = (sep >= 0.0f) ? sep : lh;

    float max_line_w = 0.0f;
    for (const std::string& l : lines) {
        max_line_w = std::max(max_line_w, measure_single_line_width(*font, builtin, l));
    }
    out_w = max_line_w;
    out_h = lines.empty() ? 0.0f : (static_cast<float>(lines.size() - 1u) * line_step + lh);
}

void Renderer2D::draw_text(
    std::string_view text,
    float x,
    float y,
    float xscale,
    float yscale,
    float angle_deg,
    std::uint32_t bgr,
    float alpha,
    float sep,
    float max_w) {
    if (!initialized_ || data_ == nullptr || text.empty()) {
        return;
    }

    const std::uint32_t effective_bgr = (bgr == 0xFFFFFFFFu) ? draw_color_ : (bgr & 0x00FFFFFFu);
    const float effective_alpha = (alpha < 0.0f) ? draw_alpha_ : alpha;
    const std::uint32_t col = pack_bgr_alpha(effective_bgr, effective_alpha);

    const bool builtin = draw_font_ == -1;
    const FontAsset* selected = resolve_font(*data_, draw_font_);
    if (selected == nullptr) return;
    const FontAsset& font = *selected;
    GpuTexture tex = builtin_font_tex_;
    std::uint16_t atlas_x = 0, atlas_y = 0;
    if (!builtin) {
        if (font.tpag_index < 0 || static_cast<std::size_t>(font.tpag_index) >= data_->tpag_items.size()) return;
        const TexturePageItem& tp = data_->tpag_items[static_cast<std::size_t>(font.tpag_index)];
        const GpuTexture* tex_ptr = ensure_texture_loaded(tp.sheet_id);
        if (tex_ptr == nullptr) return;
        tex = *tex_ptr;
        atlas_x = tp.src_x;
        atlas_y = tp.src_y;
    }
    if (tex.handle == 0) return;
    const float inv_w = 1.0f / static_cast<float>(tex.width);
    const float inv_h = 1.0f / static_cast<float>(tex.height);

    const std::vector<std::string> lines = split_text_lines(*data_, font, builtin, text, max_w);
    const float base_lh = compute_font_line_height(font);
    const float line_step = (sep >= 0.0f) ? sep : base_lh;
    const float total_h = lines.empty() ? 0.0f : (static_cast<float>(lines.size() - 1u) * line_step + base_lh);

    float start_ly = 0.0f;
    if (draw_valign_ == 1) {
        start_ly = -total_h * 0.5f;
    } else if (draw_valign_ == 2) {
        start_ly = -total_h;
    }

    const float rad = angle_deg * (kPi / 180.0f);
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const bool rotated = std::fabs(angle_deg) >= 1e-4f;

    auto xform_x = [&](float lx, float ly) {
        const float sx = lx * xscale;
        const float sy = ly * yscale;
        return rotated ? (x + sx * cs + sy * sn) : (x + sx);
    };
    auto xform_y = [&](float lx, float ly) {
        const float sx = lx * xscale;
        const float sy = ly * yscale;
        return rotated ? (y - sx * sn + sy * cs) : (y + sy);
    };

    for (std::size_t li = 0; li < lines.size(); ++li) {
        const std::string& line = lines[li];
        const float lw = measure_single_line_width(font, builtin, line);
        float pen_x = 0.0f;
        if (draw_halign_ == 1) {
            pen_x = -lw * 0.5f;
        } else if (draw_halign_ == 2) {
            pen_x = -lw;
        }
        const float pen_y = start_ly + static_cast<float>(li) * line_step;

        std::size_t pos = 0;
        while (pos < line.size()) {
            const std::uint32_t cp = next_utf8_codepoint(line, pos);
            const FontGlyph* g = nullptr;
            if (builtin) {
                g = find_glyph(font, cp);
            } else if (cp <= 0xFFFFu) {
                const auto& gmap = font_glyph_maps_[static_cast<std::size_t>(draw_font_)];
                const auto git = gmap.find(static_cast<std::uint16_t>(cp));
                if (git != gmap.end()) g = &font.glyphs[git->second];
            }
            if (g == nullptr) {
                g = missing_glyph(font, builtin);
                if (g == nullptr) continue;
            }

            if (g->w > 0 && g->h > 0) {
                // Fit the shared atlas to the proportional cell widths of the older runner.
                const float glyph_scale_x = builtin && !data_->profile.is_gms2
                    ? static_cast<float>(g->shift) / (g->character < 127u ? 9.0f : 8.0f)
                    : font.scale_x;
                const float gx0 = pen_x + static_cast<float>(g->offset) * glyph_scale_x;
                const float gy0 = pen_y;
                const float gx1 = gx0 + static_cast<float>(g->w) * glyph_scale_x;
                const float gy1 = gy0 + (builtin ? static_cast<float>(font.line_height)
                                                 : static_cast<float>(g->h) * font.scale_y);

                const float u0 = static_cast<float>(atlas_x + g->x) * inv_w;
                const float v0 = static_cast<float>(atlas_y + g->y) * inv_h;
                const float u1 = static_cast<float>(atlas_x + g->x + g->w) * inv_w;
                const float v1 = static_cast<float>(atlas_y + g->y + g->h) * inv_h;

                push_quad(
                    tex.handle,
                    xform_x(gx0, gy0), xform_y(gx0, gy0), u0, v0, col,
                    xform_x(gx1, gy0), xform_y(gx1, gy0), u1, v0, col,
                    xform_x(gx1, gy1), xform_y(gx1, gy1), u1, v1, col,
                    xform_x(gx0, gy1), xform_y(gx0, gy1), u0, v1, col);
            }

            pen_x += static_cast<float>(g->shift) * font.scale_x;
        }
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
        // GM draw_rectangle fills inclusive of x2, y2 (+1 px)
        push_quad(
            white_tex_,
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

void Renderer2D::draw_circle(
    float cx, float cy, float radius, bool outline,
    std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments) {
    draw_ellipse(cx - radius, cy - radius, cx + radius, cy + radius, outline, c_inner, c_outer, alpha, segments);
}

void Renderer2D::draw_ellipse(
    float x1, float y1, float x2, float y2, bool outline,
    std::uint32_t c_inner, std::uint32_t c_outer, float alpha, int segments) {
    if (!initialized_) return;
    const int n = std::max(8, segments);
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

    push_quad(
        white_tex_,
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
    push_triangle(
        white_tex_,
        x1, y1, pack_bgr_alpha(c1, alpha),
        x2, y2, pack_bgr_alpha(c2, alpha),
        x3, y3, pack_bgr_alpha(c3, alpha));
}

void Renderer2D::draw_point(float x, float y, std::uint32_t bgr, float alpha) {
    draw_rectangle(x, y, x, y, false, bgr, bgr, bgr, bgr, alpha);
}

} // namespace gms
