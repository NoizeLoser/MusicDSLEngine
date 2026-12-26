#include "mdsl_compiler.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

    // Быстрый кроссплатформенный LZ77-компрессор без внешних зависимостей
    std::vector<uint8_t> lz77_compress(const uint8_t* src, size_t len) {
        std::vector<uint8_t> out;
        out.reserve(len + 16);

        // Записываем оригинальный размер (4 байта Little-Endian)
        uint32_t orig_len = static_cast<uint32_t>(len);
        out.push_back(orig_len & 0xFF);
        out.push_back((orig_len >> 8) & 0xFF);
        out.push_back((orig_len >> 16) & 0xFF);
        out.push_back((orig_len >> 24) & 0xFF);

        size_t pos = 0;
        std::vector<uint8_t> literals;

        auto flush_literals = [&]() {
            size_t idx = 0;
            while (idx < literals.size()) {
                size_t chunk = std::min<size_t>(127, literals.size() - idx);
                out.push_back(static_cast<uint8_t>(chunk)); // бит 7 = 0 -> литералы
                out.insert(out.end(), literals.begin() + idx, literals.begin() + idx + chunk);
                idx += chunk;
            }
            literals.clear();
            };

        while (pos < len) {
            size_t best_len = 0;
            size_t best_dist = 0;
            size_t max_dist = std::min<size_t>(pos, 4095);
            size_t max_len = std::min<size_t>(len - pos, 10);

            if (max_len >= 3) {
                for (size_t dist = 1; dist <= max_dist; ++dist) {
                    size_t match_len = 0;
                    while (match_len < max_len && src[pos - dist + match_len] == src[pos + match_len]) {
                        ++match_len;
                    }
                    if (match_len >= 3 && match_len > best_len) {
                        best_len = match_len;
                        best_dist = dist;
                        if (best_len == max_len) break;
                    }
                }
            }

            if (best_len >= 3) {
                flush_literals();
                uint16_t token = 0x8000 | (static_cast<uint16_t>(best_len - 3) << 12) | static_cast<uint16_t>(best_dist);
                out.push_back(static_cast<uint8_t>((token >> 8) & 0xFF));
                out.push_back(static_cast<uint8_t>(token & 0xFF));
                pos += best_len;
            }
            else {
                literals.push_back(src[pos]);
                ++pos;
            }
        }
        flush_literals();
        return out;
    }

    class BinaryWriter {
    public:
        std::vector<uint8_t> buf;

        void write_u8(uint8_t v) { buf.push_back(v); }
        void write_u32(uint32_t v) {
            buf.push_back(v & 0xFF);
            buf.push_back((v >> 8) & 0xFF);
            buf.push_back((v >> 16) & 0xFF);
            buf.push_back((v >> 24) & 0xFF);
        }
        void write_f64(double v) {
            uint64_t bits = 0;
            std::memcpy(&bits, &v, sizeof(bits));
            for (int i = 0; i < 8; ++i) buf.push_back((bits >> (i * 8)) & 0xFF);
        }
        void write_str_raw(std::string_view s) {
            write_u32(static_cast<uint32_t>(s.size()));
            buf.insert(buf.end(), s.begin(), s.end());
        }
    };

} // namespace
extern "C" {

    MDSL_API MdslStatus mdsl_ir_to_mbin (
        const MdslSongIR* ir,
        uint8_t** out_data,
        size_t* out_size
    ) {
        if (!ir || !out_data || !out_size) {
            return { MDSL_ERR_INVALID_FORMAT, "Null pointer passed to mdsl_ir_to_mbin ", -1 };
        }
        if (ir->status.code != MDSL_OK) {
            return { ir->status.code, "Cannot compile IR with parse errors", ir->status.line };
        }

        std::vector<std::string> pool;
        std::unordered_map<std::string, uint32_t> pool_map;

        auto intern = [&](const char* cstr) -> uint32_t {
            std::string s = cstr ? cstr : "";
            auto it = pool_map.find(s);
            if (it != pool_map.end()) return it->second;
            uint32_t idx = static_cast<uint32_t>(pool.size());
            pool.push_back(s);
            pool_map[s] = idx;
            return idx;
            };

        // Индексируем все строки в String Pool
        struct InstRec { uint32_t id, type, arg; };
        std::vector<InstRec> insts;
        for (size_t i = 0; i < ir->instrument_count; ++i) {
            const char* t_str = "gm";
            if (ir->instruments[i].type == MDSL_INST_VST) t_str = "vst";
            else if (ir->instruments[i].type == MDSL_INST_AUDIO) t_str = "audio";
            insts.push_back({ intern(ir->instruments[i].id), intern(t_str), intern(ir->instruments[i].arg) });
        }

        struct KvRec { uint32_t k, v; };
        std::vector<KvRec> buses, aliases;
        for (size_t i = 0; i < ir->bus_count; ++i) {
            buses.push_back({ intern(ir->buses[i].id), intern(ir->buses[i].raw_params) });
        }
        for (size_t i = 0; i < ir->alias_count; ++i) {
            aliases.push_back({ intern(ir->aliases[i].name), intern(ir->aliases[i].value) });
        }

        struct SceneRec { uint32_t name; std::vector<uint32_t> lines; };
        std::vector<SceneRec> scenes;
        for (size_t i = 0; i < ir->scene_count; ++i) {
            SceneRec sr{ intern(ir->scenes[i].name), {} };
            for (size_t j = 0; j < ir->scenes[i].line_count; ++j) {
                sr.lines.push_back(intern(ir->scenes[i].lines[j]));
            }
            scenes.push_back(std::move(sr));
        }

        std::vector<uint32_t> roots;
        for (size_t i = 0; i < ir->root_command_count; ++i) {
            roots.push_back(intern(ir->root_commands[i]));
        }

        // Упаковываем в сырой бинарный поток
        BinaryWriter payload;
        payload.write_u32(static_cast<uint32_t>(pool.size()));
        for (const auto& s : pool) payload.write_str_raw(s);

        payload.write_f64(ir->bpm);

        payload.write_u32(static_cast<uint32_t>(insts.size()));
        for (const auto& x : insts) { payload.write_u32(x.id); payload.write_u32(x.type); payload.write_u32(x.arg); }

        payload.write_u32(static_cast<uint32_t>(buses.size()));
        for (const auto& x : buses) { payload.write_u32(x.k); payload.write_u32(x.v); }

        payload.write_u32(static_cast<uint32_t>(aliases.size()));
        for (const auto& x : aliases) { payload.write_u32(x.k); payload.write_u32(x.v); }

        payload.write_u32(static_cast<uint32_t>(scenes.size()));
        for (const auto& sc : scenes) {
            payload.write_u32(sc.name);
            payload.write_u32(static_cast<uint32_t>(sc.lines.size()));
            for (uint32_t ln : sc.lines) payload.write_u32(ln);
        }

        payload.write_u32(static_cast<uint32_t>(roots.size()));
        for (uint32_t r : roots) payload.write_u32(r);

        // Сжимаем LZ77 и собираем итоговый контейнер MDSL v3
        std::vector<uint8_t> compressed = lz77_compress(payload.buf.data(), payload.buf.size());

        BinaryWriter final_bin;
        final_bin.buf.insert(final_bin.buf.end(), { 'M', 'D', 'S', 'L' });
        final_bin.write_u8(3); // Формат v3 (нативный бинарный String Pool + LZ77)
        final_bin.write_u32(static_cast<uint32_t>(compressed.size()));
        final_bin.buf.insert(final_bin.buf.end(), compressed.begin(), compressed.end());

        uint8_t* mem = new uint8_t[final_bin.buf.size()];
        std::memcpy(mem, final_bin.buf.data(), final_bin.buf.size());
        *out_data = mem;
        *out_size = final_bin.buf.size();

        return { MDSL_OK, "", -1 };
    }

    MDSL_API void mdsl_compiler_free(void* ptr) {
        delete[] static_cast<uint8_t*>(ptr);
    }

} // extern "C"
