cmake_minimum_required(VERSION 3.16)

set(EXTERN_PATH ${CMAKE_CURRENT_SOURCE_DIR}/extern)
set(BOREALIS_LIBRARY ${EXTERN_PATH}/borealis/library)

# Build options
include(${EXTERN_PATH}/cmake/commonOption.cmake)

# Dependencies
option(USE_SHARED_LIB "Whether to use shared libs provided by system" OFF)
cmake_dependent_option(USE_SYSTEM_FMT "" OFF "NOT USE_SHARED_LIB" ON)
cmake_dependent_option(USE_SYSTEM_TINYXML2 "" OFF "NOT USE_SHARED_LIB" ON)

# Switch 1 toolchain (sets CMAKE_TOOLCHAIN_FILE before project())
include(${EXTERN_PATH}/cmake/toolchain.cmake)

set(USE_DEKO3D_RENDERER ON)
set(SUPPORT_UPSCALING OFF)
if (ENABLE_UPSCALING)
    set(SUPPORT_UPSCALING ON)
    message(STATUS "Use ENABLE_UPSCALING (Switch 1 Deko3D)")
endif ()

list(APPEND CMAKE_PREFIX_PATH "${EXTERN_PATH}/cmake")
list(APPEND CMAKE_MODULE_PATH "${EXTERN_PATH}/cmake")

# Project info
project(Moonlight LANGUAGES C CXX)
include(GNUInstallDirs)

# Use C++20 uniformly across Moonlight and vendored C++ subprojects (fmt, borealis, yoga, tinyxml2)
# so LTO never sees C++17 vs C++20 ABI/ODR mismatches (e.g. fmt::basic_memory_buffer [[no_unique_address]]).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(VERSION_MAJOR "1")
set(VERSION_MINOR "0")
set(VERSION_ALTER "20")
set(VERSION_BUILD "0")
set(PACKAGE_NAME "ru.xitrix.Moonlight")
set(PROJECT_AUTHOR "Mystic99K")
set(PROJECT_ICON ${CMAKE_CURRENT_SOURCE_DIR}/resources/img/moonlight_icon.jpg)
set(PROJECT_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/resources)

find_program(CCACHE_PROGRAM ccache)
if (CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    message(STATUS "Using ccache: ${CCACHE_PROGRAM}")
endif ()

# Ensure Switch 1 optimization flags apply uniformly to Moonlight, moonlight-common-c, borealis, and mdns
add_compile_options(
    $<$<COMPILE_LANGUAGE:C,CXX>:-march=armv8-a+crc+crypto>
    $<$<COMPILE_LANGUAGE:C,CXX>:-mtune=cortex-a57>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-O3>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fno-math-errno>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fno-trapping-math>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fomit-frame-pointer>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fno-semantic-interposition>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-falign-functions=16>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-falign-loops=16>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-ffunction-sections>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fdata-sections>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-fvisibility=hidden>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:-fvisibility-inlines-hidden>
    $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-DNDEBUG>
)

add_link_options(
    $<$<CONFIG:Release>:-Wl,--gc-sections>
    $<$<CONFIG:Release>:-Wl,-O2>
)

if (ENABLE_LTO)
    add_compile_options(
        $<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-flto=auto>
    )
    add_link_options(
        $<$<CONFIG:Release>:-flto=auto>
    )
endif ()

add_compile_definitions(
    APP_VERSION="${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_ALTER}"
    cimg_display=0
    cimg_use_png
    cimg_no_system_calls
    BRLS_I18N_PREFIX="main/"
    USE_MBEDTLS_CRYPTO
    USE_DEKO3D_RENDERER
)

if (SUPPORT_UPSCALING)
    add_compile_definitions(SUPPORT_UPSCALING)
endif ()

set(USE_MBEDTLS_CRYPTO ON)
find_package(MbedTLS REQUIRED COMPONENTS crypto tls x509)

set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
add_subdirectory(extern)

# Attach portlibs headers to borealis (for glm / deko3d) without exposing
# portlibs' switch-enet to moonlight-common-c/enet.
target_include_directories(borealis SYSTEM PRIVATE
    "${DEVKITPRO}/portlibs/switch/include"
)

# Application sources (Switch 1 Deko3D + NVTEGRA + Audren)
file(GLOB MAIN_SRC CONFIGURE_DEPENDS
    app/src/*.cpp
    app/src/crypto/*.cpp
    app/src/gestures/*.cpp
    app/src/keyboards/*.cpp
    app/src/libgamestream/*.cpp
    app/src/streaming/*.cpp
    app/src/streaming/audio/*.cpp
    app/src/streaming/ffmpeg/*.cpp
    app/src/streaming/switch/*.cpp
    app/src/streaming/video/deko3d/*.cpp
    app/src/views/*.cpp
    app/src/utils/*.cpp
)

list(APPEND MAIN_SRC
    ${BOREALIS_LIBRARY}/lib/platforms/switch/switch_wrapper.c
    app/src/switch/wrapper.c
)

# Build target
program_target(${PROJECT_NAME} "${MAIN_SRC}")
set_target_properties(${PROJECT_NAME} PROPERTIES CXX_STANDARD 20)

# Compile Deko3D shaders into build directory and package Switch 1 NRO
set(MOONLIGHT_COMPILED_SHADERS_DIR "${CMAKE_BINARY_DIR}/shaders")
gen_dksh("${MOONLIGHT_COMPILED_SHADERS_DIR}" ${PROJECT_NAME}_shaders)

set(_nacp_titleid_args)
if (DEFINED PROJECT_TITLEID AND NOT "${PROJECT_TITLEID}" STREQUAL "")
    list(APPEND _nacp_titleid_args "--titleid=${PROJECT_TITLEID}")
endif ()

add_custom_target(${PROJECT_NAME}.nro
    DEPENDS ${PROJECT_NAME} ${PROJECT_NAME}_shaders
    COMMAND ${NX_NACPTOOL_EXE} --create "${PROJECT_NAME}" "${PROJECT_AUTHOR}" "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_ALTER}" ${PROJECT_NAME}.nacp ${_nacp_titleid_args}
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${CMAKE_BINARY_DIR}/resources
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_RESOURCES} ${CMAKE_BINARY_DIR}/resources
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${CMAKE_BINARY_DIR}/resources/font
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${CMAKE_BINARY_DIR}/resources/shaders
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${MOONLIGHT_COMPILED_SHADERS_DIR} ${CMAKE_BINARY_DIR}/resources/shaders
    COMMAND ${NX_ELF2NRO_EXE} $<TARGET_FILE:${PROJECT_NAME}> ${PROJECT_NAME}.nro --icon=${PROJECT_ICON} --nacp=${PROJECT_NAME}.nacp --romfsdir=${CMAKE_BINARY_DIR}/resources
)

target_include_directories(${PROJECT_NAME} PUBLIC
    app/include
    app/include/gestures
    app/src/crypto
    app/src/gestures
    app/src/keyboards
    app/src/libgamestream
    app/src/streaming
    app/src/streaming/audio
    app/src/streaming/ffmpeg
    app/src/streaming/switch
    app/src/streaming/video
    app/src/streaming/video/deko3d
    app/src/utils
    extern/CImg
    ${MBEDTLS_INCLUDE_DIRS}
    ${APP_PLATFORM_INCLUDE}
)

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/switch/include
)
target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE
    "${DEVKITPRO}/portlibs/switch/include"
)

target_compile_options(${PROJECT_NAME} PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:-ffunction-sections>
    $<$<COMPILE_LANGUAGE:C,CXX>:-fdata-sections>
    ${APP_PLATFORM_OPTION}
)

if (APP_PLATFORM_LINK_OPTION)
    target_link_options(${PROJECT_NAME} PRIVATE ${APP_PLATFORM_LINK_OPTION})
endif ()

find_package(Jansson REQUIRED)
find_package(EXPAT REQUIRED)
find_package(PNG REQUIRED)
find_library(OPUS_LIBRARY opus REQUIRED)
find_library(ZSTD_LIBRARY zstd REQUIRED)

set(MOONLIGHT_APP_FFMPEG_LIBS
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/switch/libavcodec.a
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/switch/libavformat.a
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/switch/libavutil.a
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/switch/libswresample.a
)

set(MOONLIGHT_APP_MISC_LIBS
    Jansson::Jansson
    EXPAT::EXPAT
    ${ZSTD_LIBRARY}
    ${OPUS_LIBRARY}
    PNG::PNG
)

list(APPEND APP_PLATFORM_LIB dav1d z nx m)

# Recompiled CURL with MbedTLS support for Switch 1
target_link_libraries(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/switch/libcurl.a
    borealis
    moonlight-common-c
    mdns
    ${MOONLIGHT_APP_MISC_LIBS}
    ${MOONLIGHT_APP_FFMPEG_LIBS}
    MbedTLS::mbedtls
    MbedTLS::mbedx509
    MbedTLS::mbedcrypto
    ${APP_PLATFORM_LIB}
)
