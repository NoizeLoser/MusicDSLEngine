#pragma once
#include "mdsl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

    // Декомпилирует байты .mbin обратно в форматированный исходный код .mdsl.
    // Освобождать через mdsl_decompiler_free().
    MDSL_API MdslStatus mdsl_mbin_to_mdsl(
        const uint8_t* data,
        size_t size,
        char** out_mdsl
    );

    // Декомпилирует байты .mbin сразу в готовый MdslSongIR (для запуска звука).
    // Освобождать через mdsl_free_ir() из mdsl_parser.
    MDSL_API MdslSongIR* mdsl_mbin_to_ir(
        const uint8_t* data,
        size_t size
    );

    // Проверяет сигнатуру "MDSL" в начале буфера (1 = .mbin, 0 = нет).
    MDSL_API int32_t mdsl_is_mbin_buffer(const uint8_t* data, size_t size);

    MDSL_API void mdsl_decompiler_free(void* ptr);

#ifdef __cplusplus
}
#endif
