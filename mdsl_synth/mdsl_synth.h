#pragma once
#include "mdsl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

    // Создаёт звуковой движок и загружает SoundFont (.sf2) с диска.
    MDSL_API MdslSynthHandle mdsl_synth_create(const char* sf2_path);

    // Создаёт звуковой движок и загружает SoundFont (.sf2) прямо из памяти (без файлов).
    MDSL_API MdslSynthHandle mdsl_synth_create_from_memory(const uint8_t* sf2_data, size_t sf2_size);

    // Освобождает звуковой движок.
    MDSL_API void mdsl_synth_destroy(MdslSynthHandle engine);

    // Подключает внешний плагин-хост (mdsl_vst.dll) через C-коллбэк.
    MDSL_API void mdsl_synth_set_vst_callback(MdslSynthHandle engine, MdslVstRenderFn fn, void* user_data);

    // Возвращает текст последней ошибки движка.
    MDSL_API const char* mdsl_synth_last_error(MdslSynthHandle engine);

    // --- Вариант А: Оффлайн-рендер всей партитуры в буфер в памяти ---
    MDSL_API MdslStatus mdsl_render_ir(
        MdslSynthHandle engine,
        const MdslSongIR* ir,
        MdslAudioBuffer* out_buffer
    );

    MDSL_API void mdsl_free_audio_buffer(MdslAudioBuffer* buffer);

    // --- Вариант Б: Потоковый рендер по чанкам (для реалтайма и WebAudio) ---
    MDSL_API MdslStreamHandle mdsl_stream_open(MdslSynthHandle engine, const MdslSongIR* ir);

    // Читает до max_frames сэмплов (раздельные каналы L и R). Возвращает число записанных сэмплов (0 = конец трека).
    MDSL_API size_t mdsl_stream_read(
        MdslStreamHandle stream,
        float* out_left,
        float* out_right,
        size_t max_frames
    );

    // Читает до max_frames сэмплов в чередующемся формате [L, R, L, R...] (удобно для звуковых карт и C#).
    MDSL_API size_t mdsl_stream_read_interleaved(
        MdslStreamHandle stream,
        float* out_interleaved,
        size_t max_frames
    );

    // Перемотка потока на указанную секунду.
    MDSL_API void mdsl_stream_seek(MdslStreamHandle stream, double time_sec);

    // Закрывает поток и освобождает память.
    MDSL_API void mdsl_stream_close(MdslStreamHandle stream);

#ifdef __cplusplus
}
#endif
