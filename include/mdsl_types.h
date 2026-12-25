#pragma once
#include <stdint.h>
#include <stddef.h>

#if defined(_WIN32) || defined(__CYGWIN__)
#define MDSL_API
#else
#define MDSL_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define MDSL_SAMPLE_RATE 44100
#define MDSL_FORMAT_VERSION 2

    typedef enum {
        MDSL_OK = 0,
        MDSL_ERR_SYNTAX = 1,
        MDSL_ERR_UNKNOWN_SYMBOL = 2,
        MDSL_ERR_RECURSION = 3,
        MDSL_ERR_INVALID_FORMAT = 4,
        MDSL_ERR_IO = 5,
        MDSL_ERR_AUDIO_ENGINE = 6
    } MdslErrorCode;

    typedef struct {
        int32_t code;          // 0 = OK, иначе MdslErrorCode
        const char* message;   // Текст ошибки в UTF-8
        int32_t line;          // Номер строки при ошибке (-1 если неприменимо)
    } MdslStatus;

    typedef enum {
        MDSL_INST_GM = 0,
        MDSL_INST_GM_DRUM = 1,
        MDSL_INST_VST = 2,
        MDSL_INST_AUDIO = 3
    } MdslInstrumentType;

    typedef struct {
        const char* id;
        MdslInstrumentType type;
        int32_t gm_program;    // 0..127 для MDSL_INST_GM
        const char* arg;       // Путь/алиас VST3, путь к аудиофайлу или "drum"
    } MdslInstrumentDef;

    typedef struct {
        const char* id;
        const char* raw_params; // Исходная строка параметров (для декомпилятора)
        float bass_db;          // 0.0 = выкл
        float treble_db;        // 0.0 = выкл
        float comp_amount;      // 0.0 = выкл
        float reverb_wet;       // 0.0 = выкл
        float norm_db;          // NaN = выкл
        int32_t limiter;        // 0 или 1
    } MdslBusDef;

    typedef struct {
        const char* name;
        const char* value;
    } MdslKeyValueDef;

    typedef struct {
        const char* name;
        const char* const* lines;
        size_t line_count;
    } MdslSceneDef;

    typedef struct {
        int32_t stream_index;  // Индекс пары (instrument, bus)
        int32_t midi_note;     // 0..127
        int32_t velocity;      // 1..127
        double start_sec;
        double end_sec;
    } MdslNoteEvent;

    typedef enum {
        MDSL_AUTO_VOL = 0,
        MDSL_AUTO_PAN = 1
    } MdslAutoParam;

    typedef struct {
        int32_t stream_index;
        MdslAutoParam param;
        double start_sec;
        double end_sec;
        float start_val;
        float end_val;
    } MdslAutoEvent;

    typedef struct {
        int32_t stream_index;
        const char* file_path;
        double source_offset_sec;
        double start_sec;
        double duration_sec;
    } MdslAudioSliceEvent;

    typedef struct {
        const char* inst_id;
        const char* bus_id;
    } MdslStreamDef;

    // Единая структура партитуры (результат работы mdsl_parser или mdsl_decompiler)
    typedef struct {
        MdslStatus status;
        double bpm;
        double total_duration_sec;

        // Готовый таймлайн для синтезатора
        const MdslInstrumentDef* instruments;
        size_t instrument_count;

        const MdslBusDef* buses;
        size_t bus_count;

        const MdslStreamDef* streams;
        size_t stream_count;

        const MdslNoteEvent* notes;
        size_t note_count;

        const MdslAutoEvent* automations;
        size_t automation_count;

        const MdslAudioSliceEvent* audio_slices;
        size_t audio_slice_count;

        // Исходная структура AST (для компилятора .mbin и декомпилятора .mdsl)
        const MdslKeyValueDef* aliases;
        size_t alias_count;

        const MdslSceneDef* scenes;
        size_t scene_count;

        const char* const* root_commands;
        size_t root_command_count;

        // Внутренний владелец памяти (не трогать вручную)
        void* _internal_owner;
    } MdslSongIR;

    // Буфер для оффлайн-рендера
    typedef struct {
        float* left;
        float* right;
        size_t num_samples;
        int32_t sample_rate;
    } MdslAudioBuffer;

    // Непрозрачные указатели для синтезатора и потокового рендера
    typedef struct MdslSynthEngine* MdslSynthHandle;
    typedef struct MdslRenderStream* MdslStreamHandle;

    // Коллбэк для подключения внешнего плагин-хоста (mdsl_vst.dll)
    typedef int32_t(*MdslVstRenderFn)(
        void* user_data,
        const char* vst_path,
        const MdslNoteEvent* notes,
        size_t note_count,
        double start_sec,
        size_t num_frames,
        int32_t sample_rate,
        float* out_left,
        float* out_right
        );

#ifdef __cplusplus
}
#endif
