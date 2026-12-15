//////////////////////////////////////////////////////////////////////
// SDL_GPU device wrapper

#include <algorithm>
#include <cstring>
#include <string>

#include <cmrc/cmrc.hpp>

#include "log.h"
#include "gpu_device.h"

LOG_CONTEXT("gpu_device", info);

CMRC_DECLARE(my_shaders);

namespace
{
#if defined(_WIN32)
    SDL_GPUShaderFormat constexpr shader_format = SDL_GPU_SHADERFORMAT_DXIL;
    char const *const shader_extension = ".dxil";
    char const *const shader_entry_point = "main";
#elif defined(__APPLE__)
    SDL_GPUShaderFormat constexpr shader_format = SDL_GPU_SHADERFORMAT_MSL;
    char const *const shader_extension = ".metal";
    char const *const shader_entry_point = "main0";    // Metal doesn't allow "main"
#else
    SDL_GPUShaderFormat constexpr shader_format = SDL_GPU_SHADERFORMAT_SPIRV;
    char const *const shader_extension = ".spv";
    char const *const shader_entry_point = "main";
#endif
}    // namespace

namespace gpu
{
    //////////////////////////////////////////////////////////////////////

    bool device::init(SDL_Window *win)
    {
        window = win;

        // Request the native shader format for this platform (ImGui's SDL_GPU
        // backend ships its own shaders in each of these formats)
        SDL_GPUShaderFormat formats = shader_format;

        LOG_INFO("Creating SDL_GPU device");
        // Prefer D3D12 on Windows, Metal on macOS, falls back to Vulkan elsewhere
        char const *preferred_driver = nullptr;
#if defined(_WIN32)
        preferred_driver = "direct3d12";
#elif defined(__APPLE__)
        preferred_driver = "metal";
#endif
#ifdef _DEBUG
        bool constexpr debug_mode = true;
#else
        bool constexpr debug_mode = false;
#endif
        gpu = SDL_CreateGPUDevice(formats, debug_mode, preferred_driver);
        if(!gpu) {
            LOG_ERROR("SDL_CreateGPUDevice failed: {}", SDL_GetError());
            return false;
        }

        LOG_INFO("GPU driver: {}", SDL_GetGPUDeviceDriver(gpu));
        shader_formats = SDL_GetGPUShaderFormats(gpu);
        LOG_INFO("Shader formats: SPIRV={} DXIL={} DXBC={} MSL={}",
                 (shader_formats & SDL_GPU_SHADERFORMAT_SPIRV) != 0,
                 (shader_formats & SDL_GPU_SHADERFORMAT_DXIL) != 0,
                 (shader_formats & SDL_GPU_SHADERFORMAT_DXBC) != 0,
                 (shader_formats & SDL_GPU_SHADERFORMAT_MSL) != 0);

        if(!SDL_ClaimWindowForGPUDevice(gpu, window)) {
            LOG_ERROR("SDL_ClaimWindowForGPUDevice failed: {}", SDL_GetError());
            SDL_DestroyGPUDevice(gpu);
            gpu = nullptr;
            window = nullptr;
            return false;
        }

        return true;
    }

    //////////////////////////////////////////////////////////////////////

    SDL_GPUShader *device::load_shader(char const *shader_name, SDL_GPUShaderStage stage, int num_uniform_buffers, int num_samplers)
    {
        std::string resource_name = std::string(shader_name) + shader_extension;
        auto fs = cmrc::my_shaders::get_filesystem();
        if(!fs.is_file(resource_name)) {
            LOG_ERROR("Shader not found: {}", resource_name);
            return nullptr;
        }
        auto file = fs.open(resource_name);

        SDL_GPUShaderCreateInfo ci{};
        ci.code = reinterpret_cast<Uint8 const *>(file.begin());
        ci.code_size = file.size();
        ci.entrypoint = shader_entry_point;
        ci.format = shader_format;
        ci.stage = stage;
        ci.num_uniform_buffers = num_uniform_buffers;
        ci.num_samplers = num_samplers;

        SDL_GPUShader *shader = SDL_CreateGPUShader(gpu, &ci);
        if(!shader) {
            LOG_ERROR("SDL_CreateGPUShader failed for '{}': {}", resource_name, SDL_GetError());
        }
        return shader;
    }

    //////////////////////////////////////////////////////////////////////

    SDL_GPUBuffer *device::create_buffer(SDL_GPUBufferUsageFlags usage, void const *data, uint32_t size, char const *name)
    {
        if(size == 0 || data == nullptr) {
            return nullptr;
        }
        SDL_GPUBufferCreateInfo ci{};
        ci.usage = usage;
        ci.size = size;
        ci.props = SDL_CreateProperties();
        SDL_SetStringProperty(ci.props, SDL_PROP_GPU_BUFFER_CREATE_NAME_STRING, name);
        SDL_GPUBuffer *buffer = SDL_CreateGPUBuffer(gpu, &ci);
        SDL_DestroyProperties(ci.props);
        if(buffer == nullptr) {
            LOG_ERROR("SDL_CreateGPUBuffer failed for '{}' ({} bytes): {}", name, size, SDL_GetError());
            return nullptr;
        }

        SDL_GPUTransferBufferCreateInfo tci{};
        tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tci.size = size;
        SDL_GPUTransferBuffer *transfer = SDL_CreateGPUTransferBuffer(gpu, &tci);
        if(transfer == nullptr) {
            LOG_ERROR("SDL_CreateGPUTransferBuffer failed ({} bytes): {}", size, SDL_GetError());
            SDL_ReleaseGPUBuffer(gpu, buffer);
            return nullptr;
        }

        void *mapped = SDL_MapGPUTransferBuffer(gpu, transfer, false);
        if(mapped == nullptr) {
            LOG_ERROR("SDL_MapGPUTransferBuffer failed for '{}': {}", name, SDL_GetError());
            SDL_ReleaseGPUTransferBuffer(gpu, transfer);
            SDL_ReleaseGPUBuffer(gpu, buffer);
            return nullptr;
        }
        memcpy(mapped, data, size);
        SDL_UnmapGPUTransferBuffer(gpu, transfer);

        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(gpu);
        if(cmd == nullptr) {
            LOG_ERROR("SDL_AcquireGPUCommandBuffer failed for '{}': {}", name, SDL_GetError());
            SDL_ReleaseGPUTransferBuffer(gpu, transfer);
            SDL_ReleaseGPUBuffer(gpu, buffer);
            return nullptr;
        }
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTransferBufferLocation src{ transfer, 0 };
        SDL_GPUBufferRegion dst{ buffer, 0, size };
        SDL_UploadToGPUBuffer(copy, &src, &dst, false);
        SDL_EndGPUCopyPass(copy);
        SDL_SubmitGPUCommandBuffer(cmd);

        // safe to release now, SDL keeps it alive until the copy is done
        SDL_ReleaseGPUTransferBuffer(gpu, transfer);
        return buffer;
    }

    //////////////////////////////////////////////////////////////////////

    SDL_GPUTexture *device::create_texture(void const *pixels, uint32_t width, uint32_t height, bool srgb, bool mipmaps, char const *name)
    {
        if(pixels == nullptr || width == 0 || height == 0) {
            return nullptr;
        }
        uint64_t byte_size = (uint64_t)width * height * 4;
        if(byte_size > UINT32_MAX) {
            LOG_ERROR("Texture '{}' ({}x{}) is too large", name, width, height);
            return nullptr;
        }
        SDL_GPUTextureFormat format = srgb ? SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

        // generating mipmaps renders into them
        uint32_t num_levels = 1;
        if(mipmaps && SDL_GPUTextureSupportsFormat(gpu, format, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
            for(uint32_t size = std::max(width, height); size > 1; size >>= 1) {
                num_levels += 1;
            }
        }

        SDL_GPUTextureCreateInfo ci{};
        ci.type = SDL_GPU_TEXTURETYPE_2D;
        ci.format = format;
        ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | (num_levels > 1 ? SDL_GPU_TEXTUREUSAGE_COLOR_TARGET : 0);
        ci.width = width;
        ci.height = height;
        ci.layer_count_or_depth = 1;
        ci.num_levels = num_levels;
        ci.props = SDL_CreateProperties();
        SDL_SetStringProperty(ci.props, SDL_PROP_GPU_TEXTURE_CREATE_NAME_STRING, name);
        SDL_GPUTexture *texture = SDL_CreateGPUTexture(gpu, &ci);
        SDL_DestroyProperties(ci.props);
        if(texture == nullptr) {
            LOG_ERROR("SDL_CreateGPUTexture failed for '{}' ({}x{}): {}", name, width, height, SDL_GetError());
            return nullptr;
        }

        uint32_t size = (uint32_t)byte_size;
        SDL_GPUTransferBufferCreateInfo tci{};
        tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tci.size = size;
        SDL_GPUTransferBuffer *transfer = SDL_CreateGPUTransferBuffer(gpu, &tci);
        if(transfer == nullptr) {
            LOG_ERROR("SDL_CreateGPUTransferBuffer failed ({} bytes): {}", size, SDL_GetError());
            SDL_ReleaseGPUTexture(gpu, texture);
            return nullptr;
        }

        void *mapped = SDL_MapGPUTransferBuffer(gpu, transfer, false);
        if(mapped == nullptr) {
            LOG_ERROR("SDL_MapGPUTransferBuffer failed for '{}': {}", name, SDL_GetError());
            SDL_ReleaseGPUTransferBuffer(gpu, transfer);
            SDL_ReleaseGPUTexture(gpu, texture);
            return nullptr;
        }
        memcpy(mapped, pixels, size);
        SDL_UnmapGPUTransferBuffer(gpu, transfer);

        SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(gpu);
        if(cmd == nullptr) {
            LOG_ERROR("SDL_AcquireGPUCommandBuffer failed for '{}': {}", name, SDL_GetError());
            SDL_ReleaseGPUTransferBuffer(gpu, transfer);
            SDL_ReleaseGPUTexture(gpu, texture);
            return nullptr;
        }
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo src{};
        src.transfer_buffer = transfer;
        src.pixels_per_row = width;
        src.rows_per_layer = height;
        SDL_GPUTextureRegion dst{};
        dst.texture = texture;
        dst.w = width;
        dst.h = height;
        dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, false);
        SDL_EndGPUCopyPass(copy);
        if(num_levels > 1) {
            SDL_GenerateMipmapsForGPUTexture(cmd, texture);
        }
        SDL_SubmitGPUCommandBuffer(cmd);

        SDL_ReleaseGPUTransferBuffer(gpu, transfer);
        return texture;
    }

    //////////////////////////////////////////////////////////////////////

    void device::shutdown()
    {
        if(gpu && window) {
            SDL_ReleaseWindowFromGPUDevice(gpu, window);
        }
        if(gpu) {
            SDL_DestroyGPUDevice(gpu);
            gpu = nullptr;
        }
    }

}    // namespace gpu
