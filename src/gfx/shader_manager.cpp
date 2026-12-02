#include "gfx/shader_manager.h"

#include "core/log.h"
#include "gfx/gl_headers.h"
#include "gfx/gl_state.h"
#include "gfx/shader_translator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gms {

namespace {

constexpr const char* kFallbackSdfVertGLES = R"(
#define MATRIX_VIEW 0
#define MATRIX_PROJECTION 1
#define MATRIX_WORLD 2
#define MATRIX_WORLD_VIEW 3
#define MATRIX_WORLD_VIEW_PROJECTION 4
#define MATRICES_MAX 5
uniform mat4 gm_Matrices[MATRICES_MAX];
attribute vec3 in_Position;
attribute vec4 in_Colour;
attribute vec2 in_TextureCoord;
varying vec2 v_vTexcoord;
varying vec4 v_vColour;
void main() {
    gl_Position = gm_Matrices[MATRIX_WORLD_VIEW_PROJECTION] * vec4(in_Position, 1.0);
    v_vColour = in_Colour;
    v_vTexcoord = in_TextureCoord;
}
)";

constexpr const char* kFallbackSdfFragGLES = R"(
precision mediump float;
uniform sampler2D gm_BaseTexture;
varying vec2 v_vTexcoord;
varying vec4 v_vColour;
void main() {
    vec4 texcol = texture2D(gm_BaseTexture, v_vTexcoord);
    float spread = max(fwidth(texcol.a), 0.001);
    float a = smoothstep(0.5 - spread, 0.5 + spread, texcol.a);
    gl_FragColor = vec4(v_vColour.rgb, v_vColour.a * a);
}
)";

int infer_attribute_usage(std::string_view name) noexcept {
    if (name == "in_Position" || name.rfind("in_Position", 0) == 0) return 1; // VU_POSITION
    if (name == "in_Colour" || name == "in_Color" ||
        name.rfind("in_Colour", 0) == 0 || name.rfind("in_Color", 0) == 0) return 2; // VU_COLOR
    if (name == "in_Normal" || name.rfind("in_Normal", 0) == 0) return 3; // VU_NORMAL
    if (name == "in_TextureCoord" || name.rfind("in_TextureCoord", 0) == 0) return 4; // VU_TEXCOORD
    return 4; // Default custom attributes behave like texcoord/generic in GM
}

bool compile_stage_gl(GLenum stage, std::string_view src, GLuint& out_shader, std::string& out_error) {
    out_shader = glCreateShader(stage);
    const char* ptr = src.data();
    const GLint len = static_cast<GLint>(src.size());
    glShaderSource(out_shader, 1, &ptr, &len);
    glCompileShader(out_shader);

    GLint ok = 0;
    glGetShaderiv(out_shader, GL_COMPILE_STATUS, &ok);
    if (ok == 0) {
        GLint log_len = 0;
        glGetShaderiv(out_shader, GL_INFO_LOG_LENGTH, &log_len);
        std::string info(static_cast<std::size_t>(std::max<GLint>(1, log_len)), '\0');
        glGetShaderInfoLog(out_shader, log_len, nullptr, info.data());
        while (!info.empty() && (info.back() == '\0' || info.back() == '\n' || info.back() == '\r')) {
            info.pop_back();
        }
        glDeleteShader(out_shader);
        out_shader = 0;
        out_error = std::move(info);
        return false;
    }
    return true;
}

} // namespace

ShaderManager::~ShaderManager() {
    shutdown();
}

void ShaderManager::shutdown() {
    for (CompiledShader& sh : shaders_) {
        if (sh.program != 0u) {
            glDeleteProgram(sh.program);
            sh.program = 0u;
        }
    }
    shaders_.clear();
    uniform_table_.clear();
    if (fallback_sdf_shader_.program != 0u) {
        glDeleteProgram(fallback_sdf_shader_.program);
    }
    fallback_sdf_shader_ = CompiledShader{};
    sdf_shader_index_ = -1;
    compiled_count_ = 0;
    failed_count_ = 0;
}

bool ShaderManager::build_program_from_sources(
    const std::string& name,
    std::string_view vs_src,
    std::string_view fs_src,
    const std::vector<std::string>& vertex_attributes,
    std::uint32_t& out_program,
    std::string& out_error) {
    GLuint vs = 0;
    GLuint fs = 0;
    if (!compile_stage_gl(GL_VERTEX_SHADER, vs_src, vs, out_error)) {
        out_error = log_format("VS '%s': %s", name.c_str(), out_error.c_str());
        return false;
    }
    if (!compile_stage_gl(GL_FRAGMENT_SHADER, fs_src, fs, out_error)) {
        glDeleteShader(vs);
        out_error = log_format("FS '%s': %s", name.c_str(), out_error.c_str());
        return false;
    }

    const GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);

    // Pre-bind standard GM vertex attributes so BatchRenderer VAO (0..3) matches directly.
    glBindAttribLocation(prog, 0, "in_Position");
    glBindAttribLocation(prog, 1, "in_Normal");
    glBindAttribLocation(prog, 2, "in_TextureCoord");
    glBindAttribLocation(prog, 3, "in_Colour");
    // Bind any additional custom attributes deterministically at locations 4+.
    GLuint next_custom_loc = 4u;
    for (const std::string& attr : vertex_attributes) {
        if (attr.empty() || attr == "in_Position" || attr == "in_Normal" ||
            attr == "in_TextureCoord" || attr == "in_Colour") {
            continue;
        }
        if (next_custom_loc < 16u) {
            glBindAttribLocation(prog, next_custom_loc++, attr.c_str());
        }
    }

    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok == 0) {
        GLint log_len = 0;
        glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &log_len);
        std::string info(static_cast<std::size_t>(std::max<GLint>(1, log_len)), '\0');
        glGetProgramInfoLog(prog, log_len, nullptr, info.data());
        while (!info.empty() && (info.back() == '\0' || info.back() == '\n' || info.back() == '\r')) {
            info.pop_back();
        }
        glDeleteProgram(prog);
        out_error = log_format("LINK '%s': %s", name.c_str(), info.c_str());
        return false;
    }

    out_program = prog;
    return true;
}

void ShaderManager::introspect_program(
    std::int32_t shader_index,
    const std::vector<std::string>& vertex_attributes,
    CompiledShader& sh) {
    const GLuint prog = sh.program;
    glUseProgram(prog);

    // GM built-in uniforms
    sh.u_gm_matrices = glGetUniformLocation(prog, "gm_Matrices");
    sh.u_gm_base_texture = glGetUniformLocation(prog, "gm_BaseTexture");
    sh.u_gm_alpha_test_enabled = glGetUniformLocation(prog, "gm_AlphaTestEnabled");
    sh.u_gm_alpha_ref_value = glGetUniformLocation(prog, "gm_AlphaRefValue");
    sh.u_gm_vs_fog_enabled = glGetUniformLocation(prog, "gm_VS_FogEnabled");
    sh.u_gm_ps_fog_enabled = glGetUniformLocation(prog, "gm_PS_FogEnabled");
    sh.u_gm_fog_start = glGetUniformLocation(prog, "gm_FogStart");
    sh.u_gm_rcp_fog_range = glGetUniformLocation(prog, "gm_RcpFogRange");
    sh.u_gm_fog_colour = glGetUniformLocation(prog, "gm_FogColour");
    sh.u_gm_lighting_enabled = glGetUniformLocation(prog, "gm_LightingEnabled");
    sh.u_gm_ambient_colour = glGetUniformLocation(prog, "gm_AmbientColour");
    sh.u_gm_lights_direction = glGetUniformLocation(prog, "gm_Lights_Direction");
    sh.u_gm_lights_pos_range = glGetUniformLocation(prog, "gm_Lights_PosRange");
    sh.u_gm_lights_colour = glGetUniformLocation(prog, "gm_Lights_Colour");

    // Standard attribute locations
    sh.a_position = glGetAttribLocation(prog, "in_Position");
    sh.a_normal = glGetAttribLocation(prog, "in_Normal");
    sh.a_texcoord = glGetAttribLocation(prog, "in_TextureCoord");
    sh.a_colour = glGetAttribLocation(prog, "in_Colour");

    // Custom vertex attribute bindings (preserving exact SHDR declaration order)
    sh.custom_attribs.clear();
    if (!vertex_attributes.empty()) {
        sh.custom_attribs.reserve(vertex_attributes.size());
        for (const std::string& attr : vertex_attributes) {
            GLint loc = glGetAttribLocation(prog, attr.c_str());
            if (loc < 0) {
                const std::string alt = "_gm_kw_" + attr;
                loc = glGetAttribLocation(prog, alt.c_str());
            }
            sh.custom_attribs.push_back(ShaderAttribBinding{
                attr,
                static_cast<std::int32_t>(loc),
                infer_attribute_usage(attr),
            });
        }
    } else {
        GLint attr_count = 0;
        glGetProgramiv(prog, GL_ACTIVE_ATTRIBUTES, &attr_count);
        for (GLint i = 0; i < attr_count; ++i) {
            char name_buf[256]{};
            GLsizei len = 0;
            GLint size = 0;
            GLenum type = 0;
            glGetActiveAttrib(prog, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name_buf)), &len, &size, &type, name_buf);
            const std::string aname(name_buf, static_cast<std::size_t>(len));
            sh.custom_attribs.push_back(ShaderAttribBinding{
                aname,
                static_cast<std::int32_t>(glGetAttribLocation(prog, aname.c_str())),
                infer_attribute_usage(aname),
            });
        }
    }

    // Bind gm_BaseTexture to stage 0
    sh.sampler_stages.clear();
    sh.sampler_stages["gm_BaseTexture"] = 0;
    sh.sampler_stage_count = 1;
    if (sh.u_gm_base_texture >= 0) {
        glUniform1i(sh.u_gm_base_texture, 0);
    }

    // Introspect all active uniforms and assign sampler texture stages 1..7
    sh.uniform_handles.clear();
    GLint uniform_count = 0;
    glGetProgramiv(prog, GL_ACTIVE_UNIFORMS, &uniform_count);
    for (GLint i = 0; i < uniform_count; ++i) {
        char name_buf[256]{};
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(prog, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name_buf)), &len, &size, &type, name_buf);
        std::string uname(name_buf, static_cast<std::size_t>(len));
        // Strip trailing "[0]" reported by drivers for array uniforms
        if (const std::size_t br = uname.find('['); br != std::string::npos) {
            uname.resize(br);
        }

        const GLint loc = glGetUniformLocation(prog, uname.c_str());
        if (loc < 0) continue;

        if (type == GL_SAMPLER_2D || type == GL_SAMPLER_CUBE) {
            if (uname != "gm_BaseTexture") {
                if (sh.sampler_stage_count < kMaxTextureStages) {
                    const int stage = sh.sampler_stage_count++;
                    sh.sampler_stages[uname] = stage;
                    glUniform1i(loc, stage);
                }
            }
            continue;
        }

        const std::int32_t handle = static_cast<std::int32_t>(uniform_table_.size());
        uniform_table_.push_back(ShaderUniformMeta{
            shader_index,
            static_cast<std::int32_t>(loc),
            static_cast<std::uint32_t>(type),
            static_cast<std::int32_t>(size),
            uname,
        });
        sh.uniform_handles[uname] = handle;
    }

    glUseProgram(0);
}

bool ShaderManager::compile_and_register(
    std::int32_t shader_index,
    const std::string& name,
    std::string_view gles_vs,
    std::string_view gles_fs,
    const std::vector<std::string>& vertex_attributes,
    CompiledShader& out) {
    out = CompiledShader{};
    out.name = name;
    if (gles_vs.empty() || gles_fs.empty()) {
        return false;
    }

    std::string err;
#if defined(__EMSCRIPTEN__)
    // WebGL 2.0: try native GLSL ES 1.00 first, then fall back to GLSL ES 3.00 es if needed.
    const TranslatedShader vs100 = translate_gles100_shader(gles_vs, ShaderStage::Vertex, GlslTarget::WebGL2_ES100);
    const TranslatedShader fs100 = translate_gles100_shader(gles_fs, ShaderStage::Fragment, GlslTarget::WebGL2_ES100);
    if (!build_program_from_sources(name, vs100.source, fs100.source, vertex_attributes, out.program, err)) {
        const TranslatedShader vs300 = translate_gles100_shader(gles_vs, ShaderStage::Vertex, GlslTarget::WebGL2_ES300);
        const TranslatedShader fs300 = translate_gles100_shader(gles_fs, ShaderStage::Fragment, GlslTarget::WebGL2_ES300);
        std::string err300;
        if (!build_program_from_sources(name, vs300.source, fs300.source, vertex_attributes, out.program, err300)) {
            log_warn("shader", log_format("Failed to compile shader '%s' (ES100: %s | ES300: %s)",
                                          name.c_str(), err.c_str(), err300.c_str()));
            return false;
        }
    }
#else
    // Desktop OpenGL 3.3 Core: deterministic GLSL ES 1.00 -> GLSL 330 Core translation.
    const TranslatedShader vs330 = translate_gles100_shader(gles_vs, ShaderStage::Vertex, GlslTarget::Desktop330Core);
    const TranslatedShader fs330 = translate_gles100_shader(gles_fs, ShaderStage::Fragment, GlslTarget::Desktop330Core);
    if (!build_program_from_sources(name, vs330.source, fs330.source, vertex_attributes, out.program, err)) {
        log_warn("shader", log_format("Failed to compile shader '%s': %s", name.c_str(), err.c_str()));
        return false;
    }
#endif

    out.compiled = true;
    introspect_program(shader_index, vertex_attributes, out);
    return true;
}

void ShaderManager::init(const GameData& data) {
    shutdown();
    shaders_.resize(data.shaders.size());

    for (std::size_t i = 0; i < data.shaders.size(); ++i) {
        const ShaderAsset& asset = data.shaders[i];
        CompiledShader& slot = shaders_[i];
        slot.name = asset.name;

        const std::string_view vs = !asset.glsl_es_vertex.empty() ? std::string_view(asset.glsl_es_vertex)
                                                                  : std::string_view(asset.glsl_vertex);
        const std::string_view fs = !asset.glsl_es_fragment.empty() ? std::string_view(asset.glsl_es_fragment)
                                                                    : std::string_view(asset.glsl_fragment);
        if (vs.empty() || fs.empty()) {
            continue;
        }

        if (compile_and_register(static_cast<std::int32_t>(i), asset.name, vs, fs, asset.vertex_attributes, slot)) {
            ++compiled_count_;
            if (asset.name == "__yy_sdf_shader") {
                sdf_shader_index_ = static_cast<std::int32_t>(i);
            }
        } else {
            ++failed_count_;
        }
    }

    // Always compile internal SDF fallback shader so SDF fonts render even if __yy_sdf_shader is absent.
    const std::vector<std::string> std_attrs = {"in_Position", "in_Colour", "in_TextureCoord"};
    (void)compile_and_register(
        -2,
        "__gms_builtin_sdf_shader",
        kFallbackSdfVertGLES,
        kFallbackSdfFragGLES,
        std_attrs,
        fallback_sdf_shader_);

    if (!data.shaders.empty()) {
        log_debug("shader", log_format("Compiled %zu / %zu WAD shaders (failed=%zu)",
                                       compiled_count_, data.shaders.size(), failed_count_));
    }
}

bool ShaderManager::shader_is_compiled(std::int32_t shader_index) const noexcept {
    const CompiledShader* sh = get_shader(shader_index);
    return sh != nullptr && sh->compiled && sh->program != 0u;
}

const CompiledShader* ShaderManager::get_shader(std::int32_t shader_index) const noexcept {
    if (shader_index < 0 || static_cast<std::size_t>(shader_index) >= shaders_.size()) {
        return nullptr;
    }
    const CompiledShader& sh = shaders_[static_cast<std::size_t>(shader_index)];
    return sh.compiled ? &sh : nullptr;
}

const CompiledShader* ShaderManager::get_sdf_shader() const noexcept {
    if (sdf_shader_index_ >= 0) {
        if (const CompiledShader* sh = get_shader(sdf_shader_index_); sh != nullptr) {
            return sh;
        }
    }
    return fallback_sdf_shader_.compiled ? &fallback_sdf_shader_ : nullptr;
}

std::string ShaderManager::shader_get_name(std::int32_t shader_index) const {
    if (shader_index < 0 || static_cast<std::size_t>(shader_index) >= shaders_.size()) {
        return "<undefined>";
    }
    return shaders_[static_cast<std::size_t>(shader_index)].name;
}

std::int32_t ShaderManager::find_shader_by_name(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < shaders_.size(); ++i) {
        if (shaders_[i].name == name) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

std::int32_t ShaderManager::get_uniform_handle(std::int32_t shader_index, std::string_view name) const {
    const CompiledShader* sh = get_shader(shader_index);
    if (sh == nullptr || name.empty()) return -1;
    std::string key(name);
    if (const auto it = sh->uniform_handles.find(key); it != sh->uniform_handles.end()) {
        return it->second;
    }
    key = "_gm_kw_" + std::string(name);
    if (const auto it = sh->uniform_handles.find(key); it != sh->uniform_handles.end()) {
        return it->second;
    }
    return -1;
}

std::int32_t ShaderManager::get_sampler_index(std::int32_t shader_index, std::string_view name) const {
    const CompiledShader* sh = get_shader(shader_index);
    if (sh == nullptr || name.empty()) return -1;
    std::string key(name);
    if (const auto it = sh->sampler_stages.find(key); it != sh->sampler_stages.end()) {
        return it->second;
    }
    key = "_gm_kw_" + std::string(name);
    if (const auto it = sh->sampler_stages.find(key); it != sh->sampler_stages.end()) {
        return it->second;
    }
    return -1;
}

const ShaderUniformMeta* ShaderManager::get_uniform_meta(std::int32_t uniform_handle) const noexcept {
    if (uniform_handle < 0 || static_cast<std::size_t>(uniform_handle) >= uniform_table_.size()) {
        return nullptr;
    }
    return &uniform_table_[static_cast<std::size_t>(uniform_handle)];
}

void ShaderManager::set_uniform_f(
    GLStateCache& gl,
    std::int32_t uniform_handle,
    const float* vals,
    std::size_t count) {
    const ShaderUniformMeta* meta = get_uniform_meta(uniform_handle);
    if (meta == nullptr || vals == nullptr || count == 0u) return;
    const CompiledShader* sh = get_shader(meta->shader_index);
    if (sh == nullptr || sh->program == 0u) return;

    gl.bind_program(sh->program);
    const GLint loc = static_cast<GLint>(meta->gl_location);
    const GLsizei max_elems = static_cast<GLsizei>(std::max<std::int32_t>(1, meta->array_size));

    auto upload_vec = [&](int width) {
        const std::size_t elem_count = std::min<std::size_t>(
            static_cast<std::size_t>(max_elems),
            (count + static_cast<std::size_t>(width) - 1u) / static_cast<std::size_t>(width));
        const std::size_t needed = elem_count * static_cast<std::size_t>(width);
        std::vector<float> padded;
        const float* ptr = vals;
        if (count < needed) {
            padded.assign(needed, 0.0f);
            std::memcpy(padded.data(), vals, count * sizeof(float));
            ptr = padded.data();
        }
        switch (width) {
            case 1: glUniform1fv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            case 2: glUniform2fv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            case 3: glUniform3fv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            case 4: glUniform4fv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            default: break;
        }
    };

    switch (meta->gl_type) {
        case GL_FLOAT:      upload_vec(1); break;
        case GL_FLOAT_VEC2: upload_vec(2); break;
        case GL_FLOAT_VEC3: upload_vec(3); break;
        case GL_FLOAT_VEC4: upload_vec(4); break;
        case GL_INT:
        case GL_INT_VEC2:
        case GL_INT_VEC3:
        case GL_INT_VEC4:
        case GL_BOOL:
        case GL_BOOL_VEC2:
        case GL_BOOL_VEC3:
        case GL_BOOL_VEC4: {
            std::vector<std::int32_t> iv(count);
            for (std::size_t i = 0; i < count; ++i) iv[i] = static_cast<std::int32_t>(vals[i]);
            set_uniform_i(gl, uniform_handle, iv.data(), iv.size());
            break;
        }
        case GL_FLOAT_MAT2:
        case GL_FLOAT_MAT3:
        case GL_FLOAT_MAT4:
            set_uniform_matrix_array(gl, uniform_handle, vals, count);
            break;
        default:
            upload_vec(static_cast<int>(std::clamp<std::size_t>(count, 1u, 4u)));
            break;
    }
}

void ShaderManager::set_uniform_i(
    GLStateCache& gl,
    std::int32_t uniform_handle,
    const std::int32_t* vals,
    std::size_t count) {
    const ShaderUniformMeta* meta = get_uniform_meta(uniform_handle);
    if (meta == nullptr || vals == nullptr || count == 0u) return;
    const CompiledShader* sh = get_shader(meta->shader_index);
    if (sh == nullptr || sh->program == 0u) return;

    gl.bind_program(sh->program);
    const GLint loc = static_cast<GLint>(meta->gl_location);
    const GLsizei max_elems = static_cast<GLsizei>(std::max<std::int32_t>(1, meta->array_size));

    auto upload_ivec = [&](int width) {
        const std::size_t elem_count = std::min<std::size_t>(
            static_cast<std::size_t>(max_elems),
            (count + static_cast<std::size_t>(width) - 1u) / static_cast<std::size_t>(width));
        const std::size_t needed = elem_count * static_cast<std::size_t>(width);
        std::vector<GLint> padded;
        const GLint* ptr = reinterpret_cast<const GLint*>(vals);
        if (count < needed) {
            padded.assign(needed, 0);
            for (std::size_t i = 0; i < count; ++i) padded[i] = static_cast<GLint>(vals[i]);
            ptr = padded.data();
        }
        switch (width) {
            case 1: glUniform1iv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            case 2: glUniform2iv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            case 3: glUniform3iv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            case 4: glUniform4iv(loc, static_cast<GLsizei>(elem_count), ptr); break;
            default: break;
        }
    };

    switch (meta->gl_type) {
        case GL_INT:
        case GL_BOOL:       upload_ivec(1); break;
        case GL_INT_VEC2:
        case GL_BOOL_VEC2:  upload_ivec(2); break;
        case GL_INT_VEC3:
        case GL_BOOL_VEC3:  upload_ivec(3); break;
        case GL_INT_VEC4:
        case GL_BOOL_VEC4:  upload_ivec(4); break;
        case GL_FLOAT:
        case GL_FLOAT_VEC2:
        case GL_FLOAT_VEC3:
        case GL_FLOAT_VEC4: {
            std::vector<float> fv(count);
            for (std::size_t i = 0; i < count; ++i) fv[i] = static_cast<float>(vals[i]);
            set_uniform_f(gl, uniform_handle, fv.data(), fv.size());
            break;
        }
        default:
            upload_ivec(static_cast<int>(std::clamp<std::size_t>(count, 1u, 4u)));
            break;
    }
}

void ShaderManager::set_uniform_matrix_array(
    GLStateCache& gl,
    std::int32_t uniform_handle,
    const float* vals,
    std::size_t count) {
    const ShaderUniformMeta* meta = get_uniform_meta(uniform_handle);
    if (meta == nullptr || vals == nullptr || count == 0u) return;
    const CompiledShader* sh = get_shader(meta->shader_index);
    if (sh == nullptr || sh->program == 0u) return;

    gl.bind_program(sh->program);
    const GLint loc = static_cast<GLint>(meta->gl_location);
    const GLsizei max_elems = static_cast<GLsizei>(std::max<std::int32_t>(1, meta->array_size));

    if (meta->gl_type == GL_FLOAT_MAT2) {
        const GLsizei n = std::min(max_elems, static_cast<GLsizei>(count / 4u));
        if (n > 0) glUniformMatrix2fv(loc, n, GL_FALSE, vals);
    } else if (meta->gl_type == GL_FLOAT_MAT3) {
        const GLsizei n = std::min(max_elems, static_cast<GLsizei>(count / 9u));
        if (n > 0) glUniformMatrix3fv(loc, n, GL_FALSE, vals);
    } else {
        const GLsizei n = std::min(max_elems, static_cast<GLsizei>(count / 16u));
        if (n > 0) glUniformMatrix4fv(loc, n, GL_FALSE, vals);
    }
}

void ShaderManager::upload_gm_builtins(
    const CompiledShader& sh,
    const Mat4& world,
    const Mat4& view,
    const Mat4& proj,
    bool alpha_test_enabled,
    float alpha_ref,
    bool fog_enabled,
    float fog_start,
    float fog_end,
    std::uint32_t fog_bgr,
    bool lighting_enabled,
    std::uint32_t ambient_bgr,
    const float* light_dirs_32,
    const float* light_pos_range_32,
    const float* light_cols_32) const {
    if (sh.u_gm_matrices >= 0) {
        const Mat4 wv = Mat4::multiply(world, view);
        const Mat4 wvp = Mat4::multiply(wv, proj);
        float mats[5 * 16];
        std::memcpy(mats + 0 * 16, view.data(), 16 * sizeof(float));
        std::memcpy(mats + 1 * 16, proj.data(), 16 * sizeof(float));
        std::memcpy(mats + 2 * 16, world.data(), 16 * sizeof(float));
        std::memcpy(mats + 3 * 16, wv.data(), 16 * sizeof(float));
        std::memcpy(mats + 4 * 16, wvp.data(), 16 * sizeof(float));
        glUniformMatrix4fv(sh.u_gm_matrices, 5, GL_FALSE, mats);
    }

    if (sh.u_gm_base_texture >= 0) {
        glUniform1i(sh.u_gm_base_texture, 0);
    }

    if (sh.u_gm_alpha_test_enabled >= 0) {
        glUniform1i(sh.u_gm_alpha_test_enabled, alpha_test_enabled ? 1 : 0);
    }
    if (sh.u_gm_alpha_ref_value >= 0) {
        glUniform1f(sh.u_gm_alpha_ref_value, alpha_ref);
    }

    if (sh.u_gm_vs_fog_enabled >= 0) {
        glUniform1i(sh.u_gm_vs_fog_enabled, fog_enabled ? 1 : 0);
    }
    if (sh.u_gm_ps_fog_enabled >= 0) {
        glUniform1i(sh.u_gm_ps_fog_enabled, fog_enabled ? 1 : 0);
    }
    if (sh.u_gm_fog_start >= 0) {
        glUniform1f(sh.u_gm_fog_start, fog_start);
    }
    if (sh.u_gm_rcp_fog_range >= 0) {
        const float range = fog_end - fog_start;
        glUniform1f(sh.u_gm_rcp_fog_range, (std::fabs(range) > 1e-6f) ? (1.0f / range) : 0.0f);
    }
    if (sh.u_gm_fog_colour >= 0) {
        glUniform4f(
            sh.u_gm_fog_colour,
            static_cast<float>(fog_bgr & 0xFFu) / 255.0f,
            static_cast<float>((fog_bgr >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((fog_bgr >> 16u) & 0xFFu) / 255.0f,
            1.0f);
    }

    if (sh.u_gm_lighting_enabled >= 0) {
        glUniform1i(sh.u_gm_lighting_enabled, lighting_enabled ? 1 : 0);
    }
    if (sh.u_gm_ambient_colour >= 0) {
        glUniform4f(
            sh.u_gm_ambient_colour,
            static_cast<float>(ambient_bgr & 0xFFu) / 255.0f,
            static_cast<float>((ambient_bgr >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((ambient_bgr >> 16u) & 0xFFu) / 255.0f,
            1.0f);
    }
    if (sh.u_gm_lights_direction >= 0 && light_dirs_32 != nullptr) {
        glUniform4fv(sh.u_gm_lights_direction, 8, light_dirs_32);
    }
    if (sh.u_gm_lights_pos_range >= 0 && light_pos_range_32 != nullptr) {
        glUniform4fv(sh.u_gm_lights_pos_range, 8, light_pos_range_32);
    }
    if (sh.u_gm_lights_colour >= 0 && light_cols_32 != nullptr) {
        glUniform4fv(sh.u_gm_lights_colour, 8, light_cols_32);
    }
}

} // namespace gms
