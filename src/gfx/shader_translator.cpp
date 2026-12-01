#include "gfx/shader_translator.h"

#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>

namespace gms {

namespace {

bool is_ident_start(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalpha(u) != 0 || c == '_';
}

bool is_ident_char(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_';
}

bool is_precision_qualifier(std::string_view tok) noexcept {
    return tok == "lowp" || tok == "mediump" || tok == "highp";
}

// Identifiers legal in GLSL ES 1.00 that became reserved keywords in GLSL 330 Core / GLSL ES 3.00.
bool is_reserved_in_glsl3(std::string_view tok) noexcept {
    static const std::unordered_set<std::string_view> kReserved = {
        "sample", "smooth", "flat", "noperspective", "centroid", "patch",
        "subroutine", "common", "partition", "active", "resource", "filter",
        "input", "output", "buffer", "shared", "coherent", "volatile",
        "restrict", "readonly", "writeonly", "atomic_uint", "layout",
        "noperspective", "switch", "case", "default", "uint",
        "uvec2", "uvec3", "uvec4", "mat2x3", "mat2x4", "mat3x2", "mat3x4",
        "mat4x2", "mat4x3", "sampler3D", "isampler2D", "usampler2D",
    };
    return kReserved.find(tok) != kReserved.end();
}

std::string normalize_newlines(std::string_view src) {
    std::string out;
    out.reserve(src.size());
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (src[i] == '\r') {
            if (i + 1u < src.size() && src[i + 1u] == '\n') {
                ++i;
            }
            out.push_back('\n');
        } else {
            out.push_back(src[i]);
        }
    }
    return out;
}

std::string rewrite_identifier(
    std::string_view tok,
    ShaderStage stage,
    bool strip_precision,
    bool after_dot,
    TranslatedShader& meta) {
    if (after_dot) {
        return std::string(tok);
    }
    if (tok == "dFdx" || tok == "dFdy" || tok == "fwidth") {
        meta.uses_derivatives = true;
        return std::string(tok);
    }
    if (strip_precision && is_precision_qualifier(tok)) {
        return {};
    }
    if (tok == "attribute" && stage == ShaderStage::Vertex) {
        return "in";
    }
    if (tok == "varying") {
        return (stage == ShaderStage::Vertex) ? "out" : "in";
    }
    if (tok == "texture2D") return "texture";
    if (tok == "texture2DProj") return "textureProj";
    if (tok == "texture2DLod") return "textureLod";
    if (tok == "texture2DProjLod") return "textureProjLod";
    if (tok == "textureCube") return "texture";
    if (tok == "textureCubeLod") return "textureLod";
    if (tok == "shadow2D") return "texture";
    if (tok == "shadow2DProj") return "textureProj";
    if (tok == "gl_FragColor") {
        meta.uses_frag_color = true;
        return "_gm_FragColor";
    }
    if (tok == "gl_FragData") {
        meta.uses_frag_data = true;
        return "_gm_FragData";
    }
    if (is_reserved_in_glsl3(tok)) {
        return std::string("_gm_kw_") + std::string(tok);
    }
    return std::string(tok);
}

// Rewrites identifiers inside a preprocessor #define value (skipping directive name & macro name).
std::string rewrite_define_line(
    std::string_view line,
    ShaderStage stage,
    bool strip_precision,
    TranslatedShader& meta) {
    std::string out;
    out.reserve(line.size() + 16u);
    std::size_t i = 0;
    const std::size_t n = line.size();

    // Copy leading whitespace, '#', whitespace, 'define', whitespace, macro name (and optional param list)
    while (i < n && (line[i] == ' ' || line[i] == '\t')) out.push_back(line[i++]);
    if (i < n && line[i] == '#') out.push_back(line[i++]);
    while (i < n && (line[i] == ' ' || line[i] == '\t')) out.push_back(line[i++]);
    while (i < n && is_ident_char(line[i])) out.push_back(line[i++]); // define
    while (i < n && (line[i] == ' ' || line[i] == '\t')) out.push_back(line[i++]);
    while (i < n && is_ident_char(line[i])) out.push_back(line[i++]); // macro name
    if (i < n && line[i] == '(') {
        while (i < n && line[i] != ')') out.push_back(line[i++]);
        if (i < n) out.push_back(line[i++]);
    }

    bool after_dot = false;
    while (i < n) {
        // Line comment inside macro
        if (line[i] == '/' && i + 1u < n && line[i + 1u] == '/') {
            out.append(line.substr(i));
            break;
        }
        if (line[i] == '/' && i + 1u < n && line[i + 1u] == '*') {
            const std::size_t start = i;
            i += 2u;
            while (i + 1u < n && !(line[i] == '*' && line[i + 1u] == '/')) ++i;
            if (i + 1u < n) i += 2u;
            out.append(line.substr(start, i - start));
            continue;
        }
        if (is_ident_start(line[i])) {
            const std::size_t start = i;
            while (i < n && is_ident_char(line[i])) ++i;
            const std::string_view tok = line.substr(start, i - start);
            out.append(rewrite_identifier(tok, stage, strip_precision, after_dot, meta));
            after_dot = false;
            continue;
        }
        if (line[i] == '.') {
            after_dot = true;
            out.push_back(line[i++]);
            continue;
        }
        if (line[i] != ' ' && line[i] != '\t') {
            after_dot = false;
        }
        out.push_back(line[i++]);
    }
    return out;
}

bool contains_derivative_call(std::string_view src) noexcept {
    const std::size_t n = src.size();
    std::size_t i = 0;
    while (i < n) {
        if (src[i] == '/' && i + 1u < n && src[i + 1u] == '/') {
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        if (src[i] == '/' && i + 1u < n && src[i + 1u] == '*') {
            i += 2u;
            while (i + 1u < n && !(src[i] == '*' && src[i + 1u] == '/')) ++i;
            if (i + 1u < n) i += 2u;
            continue;
        }
        if (is_ident_start(src[i])) {
            const std::size_t s = i;
            while (i < n && is_ident_char(src[i])) ++i;
            const std::string_view tok = src.substr(s, i - s);
            if (tok == "fwidth" || tok == "dFdx" || tok == "dFdy") {
                return true;
            }
            continue;
        }
        ++i;
    }
    return false;
}

} // namespace

TranslatedShader translate_gles100_shader(
    std::string_view gles100_source,
    ShaderStage stage,
    GlslTarget target) {
    TranslatedShader result{};
    const std::string norm = normalize_newlines(gles100_source);

    if (target == GlslTarget::WebGL2_ES100) {
        result.uses_derivatives = contains_derivative_call(norm);
        std::string out;
        out.reserve(norm.size() + 128u);
        if (stage == ShaderStage::Fragment && result.uses_derivatives &&
            norm.find("GL_OES_standard_derivatives") == std::string::npos) {
            out += "#extension GL_OES_standard_derivatives : enable\n";
        }
        out += norm;
        result.source = std::move(out);
        return result;
    }

    const bool is_desktop = (target == GlslTarget::Desktop330Core);
    const bool strip_precision = is_desktop;

    std::string body;
    body.reserve(norm.size() + 256u);

    const std::size_t n = norm.size();
    std::size_t i = 0;
    bool at_line_start = true;
    bool after_dot = false;

    while (i < n) {
        const char c = norm[i];

        // Single-line comment
        if (c == '/' && i + 1u < n && norm[i + 1u] == '/') {
            const std::size_t start = i;
            while (i < n && norm[i] != '\n') ++i;
            body.append(norm.data() + start, i - start);
            continue;
        }

        // Multi-line comment
        if (c == '/' && i + 1u < n && norm[i + 1u] == '*') {
            const std::size_t start = i;
            i += 2u;
            while (i + 1u < n && !(norm[i] == '*' && norm[i + 1u] == '/')) ++i;
            if (i + 1u < n) i += 2u;
            body.append(norm.data() + start, i - start);
            continue;
        }

        // Preprocessor line
        if (at_line_start && c == '#') {
            const std::size_t line_start = i;
            // Handle backslash line continuations
            while (i < n) {
                if (norm[i] == '\\' && i + 1u < n && norm[i + 1u] == '\n') {
                    i += 2u;
                    continue;
                }
                if (norm[i] == '\n') break;
                ++i;
            }
            const std::string_view directive_line(norm.data() + line_start, i - line_start);

            // Inspect directive keyword
            std::size_t p = 1u;
            while (p < directive_line.size() && (directive_line[p] == ' ' || directive_line[p] == '\t')) ++p;
            const std::size_t kw_start = p;
            while (p < directive_line.size() && is_ident_char(directive_line[p])) ++p;
            const std::string_view kw = directive_line.substr(kw_start, p - kw_start);

            if (kw == "version") {
                // Skip existing #version; we prepend our own target #version header.
            } else if (kw == "extension") {
                // Strip GL_OES_* extensions (core in GLSL 330 / 300 es).
                if (directive_line.find("GL_OES_") == std::string_view::npos &&
                    directive_line.find("GL_EXT_shader_texture_lod") == std::string_view::npos) {
                    body.append(directive_line);
                }
            } else if (kw == "define") {
                body.append(rewrite_define_line(directive_line, stage, strip_precision, result));
            } else {
                body.append(directive_line);
            }

            if (i < n && norm[i] == '\n') {
                body.push_back('\n');
                ++i;
            }
            at_line_start = true;
            after_dot = false;
            continue;
        }

        if (c == '\n') {
            body.push_back('\n');
            ++i;
            at_line_start = true;
            after_dot = false;
            continue;
        }

        if (c == ' ' || c == '\t') {
            body.push_back(c);
            ++i;
            continue;
        }

        at_line_start = false;

        if (is_ident_start(c)) {
            const std::size_t start = i;
            while (i < n && is_ident_char(norm[i])) ++i;
            const std::string_view tok(norm.data() + start, i - start);

            // Handle `precision <qual> <type>;` statements
            if (!after_dot && tok == "precision") {
                const std::size_t stmt_start = start;
                while (i < n && norm[i] != ';' && norm[i] != '\n') ++i;
                if (i < n && norm[i] == ';') ++i;
                const std::string_view stmt(norm.data() + stmt_start, i - stmt_start);
                if (!strip_precision) {
                    body.append(stmt);
                }
                after_dot = false;
                continue;
            }

            const std::string rep = rewrite_identifier(tok, stage, strip_precision, after_dot, result);
            body.append(rep);
            after_dot = false;
            continue;
        }

        if (c == '.') {
            after_dot = true;
            body.push_back(c);
            ++i;
            continue;
        }

        after_dot = false;
        body.push_back(c);
        ++i;
    }

    std::string final_src;
    final_src.reserve(body.size() + 256u);
    if (is_desktop) {
        final_src += "#version 330 core\n";
    } else {
        final_src += "#version 300 es\n";
        if (stage == ShaderStage::Fragment) {
            final_src += "precision highp float;\n";
        }
    }
    if (stage == ShaderStage::Fragment) {
        if (result.uses_frag_data) {
            final_src += "out vec4 _gm_FragData[4];\n";
        } else if (result.uses_frag_color) {
            final_src += "layout(location = 0) out vec4 _gm_FragColor;\n";
        }
    }
    final_src += body;
    result.source = std::move(final_src);
    return result;
}

} // namespace gms
