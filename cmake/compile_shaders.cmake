# Compile HLSL shaders to SPIR-V and DXIL at build time using DXC
# Usage: include this after FetchContent for DXC binary
#
# On macOS we don't compile HLSL at all -- macOS targets Metal and embeds
# hand-written MSL shaders which SDL_GPU compiles at runtime.

include(FetchContent)

if(NOT APPLE)
    # Download prebuilt DXC release (build tool only, not shipped)
    if(WIN32)
        set(DXC_URL "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.9.2602/dxc_2026_02_20.zip")
    elseif(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
        set(DXC_URL "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.9.2602/linux_dxc_2026_02_20.x86_64.tar.gz")
    endif()

    if(DEFINED DXC_URL)
        FetchContent_Declare(dxc_binary
            URL ${DXC_URL}
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        )
        FetchContent_MakeAvailable(dxc_binary)

        if(WIN32)
            set(DXC_EXE "${dxc_binary_SOURCE_DIR}/bin/x64/dxc.exe" CACHE FILEPATH "DXC compiler" FORCE)
        else()
            set(DXC_EXE "${dxc_binary_SOURCE_DIR}/bin/dxc" CACHE FILEPATH "DXC compiler" FORCE)
        endif()
    else()
        find_program(DXC_EXE dxc)
        if(NOT DXC_EXE)
            message(FATAL_ERROR "No prebuilt DXC binary for ${CMAKE_HOST_SYSTEM_PROCESSOR}; please install 'dxc' in PATH or pass -DDXC_EXE=/path/to/dxc")
        endif()
    endif()

    message(STATUS "DXC compiler: ${DXC_EXE}")
endif()

# Function to compile a single HLSL shader to SPIR-V (for Vulkan)
function(compile_hlsl_to_spirv SHADER_SOURCE SHADER_STAGE ENTRY_POINT OUTPUT_SPV)
    if(SHADER_STAGE STREQUAL "vertex")
        set(DXC_TARGET "vs_6_0")
    elseif(SHADER_STAGE STREQUAL "fragment")
        set(DXC_TARGET "ps_6_0")
    else()
        message(FATAL_ERROR "Unknown shader stage: ${SHADER_STAGE}")
    endif()

    add_custom_command(
        OUTPUT ${OUTPUT_SPV}
        COMMAND ${DXC_EXE} -T ${DXC_TARGET} -E ${ENTRY_POINT} -spirv
                -fspv-target-env=vulkan1.1
                -Fo ${OUTPUT_SPV}
                ${SHADER_SOURCE}
        DEPENDS ${SHADER_SOURCE}
        COMMENT "HLSL -> SPIR-V: ${SHADER_SOURCE}"
        VERBATIM
    )
endfunction()

# Function to compile a single HLSL shader to DXIL (for D3D12)
function(compile_hlsl_to_dxil SHADER_SOURCE SHADER_STAGE ENTRY_POINT OUTPUT_DXIL)
    if(SHADER_STAGE STREQUAL "vertex")
        set(DXC_TARGET "vs_6_0")
    elseif(SHADER_STAGE STREQUAL "fragment")
        set(DXC_TARGET "ps_6_0")
    else()
        message(FATAL_ERROR "Unknown shader stage: ${SHADER_STAGE}")
    endif()

    add_custom_command(
        OUTPUT ${OUTPUT_DXIL}
        COMMAND ${DXC_EXE} -T ${DXC_TARGET} -E ${ENTRY_POINT}
                -Fo ${OUTPUT_DXIL}
                ${SHADER_SOURCE}
        DEPENDS ${SHADER_SOURCE}
        COMMENT "HLSL -> DXIL: ${SHADER_SOURCE}"
        VERBATIM
    )
endfunction()
