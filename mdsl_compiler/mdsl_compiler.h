#pragma once
#include "mdsl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

    // Компилирует MdslSongIR в сжатый бинарный буфер (.mbin) в памяти.
    // Освобождать через mdsl_compiler_free().
    MDSL_API MdslStatus mdsl_ir_to_mbin(
        const MdslSongIR* ir,
        uint8_t** out_data,
        size_t* out_size
    );

    MDSL_API void mdsl_compiler_free(void* ptr);

#ifdef __cplusplus
}
#endif
