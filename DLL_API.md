# Справочник C ABI (`DLL_API.md`)

Все библиотеки экспортируют функции в стандарте **C ABI (`extern "C"`)**, что позволяет вызывать их напрямую из **C# (`[DllImport]`)**, **Python (`ctypes`)**, **C/C++**, **Rust** или **WebAssembly**.

## Общие правила работы с памятью
* **Владение памятью:** любая память, выделенная внутри DLL (структуры `MdslSongIR`, массивы байтов `.mbin`, строки `.mdsl`, буферы аудио), **должна освобождаться исключительно функцией `mdsl_*_free(...)` из той же самой DLL**.
* **Кодировка строк:** все строки (`const char*`) передаются и возвращаются в кодировке **UTF-8**.
* **Частота дискретизации:** фиксированная `MDSL_SAMPLE_RATE = 44100` Гц, формат сэмплов — `float` (`-1.0f .. +1.0f`).
* **Проверка ошибок:** большинство функций возвращают структуру `MdslStatus`:
  * `code == 0` (`MDSL_OK`) — операция выполнена успешно.
  * `code != 0` — код ошибки (`1` = синтаксис, `2` = неизвестный символ, `3` = рекурсия, `4` = неверный формат, `5` = ошибка ввода-вывода, `6` = ошибка аудиодвижка). Поле `message` содержит описание ошибки, `line` — номер строки (или `-1`).

---

## 1. `mdsl_parser.dll` (`mdsl_parser.h`)

Разбирает исходный код MusicDSL и строит промежуточное представление (`MdslSongIR`).

* **`MdslSongIR* mdsl_parse_text(const char* source_code)`**
  Компилирует текст песни в структуру `MdslSongIR`. Всегда проверяйте `ir->status.code` после вызова.
* **`void mdsl_free_ir(MdslSongIR* ir)`**
  Освобождает структуру `MdslSongIR` и весь внутренний пул строк и событий.

---

## 2. `mdsl_compiler.dll` (`mdsl_compiler.h`)

Сжимает партитуру в бинарный контейнер `.mbin` (формат v3: пул уникальных строк + сжатие LZ77) полностью в оперативной памяти.

* **`MdslStatus mdsl_ir_to_mbin(const MdslSongIR* ir, uint8_t** out_data, size_t* out_size)`**
  Упаковывает `ir` в массив байтов. При успехе записывает указатель в `out_data` и размер в байтах в `out_size`.
* **`void mdsl_compiler_free(void* ptr)`**
  Освобождает буфер `out_data`.

---

## 3. `mdsl_decompiler.dll` (`mdsl_decompiler.h`)

Распаковывает бинарные данные `.mbin` из памяти обратно в исходный текст или сразу в `MdslSongIR`.

* **`int32_t mdsl_is_mbin_buffer(const uint8_t* data, size_t size)`**
  Возвращает `1`, если буфер начинается с сигнатуры `"MDSL"`, иначе `0`.
* **`MdslStatus mdsl_mbin_to_mdsl(const uint8_t* data, size_t size, char** out_mdsl)`**
  Декомпилирует байты `.mbin` в форматированный исходный код `.mdsl` (UTF-8 строка в `out_mdsl`).
* **`MdslSongIR* mdsl_mbin_to_ir(const uint8_t* data, size_t size)`**
  Декомпилирует байты `.mbin` и сразу возвращает готовый `MdslSongIR*` для запуска воспроизведения. Освобождается через `mdsl_free_ir()` из `mdsl_parser`.
* **`void mdsl_decompiler_free(void* ptr)`**
  Освобождает строку `out_mdsl`.

## 4. `mdsl_synth.dll` (`mdsl_synth.h`)

Главный звуковой движок с многопоточным рендером, DSP-шинами и потоковым выводом.

### Управление движком
* **`MdslSynthHandle mdsl_synth_create(const char* sf2_path)`**
  Создаёт движок и загружает SoundFont-банк `.sf2` в оперативную память (файл читается с диска 1 раз).
* **`MdslSynthHandle mdsl_synth_create_from_memory(const uint8_t* sf2_data, size_t sf2_size)`**
  Создаёт движок из `.sf2` банка, уже находящегося в оперативной памяти.
* **`void mdsl_synth_set_vst_callback(MdslSynthHandle engine, MdslVstRenderFn fn, void* user_data)`**
  Подключает внешний VST3-хост (`mdsl_vst.dll`) к звуковому движку.
* **`const char* mdsl_synth_last_error(MdslSynthHandle engine)`**
  Возвращает текст последней ошибки движка.
* **`void mdsl_synth_destroy(MdslSynthHandle engine)`**
  Уничтожает движок и освобождает память `.sf2`.

### Режим А: Оффлайн-рендер всей композиции в память
* **`MdslStatus mdsl_render_ir(MdslSynthHandle engine, const MdslSongIR* ir, MdslAudioBuffer* out_buffer)`**
  Рендерит весь трек в стерео-буфер `out_buffer` (`left`, `right`, `num_samples`, `sample_rate`).
* **`void mdsl_free_audio_buffer(MdslAudioBuffer* buffer)`**
  Освобождает каналы `left` и `right` буфера `MdslAudioBuffer`.

### Режим Б: Потоковый рендер в реальном времени (для IDE-плеера)
* **`MdslStreamHandle mdsl_stream_open(MdslSynthHandle engine, const MdslSongIR* ir)`**
  Открывает аудиопоток для пошагового чтения сэмплов.
* **`size_t mdsl_stream_read(MdslStreamHandle stream, float* out_left, float* out_right, size_t max_frames)`**
  Генерирует очередные `max_frames` сэмплов в раздельные массивы `out_left` и `out_right`. Возвращает число записанных сэмплов (`0` = трек завершён).
* **`size_t mdsl_stream_read_interleaved(MdslStreamHandle stream, float* out_interleaved, size_t max_frames)`**
  То же самое, но записывает сэмплы в чередующемся формате `[L0, R0, L1, R1, ...]` (удобно для звуковых карт и NAudio).
* **`void mdsl_stream_seek(MdslStreamHandle stream, double time_sec)`**
  Мгновенно перематывает поток на указанную секунду.
* **`void mdsl_stream_close(MdslStreamHandle stream)`**
  Закрывает поток и освобождает ресурсы.

---

## 5. `mdsl_export.dll` (`mdsl_export.h`)

* **`MdslStatus mdsl_audio_to_wav_memory(const MdslAudioBuffer* buffer, int32_t bit_depth, uint8_t** out_bytes, size_t* out_size)`**
  Кодирует `MdslAudioBuffer` в WAV-контейнер прямо в оперативной памяти (`bit_depth`: `16`, `24` или `32` IEEE Float).
* **`MdslStatus mdsl_audio_to_wav_file(const MdslAudioBuffer* buffer, int32_t bit_depth, const char* file_path)`**
  Сохраняет WAV сразу в файл на диске.
* **`void mdsl_export_free(void* ptr)`**
  Освобождает массив `out_bytes`.

---

## 6. `mdsl_vst.dll` (`mdsl_vst.h`)

Изолированный хост 64-битных плагинов стандарта VST3.

* **`MdslVstHostHandle mdsl_vst_create_host(const char* plugins_base_dir)`**
  Создаёт хост VST3 и задаёт базовую папку для поиска плагинов.
* **`void mdsl_vst_set_base_dir(MdslVstHostHandle host, const char* plugins_base_dir)`**
  Обновляет базовую папку плагинов.
* **`void mdsl_vst_set_resolve_callback(MdslVstHostHandle host, MdslVstResolveFn fn, void* user_data)`**
  Регистрирует коллбэк редактора: если плагин не найден в `plugins_base_dir`, хост вызывает `fn`, позволяя IDE подставить путь к `.vst3` из настроек или через диалог выбора файла.
* **`MdslVstRenderFn mdsl_vst_get_render_callback(void)`**
  Возвращает указатель на функцию рендера для передачи в `mdsl_synth_set_vst_callback`.
* **`MdslStatus mdsl_vst_preload(MdslVstHostHandle host, const char* vst_name_or_path)`**
  Предзагружает плагин в кэш.
* **`const char* mdsl_vst_last_error(MdslVstHostHandle host)`**
  Возвращает текст последней ошибки загрузки или обработки плагина.
* **`void mdsl_vst_destroy_host(MdslVstHostHandle host)`**
  Выгружает все плагины и освобождает хост.
