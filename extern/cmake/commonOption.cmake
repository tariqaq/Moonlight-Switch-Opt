# Disable in-source builds
if (PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
    message(FATAL_ERROR "In-source builds are not allowed")
endif ()

include(CMakeDependentOption)

# Nintendo Switch 1 target options
option(PLATFORM_SWITCH "Build for Nintendo Switch 1 (Horizon OS)" ON)
option(USE_DEKO3D "Use Deko3D graphics backend" ON)
option(ENABLE_UPSCALING "Enable Switch 1 video upscaling (FSR1 + RCAS)" ON)
option(ENABLE_LTO "Enable Link-Time Optimization in Release builds" ON)

option(USE_BOOST_FILESYSTEM "Whether to use boost::filesystem instead of std::filesystem" OFF)
option(USE_LIBROMFS "Use libromfs to bundle resources" OFF)
option(SIMPLE_HIGHLIGHT "Simple highlight" OFF)
option(BRLS_UNITY_BUILD "Unity build" OFF)

# Keep unused Borealis/dependency platform toggles explicitly OFF for Switch 1
set(PLATFORM_DESKTOP OFF CACHE BOOL "" FORCE)
set(PLATFORM_SWITCH2 OFF CACHE BOOL "" FORCE)
set(USE_GLFW OFF CACHE BOOL "" FORCE)
set(USE_SDL2 OFF CACHE BOOL "" FORCE)
set(USE_SDL3 OFF CACHE BOOL "" FORCE)
set(USE_GL2 OFF CACHE BOOL "" FORCE)
set(USE_GL3 OFF CACHE BOOL "" FORCE)
set(USE_GLES2 OFF CACHE BOOL "" FORCE)
set(USE_GLES3 OFF CACHE BOOL "" FORCE)
set(USE_METAL OFF CACHE BOOL "" FORCE)
set(USE_D3D11 OFF CACHE BOOL "" FORCE)

if (NOT DEFINED APP_PLATFORM_INCLUDE)
    set(APP_PLATFORM_INCLUDE)
endif ()

if (NOT DEFINED APP_PLATFORM_LIB)
    set(APP_PLATFORM_LIB)
endif ()

if (NOT DEFINED APP_PLATFORM_OPTION)
    set(APP_PLATFORM_OPTION)
endif ()

if (NOT DEFINED APP_PLATFORM_LINK_OPTION)
    set(APP_PLATFORM_LINK_OPTION "-Wl,-Map,borealis.map")
endif ()
