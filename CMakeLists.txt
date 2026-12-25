cmake_minimum_required(VERSION 3.16)
project(MusicDSLEngine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

include_directories(${CMAKE_SOURCE_DIR}/include)

# 1. Парсер
add_library(mdsl_parser SHARED mdsl_parser/mdsl_parser.cpp)
target_include_directories(mdsl_parser PUBLIC mdsl_parser)

# 2. Компилятор (.mbin)
add_library(mdsl_compiler SHARED mdsl_compiler/mdsl_compiler.cpp)
target_include_directories(mdsl_compiler PUBLIC mdsl_compiler)

# 3. Декомпилятор (.mbin)
add_library(mdsl_decompiler SHARED mdsl_decompiler/mdsl_decompiler.cpp)
target_include_directories(mdsl_decompiler PUBLIC mdsl_decompiler mdsl_parser)
target_link_libraries(mdsl_decompiler PRIVATE mdsl_parser)

# 4. Аудиодвижок (FluidSynth + DSP + Streaming)
add_library(mdsl_synth SHARED mdsl_synth/mdsl_synth.cpp)
target_include_directories(mdsl_synth PUBLIC mdsl_synth
    ${CMAKE_SOURCE_DIR}/third_party/fluidsynth/include
)
file(GLOB FLUID_LIBS "${CMAKE_SOURCE_DIR}/third_party/fluidsynth/lib/*.lib")
target_link_libraries(mdsl_synth PRIVATE ${FLUID_LIBS})
if(UNIX AND NOT APPLE)
    target_link_libraries(mdsl_synth PRIVATE dl)
endif()

if(WIN32)
    file(GLOB FLUID_DLLS "${CMAKE_SOURCE_DIR}/third_party/fluidsynth/bin/*.dll")
    add_custom_command(TARGET mdsl_synth POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FLUID_DLLS} $<TARGET_FILE_DIR:mdsl_synth>
    )
endif()

# 5. Экспортёр (WAV в память / на диск)
add_library(mdsl_export SHARED mdsl_export/mdsl_export.cpp)
target_include_directories(mdsl_export PUBLIC mdsl_export)

# 6. Хост VST3-плагинов (Windows + Linux)
add_library(mdsl_vst SHARED mdsl_vst/mdsl_vst.cpp)
target_include_directories(mdsl_vst PUBLIC mdsl_vst)
if(UNIX AND NOT APPLE)
    target_link_libraries(mdsl_vst PRIVATE dl)
endif()
