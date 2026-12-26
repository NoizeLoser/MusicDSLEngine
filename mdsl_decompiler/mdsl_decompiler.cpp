#include "mdsl_decompiler.h"
#include "mdsl_parser.h"

#include <cstring>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

    std::vector<uint8_t> lz77_decompress(const uint8_t* src, size_t len) {
        if (len < 4) throw std::runtime_error("Corrupted compressed stream");
        uint32_t orig_len = static_cast<uint32_t>(src[0]) |
            (static_cast<uint32_t>(src[1]) << 8) |
            (static_cast<uint32_t>(src[2]) << 16) |
            (static_cast<uint32_t>(src[3]) << 24);

        std::vector<uint8_t> out;
        out.reserve(orig_len);
        size_t pos = 4;

        while (pos < len && out.size() < orig_len) {
            uint8_t flag = src[pos++];
            if ((flag & 0x80) == 0) {
                size_t count = flag;
                if (pos + count > len) throw std::runtime_error("Unexpected end of literal block");
                out.insert(out.end(), src + pos, src + pos + count);
                pos += count;
            }
            else {
                if (pos >= len) throw std::runtime_error("Unexpected end of match token");
                uint16_t token = (static_cast<uint16_t>(flag) << 8) | src[pos++];
                size_t match_len = ((token >> 12) & 0x07) + 3;
                size_t dist = token & 0x0FFF;
                if (dist == 0 || dist > out.size()) throw std::runtime_error("Invalid LZ77 back-reference");
                size_t start = out.size() - dist;
                for (size_t i = 0; i < match_len; ++i) {
                    out.push_back(out[start + i]);
                }
            }
        }
        return out;
    }

    class BinaryReader {
    public:
        const uint8_t* data;
        size_t size;
        size_t pos = 0;

        BinaryReader(const uint8_t* d, size_t s) : data(d), size(s) {}

        uint8_t read_u8() {
            if (pos + 1 > size) throw std::runtime_error("Unexpected EOF");
            return data[pos++];
        }
        uint32_t read_u32() {
            if (pos + 4 > size) throw std::runtime_error("Unexpected EOF");
            uint32_t v = static_cast<uint32_t>(data[pos]) |
                (static_cast<uint32_t>(data[pos + 1]) << 8) |
                (static_cast<uint32_t>(data[pos + 2]) << 16) |
                (static_cast<uint32_t>(data[pos + 3]) << 24);
            pos += 4;
            return v;
        }
        double read_f64() {
            if (pos + 8 > size) throw std::runtime_error("Unexpected EOF");
            uint64_t bits = 0;
            for (int i = 0; i < 8; ++i) bits |= (static_cast<uint64_t>(data[pos + i]) << (i * 8));
            pos += 8;
            double v = 0.0;
            std::memcpy(&v, &bits, sizeof(v));
            return v;
        }
        std::string read_str_raw() {
            uint32_t len = read_u32();
            if (pos + len > size) throw std::runtime_error("String exceeds buffer");
            std::string s(reinterpret_cast<const char*>(data + pos), len);
            pos += len;
            return s;
        }
    };

} // namespace
extern "C" {

    MDSL_API int32_t mdsl_is_mbin_buffer(const uint8_t* data, size_t size) {
        if (!data || size < 4) return 0;
        return (data[0] == 'M' && data[1] == 'D' && data[2] == 'S' && data[3] == 'L') ? 1 : 0;
    }

    MDSL_API MdslStatus mdsl_mbin_to_mdsl(
        const uint8_t* data,
        size_t size,
        char** out_code
    ) {
        if (!data || !out_code || size < 9) {
            return { MDSL_ERR_INVALID_FORMAT, "Invalid or too short .mbin buffer", -1 };
        }
        if (!mdsl_is_mbin_buffer(data, size)) {
            return { MDSL_ERR_INVALID_FORMAT, "Invalid file signature: expected MDSL header", -1 };
        }

        try {
            BinaryReader head(data + 4, size - 4);
            uint8_t version = head.read_u8();
            uint32_t comp_len = head.read_u32();

            if (version != 3) {
                return { MDSL_ERR_INVALID_FORMAT, "Unsupported .mbin format version (expected v3)", -1 };
            }
            if (9 + comp_len > size) {
                return { MDSL_ERR_INVALID_FORMAT, "Truncated compressed payload", -1 };
            }

            std::vector<uint8_t> raw = lz77_decompress(data + 9, comp_len);
            BinaryReader rd(raw.data(), raw.size());

            uint32_t pool_size = rd.read_u32();
            std::vector<std::string> pool;
            pool.reserve(pool_size);
            for (uint32_t i = 0; i < pool_size; ++i) {
                pool.push_back(rd.read_str_raw());
            }

            auto get_str = [&](uint32_t idx) -> const std::string& {
                if (idx >= pool.size()) throw std::runtime_error("String pool index out of range");
                return pool[idx];
                };

            double bpm = rd.read_f64();
            std::ostringstream out;
            out << "!" << bpm << "\n\n";

            uint32_t inst_count = rd.read_u32();
            if (inst_count > 0) {
                out << "# Instruments\n";
                for (uint32_t i = 0; i < inst_count; ++i) {
                    const auto& id = get_str(rd.read_u32());
                    const auto& type = get_str(rd.read_u32());
                    const auto& arg = get_str(rd.read_u32());
                    out << "@" << id << " = " << type << ":" << arg << "\n";
                }
                out << "\n";
            }

            uint32_t bus_count = rd.read_u32();
            if (bus_count > 0) {
                out << "# Buses and DSP\n";
                for (uint32_t i = 0; i < bus_count; ++i) {
                    const auto& id = get_str(rd.read_u32());
                    const auto& params = get_str(rd.read_u32());
                    out << "&" << id << " = " << params << "\n";
                }
                out << "\n";
            }

            uint32_t alias_count = rd.read_u32();
            if (alias_count > 0) {
                out << "# Note Aliases\n";
                for (uint32_t i = 0; i < alias_count; ++i) {
                    const auto& k = get_str(rd.read_u32());
                    const auto& v = get_str(rd.read_u32());
                    out << "$" << k << " = " << v << "\n";
                }
                out << "\n";
            }

            uint32_t scene_count = rd.read_u32();
            if (scene_count > 0) {
                out << "# Multi-track Scenes\n";
                for (uint32_t i = 0; i < scene_count; ++i) {
                    const auto& name = get_str(rd.read_u32());
                    uint32_t line_cnt = rd.read_u32();
                    out << "$" << name << " {\n";
                    for (uint32_t j = 0; j < line_cnt; ++j) {
                        out << "    " << get_str(rd.read_u32()) << "\n";
                    }
                    out << "}\n\n";
                }
            }

            uint32_t root_count = rd.read_u32();
            if (root_count > 0) {
                out << "# Main Arrangement\n";
                for (uint32_t i = 0; i < root_count; ++i) {
                    out << get_str(rd.read_u32()) << "\n";
                }
            }

            std::string text = out.str();
            char* cstr = new char[text.size() + 1];
            std::memcpy(cstr, text.c_str(), text.size() + 1);
            *out_code = cstr;
            return { MDSL_OK, "", -1 };
        }
        catch (const std::exception& e) {
            thread_local std::string err_msg;
            err_msg = std::string("Failed to decompress or decode .mbin data: ") + e.what();
            return { MDSL_ERR_INVALID_FORMAT, err_msg.c_str(), -1 };
        }

    }

    MDSL_API MdslSongIR* mdsl_mbin_to_ir(const uint8_t* data, size_t size) {
        char* code = nullptr;
        MdslStatus st = mdsl_mbin_to_mdsl(data, size, &code);
        if (st.code != MDSL_OK) {
            // Возвращаем IR со статусом ошибки через парсер пустой строки и подмену статуса
            MdslSongIR* err_ir = mdsl_parse_text("");
            err_ir->status = st;
            return err_ir;
        }
        MdslSongIR* ir = mdsl_parse_text(code);
        mdsl_decompiler_free(code);
        return ir;
    }

    MDSL_API void mdsl_decompiler_free(void* ptr) {
        delete[] static_cast<char*>(ptr);
    }

} // extern "C"
