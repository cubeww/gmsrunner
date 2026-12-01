#pragma once

#include <string>
#include <string_view>

namespace gms {

enum class GlslTarget : int {
    Desktop330Core = 0, // OpenGL 3.3 Core (#version 330 core)
    WebGL2_ES100 = 1,   // Native WebGL 2.0 GLSL ES 1.00
    WebGL2_ES300 = 2,   // WebGL 2.0 GLSL ES 3.00 es (#version 300 es)
};

enum class ShaderStage : int {
    Vertex = 0,
    Fragment = 1,
};

struct TranslatedShader {
    std::string source;
    bool uses_frag_color = false;
    bool uses_frag_data = false;
    bool uses_derivatives = false;
};

// Deterministic GLSL ES 1.00 -> GLSL 330 Core / GLSL ES 300 es / WebGL2 ES 1.00 translator.
[[nodiscard]] TranslatedShader translate_gles100_shader(
    std::string_view gles100_source,
    ShaderStage stage,
    GlslTarget target);

} // namespace gms
