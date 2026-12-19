message(STATUS "Build Type: ${CMAKE_BUILD_TYPE}")

if (NOT PLATFORM_SWITCH)
    message(FATAL_ERROR "This repository targets Nintendo Switch 1 only (-DPLATFORM_SWITCH=ON).")
endif ()

if (NOT DEFINED ENV{DEVKITPRO} OR "$ENV{DEVKITPRO}" STREQUAL "")
    message(FATAL_ERROR "Please set DEVKITPRO in your environment (e.g. export DEVKITPRO=/opt/devkitpro).")
endif ()

file(TO_CMAKE_PATH "$ENV{DEVKITPRO}" DEVKITPRO)
set(DEVKITPRO "${DEVKITPRO}" CACHE PATH "devkitPro installation root")

if (NOT EXISTS "${DEVKITPRO}/cmake/Switch.cmake")
    message(FATAL_ERROR "Switch toolchain file not found at ${DEVKITPRO}/cmake/Switch.cmake")
endif ()

# Configure devkitPro Switch toolchain cleanly on the first CMake pass
if (NOT DEFINED CMAKE_TOOLCHAIN_FILE OR CMAKE_TOOLCHAIN_FILE STREQUAL "")
    set(CMAKE_TOOLCHAIN_FILE "${DEVKITPRO}/cmake/Switch.cmake"
        CACHE FILEPATH "devkitPro Switch toolchain file" FORCE)
endif ()

set(__SWITCH__ ON)
set(USE_DEKO3D ON)
set(BOREALIS_USE_DEKO3D ON)

# Explicit Switch 1 preprocessor definitions across Moonlight, moonlight-common-c, borealis, and mdns
add_compile_definitions(
    PLATFORM_SWITCH
    __SWITCH__
    SWITCH
    HAVE_LIBNX
    HAS_SOCKLEN_T=1
)

# Only add libnx headers globally; portlibs/switch/include is attached per-target
# to borealis and Moonlight so portlibs' switch-enet cannot shadow
# extern/moonlight-common-c/enet headers.
include_directories(SYSTEM "${DEVKITPRO}/libnx/include")

message(STATUS "Building for Nintendo Switch 1 (Deko3D + NVTEGRA + Audren)")

function(program_target target source)
    add_executable(${target} ${source})
endfunction()

# Compile Switch 1 Deko3D GLSL shaders -> .dksh via devkitPro uam at build time
function(gen_dksh out_dir out_target)
    find_program(NX_UAM_EXE NAMES uam HINTS "${DEVKITPRO}/tools/bin")
    if (NOT NX_UAM_EXE)
        message(FATAL_ERROR "Could not find uam in ${DEVKITPRO}/tools/bin: install switch-tools / uam")
    endif ()
    if (NOT DEFINED BOREALIS_LIBRARY)
        message(FATAL_ERROR "BOREALIS_LIBRARY is not defined")
    endif ()

    set(_nanovg_shader_dir "${BOREALIS_LIBRARY}/lib/extern/nanovg/deko3d/shaders")
    set(_video_shader_dir "${CMAKE_CURRENT_SOURCE_DIR}/app/src/streaming/video/deko3d")

    set(_shader_specs
        "vert|${_nanovg_shader_dir}/fill_vsh.glsl|fill_vsh.dksh"
        "frag|${_nanovg_shader_dir}/fill_aa_fsh.glsl|fill_aa_fsh.dksh"
        "frag|${_nanovg_shader_dir}/fill_fsh.glsl|fill_fsh.dksh"
        "vert|${_video_shader_dir}/basic_vsh.glsl|basic_vsh.dksh"
        "frag|${_video_shader_dir}/clarity_fsh.glsl|clarity_fsh.dksh"
        "frag|${_video_shader_dir}/passthrough_fsh.glsl|passthrough_fsh.dksh"
    )
    if (ENABLE_UPSCALING)
        list(APPEND _shader_specs
            "frag|${_video_shader_dir}/upscaling_fsh.glsl|upscaling_fsh.dksh"
            "frag|${_video_shader_dir}/rcas_fsh.glsl|rcas_fsh.dksh"
        )
    endif ()

    set(_dksh_outputs)
    foreach (_spec IN LISTS _shader_specs)
        string(REPLACE "|" ";" _parts "${_spec}")
        list(GET _parts 0 _stage)
        list(GET _parts 1 _src)
        list(GET _parts 2 _out_name)
        set(_dst "${out_dir}/${_out_name}")

        add_custom_command(
            OUTPUT "${_dst}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${out_dir}"
            COMMAND "${NX_UAM_EXE}" -s "${_stage}" -o "${_dst}" "${_src}"
            DEPENDS "${_src}"
            COMMENT "Compiling Deko3D shader ${_out_name}"
            VERBATIM
        )
        list(APPEND _dksh_outputs "${_dst}")
    endforeach ()

    add_custom_target(${out_target} DEPENDS ${_dksh_outputs})
endfunction()
