#include "wad/chunk_vm.h"

#include "core/binary_reader.h"
#include "core/log.h"

namespace gms {

Status parse_chunk_code(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("CODE"));
    if (chunk == nullptr || chunk->size < 4u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    const auto ptrs = read_pointer_list(reader);
    if (!ptrs) return ptrs.error();

    out.code_entries.clear();
    out.code_entries.reserve(ptrs.value().size());

    if (out.profile.bytecode_era == BytecodeEra::Legacy_8_14) {
        for (std::uint32_t ptr : ptrs.value()) {
            if (const Status s = reader.seek(ptr); !s) return s;

            const auto name_p = reader.read_u32();
            const auto length = reader.read_u32();
            if (!name_p || !length) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated WAD <=14 CODE entry");
            }
            const std::size_t bc_off = reader.tell();
            if (bc_off + static_cast<std::size_t>(length.value()) > chunk_end) {
                return Error::make(
                    ErrorCode::OutOfBounds,
                    log_format("CODE entry at 0x%x length %u exceeds CODE chunk", ptr, length.value()));
            }

            RawCodeEntry entry{};
            entry.name = out.resolve_string(name_p.value());
            entry.bytecode = ByteSpanRef{bc_off, length.value()};
            entry.blob_base_offset = bc_off;
            out.code_entries.push_back(std::move(entry));
        }
    } else {
        // Modern WAD 15-17 pooled bytecode layout
        for (std::uint32_t ptr : ptrs.value()) {
            if (const Status s = reader.seek(ptr); !s) return s;

            const auto name_p = reader.read_u32();
            const auto length = reader.read_u32();
            const auto locals_count = reader.read_u16();
            const auto args_and_flags = reader.read_u16();
            const std::size_t rel_field_pos = reader.tell();
            const auto rel_offset = reader.read_i32();
            const auto sub_offset = reader.read_u32();
            if (!name_p || !length || !locals_count || !args_and_flags || !rel_offset || !sub_offset) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated WAD 15+ CODE entry");
            }

            const std::int64_t blob_base_signed =
                static_cast<std::int64_t>(rel_field_pos) + static_cast<std::int64_t>(rel_offset.value());
            if (blob_base_signed < static_cast<std::int64_t>(chunk->payload_offset) ||
                blob_base_signed > static_cast<std::int64_t>(chunk_end)) {
                return Error::make(
                    ErrorCode::OutOfBounds,
                    log_format(
                        "CODE entry '%s' computed blob offset %lld out of CODE bounds",
                        out.resolve_string(name_p.value()).c_str(),
                        static_cast<long long>(blob_base_signed)));
            }

            const std::size_t blob_base = static_cast<std::size_t>(blob_base_signed);
            const std::size_t bc_start = blob_base + static_cast<std::size_t>(sub_offset.value());
            if (blob_base + static_cast<std::size_t>(length.value()) > chunk_end ||
                bc_start > blob_base + static_cast<std::size_t>(length.value())) {
                return Error::make(
                    ErrorCode::OutOfBounds,
                    log_format("CODE entry at 0x%x bytecode span exceeds CODE chunk", ptr));
            }

            RawCodeEntry entry{};
            entry.name = out.resolve_string(name_p.value());
            entry.locals_count = locals_count.value();
            entry.args_count = static_cast<std::uint16_t>(args_and_flags.value() & 0x1FFFu);
            entry.flags = static_cast<std::uint8_t>((args_and_flags.value() >> 13u) & 0x07u);
            entry.sub_offset = sub_offset.value();
            entry.blob_base_offset = blob_base;
            entry.bytecode = ByteSpanRef{
                bc_start,
                static_cast<std::size_t>(length.value()) - static_cast<std::size_t>(sub_offset.value()),
            };
            out.code_entries.push_back(std::move(entry));
        }
    }

    return Status::ok_result();
}

Status parse_chunk_vari(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("VARI"));
    if (chunk == nullptr || chunk->size == 0u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    out.variables.clear();

    if (out.profile.bytecode_era == BytecodeEra::Legacy_8_14) {
        const std::size_t count = chunk->size / 12u;
        out.variables.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto name_p = reader.read_u32();
            const auto occ = reader.read_u32();
            const auto first = reader.read_u32();
            if (!name_p || !occ || !first) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated WAD <=14 VARI entry");
            }
            RawVariableEntry ve{};
            ve.name = out.resolve_string(name_p.value());
            ve.occurrences = occ.value();
            ve.first_address = first.value();
            out.variables.push_back(std::move(ve));
        }
    } else {
        if (chunk->size < 12u) {
            return Error::make(ErrorCode::InvalidFormat, "WAD 15+ VARI chunk smaller than 12-byte header");
        }
        const auto c1 = reader.read_u32();
        const auto c2 = reader.read_u32();
        const auto max_loc = reader.read_u32();
        if (!c1 || !c2 || !max_loc) {
            return Error::make(ErrorCode::InvalidFormat, "Truncated VARI header");
        }
        out.vari_count1 = c1.value();
        out.vari_count2 = c2.value();
        out.vari_max_local_count = max_loc.value();

        const std::size_t rem = chunk_end - reader.tell();
        const std::size_t count = rem / 20u;
        out.variables.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto name_p = reader.read_u32();
            const auto inst_type = reader.read_i32();
            const auto var_id = reader.read_i32();
            const auto occ = reader.read_u32();
            const auto first = reader.read_u32();
            if (!name_p || !inst_type || !var_id || !occ || !first) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated WAD 15+ VARI entry");
            }
            RawVariableEntry ve{};
            ve.name = out.resolve_string(name_p.value());
            ve.instance_type = inst_type.value();
            ve.var_id = var_id.value();
            ve.occurrences = occ.value();
            ve.first_address = first.value();
            out.variables.push_back(std::move(ve));
        }
    }

    return Status::ok_result();
}

Status parse_chunk_func(const IffContainer& iff, GameData& out) {
    const ChunkSlice* chunk = iff.find_chunk(FourCC::from("FUNC"));
    if (chunk == nullptr || chunk->size == 0u) {
        return Status::ok_result();
    }

    const std::size_t chunk_end = chunk->payload_offset + chunk->size;
    BinaryReader reader(iff.raw());
    if (const Status s = reader.seek(chunk->payload_offset); !s) return s;

    out.functions.clear();
    out.code_locals.clear();

    if (out.profile.bytecode_era == BytecodeEra::Legacy_8_14) {
        const std::size_t count = chunk->size / 12u;
        out.functions.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto name_p = reader.read_u32();
            const auto occ = reader.read_u32();
            const auto first = reader.read_u32();
            if (!name_p || !occ || !first) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated WAD <=14 FUNC entry");
            }
            RawFunctionEntry fe{};
            fe.name = out.resolve_string(name_p.value());
            fe.occurrences = occ.value();
            fe.first_address = first.value();
            out.functions.push_back(std::move(fe));
        }
    } else {
        const auto func_count = reader.read_u32();
        if (!func_count) return func_count.error();
        if (reader.tell() + static_cast<std::size_t>(func_count.value()) * 12u > chunk_end) {
            return Error::make(ErrorCode::OutOfBounds, "FUNC function count exceeds FUNC chunk");
        }
        out.functions.reserve(func_count.value());
        for (std::uint32_t i = 0; i < func_count.value(); ++i) {
            const auto name_p = reader.read_u32();
            const auto occ = reader.read_u32();
            const auto first = reader.read_u32();
            if (!name_p || !occ || !first) {
                return Error::make(ErrorCode::InvalidFormat, "Truncated WAD 15+ FUNC entry");
            }
            RawFunctionEntry fe{};
            fe.name = out.resolve_string(name_p.value());
            fe.occurrences = occ.value();
            fe.first_address = first.value();
            out.functions.push_back(std::move(fe));
        }

        // Trailing CodeLocals table
        if (reader.tell() + 4u <= chunk_end) {
            const auto cl_count = reader.read_u32();
            if (cl_count && cl_count.value() > 0u) {
                out.code_locals.reserve(cl_count.value());
                for (std::uint32_t i = 0; i < cl_count.value() && reader.tell() + 8u <= chunk_end; ++i) {
                    const auto local_count = reader.read_u32();
                    const auto cname_p = reader.read_u32();
                    if (!local_count || !cname_p) {
                        return Error::make(ErrorCode::InvalidFormat, "Truncated FUNC CodeLocals entry");
                    }
                    RawCodeLocals cl{};
                    cl.code_name = out.resolve_string(cname_p.value());
                    if (reader.tell() + static_cast<std::size_t>(local_count.value()) * 8u > chunk_end) {
                        return Error::make(ErrorCode::OutOfBounds, "FUNC CodeLocals local count exceeds chunk");
                    }
                    cl.locals.reserve(local_count.value());
                    for (std::uint32_t j = 0; j < local_count.value(); ++j) {
                        const auto lidx = reader.read_u32();
                        const auto lname_p = reader.read_u32();
                        if (!lidx || !lname_p) {
                            return Error::make(ErrorCode::InvalidFormat, "Truncated FUNC local definition");
                        }
                        cl.locals.push_back(RawLocalVarDef{lidx.value(), out.resolve_string(lname_p.value())});
                    }
                    out.code_locals.push_back(std::move(cl));
                }
            }
        }
    }

    return Status::ok_result();
}

} // namespace gms
