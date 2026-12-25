# MusicDSL Engine

Кроссплатформенный высокопроизводительный C/C++ движок для декларативного программирования музыки на языке **MusicDSL** (`.mdsl` / `.mbin`).

Проект построен по модульной архитектуре: ядро разделено на **6 независимых динамических библиотек** (`.dll` на Windows, `.so` на Linux) с чистым C ABI (`extern "C"`). Все операции (парсинг, компиляция, синтез, DSP-обработка, экспорт в WAV) работают напрямую в оперативной памяти без создания временных файлов на диске.

---

## Архитектура модулей

| Модуль | Назначение | Зависимости |
| :--- | :--- | :--- |
| **`mdsl_parser`** | Лексический и синтаксический анализатор `.mdsl`. Разворачивает циклы, рекурсивные алиасы и вложенные сцены в плоский таймлайн (`MdslSongIR`). | Только стандартная библиотека C++17 |
| **`mdsl_compiler`** | Упаковывает `MdslSongIR` в компактный бинарный формат `.mbin` v3 (String Pool + сжатие LZ77) в памяти. | Только стандартная библиотека C++17 |
| **`mdsl_decompiler`** | Распаковывает байты `.mbin` обратно в форматированный исходный код `.mdsl` или напрямую в `MdslSongIR`. | `mdsl_parser` |
| **`mdsl_synth`** | Многопоточный аудиодвижок: синтез GM через FluidSynth (`.sf2` с диска или из RAM), нарезка аудиофайлов (`wav`/`mp3`/`flac`/`ogg`), кривые автоматизации, DSP-шины и потоковый вывод чанками. | `libfluidsynth`, `libsndfile` (опционально) |
| **`mdsl_export`** | Кодирует стерео-аудио в формат WAV (16/24/32-bit IEEE Float) прямо в оперативной памяти или на диск. | Только стандартная библиотека C++17 |
| **`mdsl_vst`** | Изолированный хост 64-битных VST3-плагинов (Windows / Linux) с поддержкой базовой папки плагинов и коллбэка разрешения путей. | Системный загрузчик (`LoadLibrary` / `dlopen`) |

---

## Структура репозитория

```text
MusicDSLEngine/
├── CMakeLists.txt            # Единый сценарий сборки для Windows, Linux и WASM
├── CMakeSettings.json        # Профили сборки для Visual Studio 2022
├── include/
│   └── mdsl_types.h          # Общие C-структуры данных для всех модулей
├── mdsl_parser/              # Модуль парсера
├── mdsl_compiler/            # Модуль компилятора (.mbin)
├── mdsl_decompiler/          # Модуль декомпилятора (.mbin)
├── mdsl_synth/               # Звуковой движок и DSP
├── mdsl_export/              # Экспорт в WAV
├── mdsl_vst/                 # Хост VST3-плагинов
└── third_party/
    └── fluidsynth/           # Заголовки, .lib и .dll FluidSynth (для Windows)
```

---

## Сборка проекта

### Windows (Visual Studio 2022 + CMake)
1. Откройте папку `MusicDSLEngine` в Visual Studio 2022 (**Файл → Открыть → Папка**).
2. Выберите конфигурацию **`x64-Release`** на верхней панели.
3. Нажмите **Сборка → Собрать все** (`Ctrl + Shift + B`).
4. Готовые библиотеки (`.dll`) и зависимости появятся в `out/build/x64-Release/bin/`.

### Linux (GCC / Clang + CMake)
1. Установите зависимости:
   ```bash
   sudo apt update && sudo apt install -y build-essential cmake libfluidsynth-dev libsndfile1-dev
   ```
2. Соберите библиотеки:
   ```bash
   mkdir -p build && cd build
   cmake -DCMAKE_BUILD_TYPE=Release ..
   cmake --build . -j\$(nproc)
   ```
3. Готовые библиотеки (`libmdsl_*.so`) появятся в `build/bin/`.
