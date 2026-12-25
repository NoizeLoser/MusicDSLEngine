#pragma once
#include "mdsl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

    typedef struct MdslVstHost* MdslVstHostHandle;

    // Коллбэк разрешения пути: вызывается, если плагин не найден по базовому пути.
    // Редактор может записать полный путь к .vst3 в out_resolved_path (размером out_buffer_size)
    // и вернуть 1 (нашёл) или 0 (не нашёл / отменено).
    typedef int32_t(*MdslVstResolveFn)(
        void* user_data,
        const char* requested_name,
        char* out_resolved_path,
        size_t out_buffer_size
        );

    // Создаёт хост VST3. plugins_base_dir — базовая папка с плагинами (например, "D:/.../plugins").
    MDSL_API MdslVstHostHandle mdsl_vst_create_host(const char* plugins_base_dir);

    // Меняет базовую папку плагинов на лету.
    MDSL_API void mdsl_vst_set_base_dir(MdslVstHostHandle host, const char* plugins_base_dir);

    // Устанавливает коллбэк редактора для ручного поиска/подстановки пути к плагину.
    MDSL_API void mdsl_vst_set_resolve_callback(MdslVstHostHandle host, MdslVstResolveFn fn, void* user_data);

    // Возвращает текст последней ошибки хоста VST3.
    MDSL_API const char* mdsl_vst_last_error(MdslVstHostHandle host);

    // Возвращает C-функцию рендера для передачи в mdsl_synth_set_vst_callback().
    MDSL_API MdslVstRenderFn mdsl_vst_get_render_callback(void);

    // Заранее загружает плагин в кэш (рекомендуется вызывать из главного потока UI).
    MDSL_API MdslStatus mdsl_vst_preload(MdslVstHostHandle host, const char* vst_name_or_path);

    // Освобождает хост и выгружает все плагины.
    MDSL_API void mdsl_vst_destroy_host(MdslVstHostHandle host);

#ifdef __cplusplus
}
#endif
