#pragma once
#include "mdsl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

    // Кодирует стерео-буфер в WAV-формат прямо в оперативной памяти (без создания файлов).
    // bit_depth: 16 (PCM 16-bit), 24 (PCM 24-bit), 32 (IEEE Float 32-bit).
    // Память out_bytes нужно освободить через mdsl_export_free().
    MDSL_API MdslStatus mdsl_audio_to_wav_memory(
        const MdslAudioBuffer* buffer,
        int32_t bit_depth,
        uint8_t** out_bytes,
        size_t* out_size
    );

    // Удобная обёртка для сохранения WAV сразу на диск (если нужно).
    MDSL_API MdslStatus mdsl_audio_to_wav_file(
        const MdslAudioBuffer* buffer,
        int32_t bit_depth,
        const char* file_path
    );

    // Освобождает память, выделенную экспортёром.
    MDSL_API void mdsl_export_free(void* ptr);

#ifdef __cplusplus
}
#endif

