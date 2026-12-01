#pragma once

#include "core/result.h"
#include "gfx/mat4.h"
#include "wad/game_data.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gms {

class GLStateCache;

struct ShaderUniformMeta {
    std::int32_t shader_index = -1;
    std::int32_t gl_location = -1;
    std::uint32_t gl_type = 0;
    std::int32_t array_size = 1;
    std::string name;
};

struct ShaderAttribBinding {
    std::string name;
    std::int32_t gl_location = -1;
    int usage = 0; // Matches vertex_usage_* (1=pos, 2=color, 3=normal, 4=texcoord)
};

struct CompiledShader {
    std::string name;
    std::uint32_t program = 0;
    bool compiled = false;

    // Standard GM built-in uniform locations
    std::int32_t u_gm_matrices = -1;
    std::int32_t u_gm_base_texture = -1;
    std::int32_t u_gm_alpha_test_enabled = -1;
    std::int32_t u_gm_alpha_ref_value = -1;
    std::int32_t u_gm_vs_fog_enabled = -1;
    std::int32_t u_gm_ps_fog_enabled = -1;
    std::int32_t u_gm_fog_start = -1;
    std::int32_t u_gm_rcp_fog_range = -1;
    std::int32_t u_gm_fog_colour = -1;
    std::int32_t u_gm_lighting_enabled = -1;
    std::int32_t u_gm_ambient_colour = -1;
    std::int32_t u_gm_lights_direction = -1;
    std::int32_t u_gm_lights_pos_range = -1;
    std::int32_t u_gm_lights_colour = -1;

    // Standard GM fixed-function attribute locations (pre-bound to 0..3)
    std::int32_t a_position = -1;
    std::int32_t a_normal = -1;
    std::int32_t a_texcoord = -1;
    std::int32_t a_colour = -1;

    // Custom vertex format attribute bindings in declaration order
    std::vector<ShaderAttribBinding> custom_attribs;

    // Uniform name -> global uniform handle (>= 0)
    std::unordered_map<std::string, std::int32_t> uniform_handles;
    // Sampler name -> texture stage (0..7)
    std::unordered_map<std::string, std::int32_t> sampler_stages;
    int sampler_stage_count = 1; // stage 0 is always gm_BaseTexture
};

// Compiles, introspects, and manages all WAD SHDR programs + internal SDF fallback shader.
class ShaderManager {
public:
    static constexpr int kMaxTextureStages = 8;

    ShaderManager() = default;
    ~ShaderManager();

    ShaderManager(const ShaderManager&) = delete;
    ShaderManager& operator=(const ShaderManager&) = delete;

    // Compiles all non-empty shaders in GameData::shaders and the internal SDF fallback shader.
    void init(const GameData& data);
    void shutdown();

    [[nodiscard]] std::size_t shader_count() const noexcept { return shaders_.size(); }
    [[nodiscard]] bool shader_is_compiled(std::int32_t shader_index) const noexcept;
    [[nodiscard]] const CompiledShader* get_shader(std::int32_t shader_index) const noexcept;
    [[nodiscard]] const CompiledShader* get_sdf_shader() const noexcept;
    [[nodiscard]] std::int32_t sdf_shader_index() const noexcept { return sdf_shader_index_; }
    [[nodiscard]] std::string shader_get_name(std::int32_t shader_index) const;
    [[nodiscard]] std::int32_t find_shader_by_name(std::string_view name) const noexcept;

    [[nodiscard]] std::int32_t get_uniform_handle(std::int32_t shader_index, std::string_view name) const;
    [[nodiscard]] std::int32_t get_sampler_index(std::int32_t shader_index, std::string_view name) const;
    [[nodiscard]] const ShaderUniformMeta* get_uniform_meta(std::int32_t uniform_handle) const noexcept;

    // Uniform setters (caller must flush current batch & ensure target shader is bound if active)
    void set_uniform_f(GLStateCache& gl, std::int32_t uniform_handle, const float* vals, std::size_t count);
    void set_uniform_i(GLStateCache& gl, std::int32_t uniform_handle, const std::int32_t* vals, std::size_t count);
    void set_uniform_matrix_array(GLStateCache& gl, std::int32_t uniform_handle, const float* vals, std::size_t count);

    // Uploads gm_Matrices, gm_AlphaTest*, gm_Fog*, gm_Lights_* to the currently bound compiled shader.
    void upload_gm_builtins(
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
        const float* light_cols_32) const;

    // Compilation stats (useful for CLI/logging diagnostics)
    [[nodiscard]] std::size_t compiled_count() const noexcept { return compiled_count_; }
    [[nodiscard]] std::size_t failed_count() const noexcept { return failed_count_; }

private:
    bool compile_and_register(
        std::int32_t shader_index,
        const std::string& name,
        std::string_view gles_vs,
        std::string_view gles_fs,
        const std::vector<std::string>& vertex_attributes,
        CompiledShader& out);
    bool build_program_from_sources(
        const std::string& name,
        std::string_view vs_src,
        std::string_view fs_src,
        const std::vector<std::string>& vertex_attributes,
        std::uint32_t& out_program,
        std::string& out_error);
    void introspect_program(
        std::int32_t shader_index,
        const std::vector<std::string>& vertex_attributes,
        CompiledShader& sh);

    std::vector<CompiledShader> shaders_;
    std::vector<ShaderUniformMeta> uniform_table_;
    CompiledShader fallback_sdf_shader_{};
    std::int32_t sdf_shader_index_ = -1;
    std::size_t compiled_count_ = 0;
    std::size_t failed_count_ = 0;
};

} // namespace gms
