#pragma once

#include "vm/rvalue.h"

#include <string_view>

struct yyjson_mut_doc;
struct yyjson_mut_val;

namespace gms {

class Vm;

RValue decode_json_string(Vm& vm, std::string_view value);
yyjson_mut_val* encode_json_value(Vm& vm, yyjson_mut_doc* doc, const RValue& value);

} // namespace gms
