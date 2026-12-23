cmake_minimum_required(VERSION 3.20)
project(SubPipeCLI VERSION 0.1.0 LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Dependencies: OpenCV 4 or OpenCV 5 (core, imgproc, imgcodecs; plus geometry on OpenCV 5)
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs OPTIONAL_COMPONENTS geometry)
find_package(CURL REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(Threads REQUIRED)

# FFmpeg via pkg-config or manual variables
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil)
else()
    find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h REQUIRED)
    find_library(AVFORMAT_LIBRARY avformat REQUIRED)
    find_library(AVCODEC_LIBRARY avcodec REQUIRED)
    find_library(AVUTIL_LIBRARY avutil REQUIRED)
endif()

set(CORE_SOURCES
    src/core/roi_deriver.cpp
    src/core/pixel_kernel.cpp
    src/core/ink_strip.cpp
    src/core/segmenter.cpp
    src/core/ink_track.cpp
    src/core/ink_read.cpp
    src/export/ass_writer.cpp
)

set(MEDIA_SOURCES
    src/media/decoder_ffmpeg.cpp
)

set(OCR_SOURCES
    src/ocr/ocr_lang.cpp
    src/ocr/ocr_factory.cpp
    src/ocr/ppocr_loader.cpp
    src/ocr/setup_ocr.cpp
)

set(PROOFREAD_SOURCES
    src/proofread/env_loader.cpp
    src/proofread/sheet_composer.cpp
    src/proofread/multimodal_client.cpp
)

if(APPLE)
    list(APPEND MEDIA_SOURCES src/media/decoder_mac.mm)
    list(APPEND OCR_SOURCES src/ocr/vision_mac.mm)
    set_source_files_properties(src/media/decoder_mac.mm src/ocr/vision_mac.mm
        PROPERTIES COMPILE_FLAGS "-fobjc-arc -std=c++20")
endif()

add_library(subpipecli_lib STATIC
    ${CORE_SOURCES}
    ${MEDIA_SOURCES}
    ${OCR_SOURCES}
    ${PROOFREAD_SOURCES}
)

target_include_directories(subpipecli_lib
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party
        ${OpenCV_INCLUDE_DIRS}
)

if(NOT PKG_CONFIG_FOUND)
    target_include_directories(subpipecli_lib PUBLIC ${FFMPEG_INCLUDE_DIR})
    target_link_libraries(subpipecli_lib PUBLIC ${AVFORMAT_LIBRARY} ${AVCODEC_LIBRARY} ${AVUTIL_LIBRARY})
else()
    target_link_libraries(subpipecli_lib PUBLIC PkgConfig::FFMPEG)
endif()

target_link_libraries(subpipecli_lib
    PUBLIC
        ${OpenCV_LIBS}
        CURL::libcurl
        nlohmann_json::nlohmann_json
        Threads::Threads
)

if(UNIX AND NOT APPLE)
    target_link_libraries(subpipecli_lib PUBLIC dl)
endif()

if(APPLE)
    target_link_libraries(subpipecli_lib PUBLIC
        "-framework Foundation"
        "-framework AVFoundation"
        "-framework CoreMedia"
        "-framework CoreVideo"
        "-framework CoreGraphics"
        "-framework Vision"
    )
endif()

if(WIN32)
    target_compile_definitions(subpipecli_lib PUBLIC NOMINMAX)
endif()

if(MSVC)
    target_compile_definitions(subpipecli_lib PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(subpipecli_lib PRIVATE /W4 /O2 /utf-8)
else()
    target_compile_options(subpipecli_lib PRIVATE -Wall -Wextra -Wpedantic -O2)
endif()

set(CLI_SOURCES src/main.cpp)
if(MSVC)
    list(APPEND CLI_SOURCES src/subpipecli.manifest)
endif()

add_executable(subpipecli ${CLI_SOURCES})
target_link_libraries(subpipecli PRIVATE subpipecli_lib)
if(WIN32)
    target_link_libraries(subpipecli PRIVATE shell32)
endif()

include(CTest)
if(BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_core.cpp")
    add_executable(test_core tests/test_core.cpp)
    target_link_libraries(test_core PRIVATE subpipecli_lib)
    add_test(NAME test_core COMMAND test_core)

    add_executable(test_decoder tests/test_decoder.cpp)
    target_link_libraries(test_decoder PRIVATE subpipecli_lib)
    add_test(NAME test_decoder COMMAND test_decoder)

    add_executable(test_ocr tests/test_ocr.cpp)
    target_link_libraries(test_ocr PRIVATE subpipecli_lib)
    add_test(NAME test_ocr COMMAND test_ocr)

    add_executable(test_proofread tests/test_proofread.cpp)
    target_link_libraries(test_proofread PRIVATE subpipecli_lib)
    add_test(NAME test_proofread COMMAND test_proofread)
endif()
