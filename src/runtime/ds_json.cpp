#include "runtime/ds_manager.h"

#include <yyjson.h>

#include <charconv>
#include <cstdlib>

namespace gms {

namespace {

void append_quoted(std::string& out, std::string_view text) {
    constexpr char hex[] = "0123456789abcdef";
    out += '"';
    for (const char byte : text) {
        const auto c = static_cast<unsigned char>(byte);
        if (c == 0) break; // json-c in WAD 16 reads NUL-terminated strings.
        switch (c) {
            case '"': case '\\': case '/':
                out += '\\';
                out += static_cast<char>(c);
                break;
            case '\b': out += "\\b"; break;
            case '\t': out += "\\t"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            default:
                if (c < 32) {
                    out += "\\u00";
                    out += hex[c >> 4];
                    out += hex[c & 15];
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

// Reproduce the json-c text used by the native runner, including its spaces
// inside empty containers. Games can hash the returned string byte for byte.
void append_native_json(std::string& out, yyjson_mut_val* val) {
    std::size_t i, count;
    yyjson_mut_val* child;
    if (yyjson_mut_is_obj(val)) {
        out += '{';
        yyjson_mut_val* key;
        yyjson_mut_obj_foreach(val, i, count, key, child) {
            out += i == 0 ? " " : ", ";
            append_quoted(out, {yyjson_mut_get_str(key), yyjson_mut_get_len(key)});
            out += ": ";
            append_native_json(out, child);
        }
        out += " }";
    } else if (yyjson_mut_is_arr(val)) {
        out += '[';
        yyjson_mut_arr_foreach(val, i, count, child) {
            out += i == 0 ? " " : ", ";
            append_native_json(out, child);
        }
        out += " ]";
    } else if (yyjson_mut_is_str(val)) {
        append_quoted(out, {yyjson_mut_get_str(val), yyjson_mut_get_len(val)});
    } else if (yyjson_mut_is_real(val)) {
        char buf[384]; // Fixed-point DBL_MAX fits with sign and six decimal places.
        const auto result = std::to_chars(buf, buf + sizeof(buf), yyjson_mut_get_real(val),
                                          std::chars_format::fixed, 6);
        out.append(buf, result.ptr);
    } else if (yyjson_mut_is_int(val)) {
        out += std::to_string(yyjson_mut_get_sint(val));
    } else if (yyjson_mut_is_bool(val)) {
        out += yyjson_mut_get_bool(val) ? "true" : "false";
    } else {
        out += "null";
    }
}

} // namespace

std::string DsManager::json_encode(std::int32_t map_id) const {
    if (!exists(map_id, DsType::Map)) return "{}";
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    if (doc == nullptr) return "{}";

    auto encode_val = [&](auto&& self, const RValue& v, DsNestedTag tag, int depth) -> yyjson_mut_val* {
        if (depth > 32) return yyjson_mut_null(doc);
        if (tag == DsNestedTag::Map) {
            const std::int32_t mid = static_cast<std::int32_t>(v.as_int64());
            const auto mit = maps_.find(mid);
            yyjson_mut_val* obj = yyjson_mut_obj(doc);
            if (mit != maps_.end()) {
                mit->second.for_each_entry([&](const RValue& k, const RValue& mv) {
                    const std::string ks = native_wad16_ && k.is_numeric()
                        ? std::to_string(k.as_int32()) : k.to_gml_string();
                    const auto tit = mit->second.tags.find(k);
                    const DsNestedTag ntag = (tit != mit->second.tags.end()) ? tit->second : DsNestedTag::None;
                    yyjson_mut_val* jv = self(self, mv, ntag, depth + 1);
                    yyjson_mut_obj_add(obj, yyjson_mut_strncpy(doc, ks.data(), ks.size()), jv);
                });
            }
            return obj;
        }
        if (tag == DsNestedTag::List) {
            const std::int32_t lid = static_cast<std::int32_t>(v.as_int64());
            const auto lit = lists_.find(lid);
            yyjson_mut_val* arr = yyjson_mut_arr(doc);
            if (lit != lists_.end()) {
                for (std::size_t i = 0; i < lit->second.items.size(); ++i) {
                    const DsNestedTag ntag = (i < lit->second.tags.size()) ? lit->second.tags[i] : DsNestedTag::None;
                    yyjson_mut_arr_append(arr, self(self, lit->second.items[i], ntag, depth + 1));
                }
            }
            return arr;
        }
        if (native_wad16_ && v.is_array() && v.v.arr != nullptr) {
            yyjson_mut_val* arr = yyjson_mut_arr(doc);
            for (const RValue& item : v.v.arr->elements) {
                yyjson_mut_arr_append(arr, self(self, item, DsNestedTag::None, depth + 1));
            }
            return arr;
        }
        if (native_wad16_ && (v.kind == ValueKind::Int32 || v.kind == ValueKind::Int64)) {
            return yyjson_mut_sint(doc, v.as_int32());
        }
        if (v.is_string()) {
            const std::string_view s = v.as_string_view();
            return yyjson_mut_strncpy(doc, s.data(), s.size());
        }
        if (v.kind == ValueKind::Bool) return yyjson_mut_bool(doc, v.as_bool());
        if (v.is_undefined()) return yyjson_mut_null(doc);
        return yyjson_mut_real(doc, v.as_real());
    };

    yyjson_mut_val* root = encode_val(encode_val, RValue::make_real(static_cast<double>(map_id)), DsNestedTag::Map, 0);
    yyjson_mut_doc_set_root(doc, root);
    if (native_wad16_) {
        std::string out;
        append_native_json(out, root);
        yyjson_mut_doc_free(doc);
        return out;
    }
    std::size_t len = 0;
    char* str = yyjson_mut_write(doc, 0, &len);
    std::string out = (str != nullptr) ? std::string(str, len) : "{}";
    if (str != nullptr) free(str);
    yyjson_mut_doc_free(doc);
    return out;
}

std::int32_t DsManager::json_decode(std::string_view json_text) {
    if (json_text.empty()) return -1;
    yyjson_doc* doc = yyjson_read(json_text.data(), json_text.size(), 0);
    if (doc == nullptr) return -1;
    yyjson_val* root = yyjson_doc_get_root(doc);
    if (root == nullptr) {
        yyjson_doc_free(doc);
        return -1;
    }

    auto decode_val = [&](auto&& self, yyjson_val* val, DsNestedTag& out_tag) -> RValue {
        out_tag = DsNestedTag::None;
        if (yyjson_is_obj(val)) {
            const std::int32_t mid = map_create();
            yyjson_obj_iter iter = yyjson_obj_iter_with(val);
            yyjson_val* k = nullptr;
            while ((k = yyjson_obj_iter_next(&iter)) != nullptr) {
                yyjson_val* v = yyjson_obj_iter_get_val(k);
                const char* ks = yyjson_get_str(k);
                const std::size_t klen = yyjson_get_len(k);
                const RValue rk = RValue::make_string(std::string(ks != nullptr ? ks : "", klen));
                DsNestedTag child_tag = DsNestedTag::None;
                RValue rv = self(self, v, child_tag);
                if (child_tag == DsNestedTag::Map) {
                    map_replace_map(mid, rk, static_cast<std::int32_t>(rv.as_int64()));
                } else if (child_tag == DsNestedTag::List) {
                    map_replace_list(mid, rk, static_cast<std::int32_t>(rv.as_int64()));
                } else {
                    map_set(mid, rk, rv);
                }
            }
            out_tag = DsNestedTag::Map;
            return RValue::make_real(static_cast<double>(mid));
        }
        if (yyjson_is_arr(val)) {
            const std::int32_t lid = list_create();
            yyjson_arr_iter iter = yyjson_arr_iter_with(val);
            yyjson_val* elem = nullptr;
            std::int32_t idx = 0;
            while ((elem = yyjson_arr_iter_next(&iter)) != nullptr) {
                DsNestedTag child_tag = DsNestedTag::None;
                RValue rv = self(self, elem, child_tag);
                list_add(lid, rv);
                if (child_tag == DsNestedTag::Map) list_mark_as_map(lid, idx);
                else if (child_tag == DsNestedTag::List) list_mark_as_list(lid, idx);
                ++idx;
            }
            out_tag = DsNestedTag::List;
            return RValue::make_real(static_cast<double>(lid));
        }
        if (yyjson_is_str(val)) {
            return RValue::make_string(std::string(yyjson_get_str(val), yyjson_get_len(val)));
        }
        if (yyjson_is_bool(val)) {
            return RValue::make_real(yyjson_get_bool(val) ? 1.0 : 0.0);
        }
        if (yyjson_is_num(val)) {
            return RValue::make_real(yyjson_get_num(val));
        }
        return RValue::make_undefined();
    };

    DsNestedTag root_tag = DsNestedTag::None;
    RValue res = decode_val(decode_val, root, root_tag);
    yyjson_doc_free(doc);

    if (root_tag == DsNestedTag::Map) {
        return static_cast<std::int32_t>(res.as_int64());
    }
    // Non-object top-level JSON (e.g. array) wraps under "default" key per GM manual
    const std::int32_t wrapper = map_create();
    const RValue def_k = RValue::make_string("default");
    if (root_tag == DsNestedTag::List) {
        map_replace_list(wrapper, def_k, static_cast<std::int32_t>(res.as_int64()));
    } else {
        map_set(wrapper, def_k, res);
    }
    return wrapper;
}

} // namespace gms
