#include "mdsl_export.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace {

    inline void push_u16(std::vector<uint8_t>& out, uint16_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }

    inline void push_u32(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    }

    inline float clamp_sample(float s) {
        if (std::isnan(s)) return 0.0f;
        return std::clamp(s, -1.0f, 1.0f);
    }

} // namespace

extern "C" {

    MDSL_API MdslStatus mdsl_audio_to_wav_memory(
        const MdslAudioBuffer* buffer,
        int32_t bit_depth,
        uint8_t** out_bytes,
        size_t* out_size
    ) {
        if (!buffer || !buffer->left || !buffer->right || !out_bytes || !out_size) {
            return { MDSL_ERR_INVALID_FORMAT, "Null pointer in mdsl_audio_to_wav_memory", -1 };
        }
        if (bit_depth != 16 && bit_depth != 24 && bit_depth != 32) {
            return { MDSL_ERR_INVALID_FORMAT, "Unsupported bit_depth (expected 16, 24, or 32)", -1 };
        }

        const uint16_t num_channels = 2;
        const uint32_t sample_rate = static_cast<uint32_t>(buffer->sample_rate > 0 ? buffer->sample_rate : MDSL_SAMPLE_RATE);
        const uint16_t bytes_per_sample = static_cast<uint16_t>(bit_depth / 8);
        const uint16_t block_align = num_channels * bytes_per_sample;
        const uint32_t byte_rate = sample_rate * block_align;
        const uint32_t data_bytes = static_cast<uint32_t>(buffer->num_samples * block_align);
        const uint16_t audio_format = (bit_depth == 32) ? 3 : 1; // 1 = PCM, 3 = IEEE Float

        std::vector<uint8_t> wav;
        wav.reserve(44 + data_bytes);

        // RIFF header
        wav.insert(wav.end(), { 'R', 'I', 'F', 'F' });
        push_u32(wav, 36 + data_bytes);
        wav.insert(wav.end(), { 'W', 'A', 'V', 'E' });

        // fmt chunk
        wav.insert(wav.end(), { 'f', 'm', 't', ' ' });
        push_u32(wav, 16);
        push_u16(wav, audio_format);
        push_u16(wav, num_channels);
        push_u32(wav, sample_rate);
        push_u32(wav, byte_rate);
        push_u16(wav, block_align);
        push_u16(wav, static_cast<uint16_t>(bit_depth));

        // data chunk
        wav.insert(wav.end(), { 'd', 'a', 't', 'a' });
        push_u32(wav, data_bytes);

        for (size_t i = 0; i < buffer->num_samples; ++i) {
            float ch[2] = { clamp_sample(buffer->left[i]), clamp_sample(buffer->right[i]) };
            for (int c = 0; c < 2; ++c) {
                if (bit_depth == 16) {
                    int16_t v = static_cast<int16_t>(std::lrintf(ch[c] * 32767.0f));
                    push_u16(wav, static_cast<uint16_t>(v));
                }
                else if (bit_depth == 24) {
                    int32_t v = static_cast<int32_t>(std::lrintf(ch[c] * 8388607.0f));
                    wav.push_back(static_cast<uint8_t>(v & 0xFF));
                    wav.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
                    wav.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
                }
                else {
                    uint32_t bits = 0;
                    std::memcpy(&bits, &ch[c], sizeof(bits));
                    push_u32(wav, bits);
                }
            }
        }

        uint8_t* mem = new uint8_t[wav.size()];
        std::memcpy(mem, wav.data(), wav.size());
        *out_bytes = mem;
        *out_size = wav.size();
        return { MDSL_OK, "", -1 };
    }

    MDSL_API MdslStatus mdsl_audio_to_wav_file(
        const MdslAudioBuffer* buffer,
        int32_t bit_depth,
        const char* file_path
    ) {
        if (!file_path) return { MDSL_ERR_IO, "Null file_path", -1 };
        uint8_t* bytes = nullptr;
        size_t size = 0;
        MdslStatus st = mdsl_audio_to_wav_memory(buffer, bit_depth, &bytes, &size);
        if (st.code != MDSL_OK) return st;

        std::ofstream out(file_path, std::ios::binary);
        if (!out) {
            mdsl_export_free(bytes);
            return { MDSL_ERR_IO, "Failed to open output file for writing", -1 };
        }
        out.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(size));
        mdsl_export_free(bytes);
        return { MDSL_OK, "", -1 };
    }

    MDSL_API void mdsl_export_free(void* ptr) {
        delete[] static_cast<uint8_t*>(ptr);
    }

} // extern "C"

