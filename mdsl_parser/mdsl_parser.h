#pragma once
#include "mdsl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

	// Разбирает текст MusicDSL и возвращает готовую структуру MdslSongIR.
	MDSL_API MdslSongIR* mdsl_parse_text(const char* source_code);

	// Освобождает память, выделенную под MdslSongIR.
	MDSL_API void mdsl_free_ir(MdslSongIR* ir);

#ifdef __cplusplus
}
#endif
