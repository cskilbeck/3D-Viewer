//////////////////////////////////////////////////////////////////////

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <utility>

#include "log.h"
#include "step_model.h"
#include "model_renderer.h"

LOG_CONTEXT("model_renderer", info);

namespace
{
    struct vertex_uniforms
    {
        gpu::mat4 view;
        gpu::mat4 projection;
    };

    struct color_uniforms
    {
        float color[4];
    };

    struct pbr_fragment_uniforms
    {
        float tint[4];
        float eye[4];    // w = exposure
        float emissive[4];
        float params[4];
    };

    // edges and axes: strips of pixels, see edge.vert
    struct edge_vertex_uniforms
    {
        gpu::mat4 view;
        gpu::mat4 projection;
        float viewport[4];    // size in pixels, line width
    };

    struct edge_fragment_uniforms
    {
        float color[4];
        float width[4];
    };

    struct peel_uniforms
    {
        float layer[4];    // x = 1 for the first layer
    };

    float const edge_color[4] = { 0.08f, 0.08f, 0.08f, 1.0f };

    float const axis_colors[3][4] = { { 0.9f, 0.2f, 0.2f, 1.0f }, { 0.2f, 0.8f, 0.2f, 1.0f }, { 0.25f, 0.45f, 1.0f, 1.0f } };

    struct grid_vertex_uniforms
    {
        gpu::mat4 view;
        gpu::mat4 projection;
        float plane[4];
    };

    struct grid_fragment_uniforms
    {
        float color[4];
        float lines[4];
        float offsets[model_renderer::draw_params::grid_levels * 2];
    };

    struct grid_vertex
    {
        float corner[2];
    };

    //////////////////////////////////////////////////////////////////////

    // draw(first, count) for everything in start..total except the hidden parts' ranges,
    // so it's one draw when nothing's hidden. range(part) gets a part's {first, count},
    // parts are in order so the ranges are too. Anything which isn't in a part is drawn

    template <typename range_fn, typename draw_fn>
    void draw_visible(uint32_t start, uint32_t total, std::vector<step_part> const *parts, range_fn range, draw_fn draw)
    {
        if(parts != nullptr) {
            for(step_part const &part : *parts) {
                if(!part.visible) {
                    auto [first, count] = range(part);
                    if(count == 0) {
                        continue;
                    }
                    if(first > start) {
                        draw(start, first - start);
                    }
                    start = std::max(start, first + count);
                }
            }
        }
        if(total > start) {
            draw(start, total - start);
        }
    }

    //////////////////////////////////////////////////////////////////////

    bool is_selected(model_renderer::draw_params const &params, int part_index)
    {
        return params.selected_parts != nullptr &&
               std::find(params.selected_parts->begin(), params.selected_parts->end(), part_index) != params.selected_parts->end();
    }

    //////////////////////////////////////////////////////////////////////

    SDL_Rect clamped_scissor(model_renderer::viewport_t const &vp, uint32_t width, uint32_t height)
    {
        int x0 = std::clamp((int)std::floor(vp.x), 0, (int)width);
        int y0 = std::clamp((int)std::floor(vp.y), 0, (int)height);
        int x1 = std::clamp((int)std::ceil(vp.x + vp.w), x0, (int)width);
        int y1 = std::clamp((int)std::ceil(vp.y + vp.h), y0, (int)height);
        return SDL_Rect{ x0, y0, x1 - x0, y1 - y0 };
    }

    //////////////////////////////////////////////////////////////////////

    SDL_GPUColorTargetBlendState blend_state(SDL_GPUBlendFactor src, SDL_GPUBlendFactor dst)
    {
        SDL_GPUColorTargetBlendState blend{};
        blend.enable_blend = true;
        blend.src_color_blendfactor = src;
        blend.dst_color_blendfactor = dst;
        blend.color_blend_op = SDL_GPU_BLENDOP_ADD;
        blend.src_alpha_blendfactor = src;
        blend.dst_alpha_blendfactor = dst;
        blend.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        return blend;
    }

}    // namespace

//////////////////////////////////////////////////////////////////////

bool model_renderer::init(gpu::device &device, SDL_GPUTextureFormat swapchain_format)
{
    dev = &device;
    SDL_GPUDevice *gpu = dev->gpu;

    color_format = swapchain_format;

    depth_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
    if(!SDL_GPUTextureSupportsFormat(gpu, depth_format, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)) {
        depth_format = SDL_GPU_TEXTUREFORMAT_D24_UNORM;
    }

    sample_count = supported_sample_count(4);

    peel_formats_supported =
        SDL_GPUTextureSupportsFormat(gpu, peel_depth_format, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER) &&
        SDL_GPUTextureSupportsFormat(gpu, layers_format, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);

    LOG_INFO("Depth format {}, depth peeling {}", (int)depth_format, peel_formats_supported ? "possible" : "not supported");

    bool ok = true;


    // textures for materials which don't have them, and the samplers

    if(ok) {
        uint8_t const white[4] = { 255, 255, 255, 255 };
        uint8_t const flat_normal[4] = { 128, 128, 255, 255 };
        white_texture = dev->create_texture(white, 1, 1, false, false, "white");
        flat_normal_texture = dev->create_texture(flat_normal, 1, 1, false, false, "flat normal");

        SDL_GPUSamplerCreateInfo sci{};
        sci.min_filter = SDL_GPU_FILTER_LINEAR;
        sci.mag_filter = SDL_GPU_FILTER_LINEAR;
        sci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        sci.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        sci.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        sci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        sci.enable_anisotropy = true;
        sci.max_anisotropy = 8;
        sci.min_lod = 0;
        sci.max_lod = 1000;
        sampler = SDL_CreateGPUSampler(gpu, &sci);

        SDL_GPUSamplerCreateInfo pci{};
        pci.min_filter = SDL_GPU_FILTER_NEAREST;
        pci.mag_filter = SDL_GPU_FILTER_NEAREST;
        pci.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        pci.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        pci.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        pci.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        point_sampler = SDL_CreateGPUSampler(gpu, &pci);

        if(white_texture == nullptr || flat_normal_texture == nullptr || sampler == nullptr || point_sampler == nullptr) {
            LOG_ERROR("Can't create default textures/samplers: {}", SDL_GetError());
            ok = false;
        }
    }

    if(ok) {
        grid_vertex const square[4] = { { { -1, -1 } }, { { 1, -1 } }, { { -1, 1 } }, { { 1, 1 } } };
        grid_buffer = dev->create_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, square, sizeof(square), "grid");
        ok = grid_buffer != nullptr;
    }

    return ok && create_pipelines();
}

//////////////////////////////////////////////////////////////////////
// MSAA sample counts the GPU can do with our color and depth formats

bool model_renderer::sample_count_supported(int samples) const
{
    if(samples <= 1) {
        return true;
    }
    SDL_GPUSampleCount count = samples >= 8 ? SDL_GPU_SAMPLECOUNT_8 : samples >= 4 ? SDL_GPU_SAMPLECOUNT_4 : SDL_GPU_SAMPLECOUNT_2;
    return SDL_GPUTextureSupportsSampleCount(dev->gpu, color_format, count) && SDL_GPUTextureSupportsSampleCount(dev->gpu, depth_format, count);
}

//////////////////////////////////////////////////////////////////////
// the most samples which can be done, up to the number asked for

SDL_GPUSampleCount model_renderer::supported_sample_count(int samples) const
{
    for(int n : { 8, 4, 2 }) {
        if(n <= samples && sample_count_supported(n)) {
            return n == 8 ? SDL_GPU_SAMPLECOUNT_8 : n == 4 ? SDL_GPU_SAMPLECOUNT_4 : SDL_GPU_SAMPLECOUNT_2;
        }
    }
    return SDL_GPU_SAMPLECOUNT_1;
}

//////////////////////////////////////////////////////////////////////
// MSAA samples (1 = off): the pipelines and targets are made again if it changes

void model_renderer::set_samples(int samples)
{
    SDL_GPUSampleCount count = supported_sample_count(samples);
    if(count == sample_count) {
        return;
    }
    LOG_INFO("Anti-aliasing: {} samples", 1 << (int)count);
    release_pipelines();
    release_targets();
    sample_count = count;
    if(!create_pipelines() && sample_count != SDL_GPU_SAMPLECOUNT_1) {
        LOG_WARNING("Pipeline creation failed for {}x MSAA, falling back to no anti-aliasing", 1 << (int)sample_count);
        release_pipelines();
        sample_count = SDL_GPU_SAMPLECOUNT_1;
        create_pipelines();
    }
}

//////////////////////////////////////////////////////////////////////
// all the pipelines (the MSAA ones depend on the sample count, it's simplest to make them all again)

bool model_renderer::create_pipelines()
{
    SDL_GPUDevice *gpu = dev->gpu;
    peel_supported = peel_formats_supported;

    SDL_GPUShader *mesh_vert = dev->load_shader("mesh.vert", SDL_GPU_SHADERSTAGE_VERTEX, 1);
    SDL_GPUShader *mesh_frag = dev->load_shader("mesh.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1);
    SDL_GPUShader *edge_vert = dev->load_shader("edge.vert", SDL_GPU_SHADERSTAGE_VERTEX, 1);
    SDL_GPUShader *edge_frag = dev->load_shader("edge.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1);
    SDL_GPUShader *grid_vert = dev->load_shader("grid.vert", SDL_GPU_SHADERSTAGE_VERTEX, 1);
    SDL_GPUShader *grid_frag = dev->load_shader("grid.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1);
    SDL_GPUShader *pbr_vert = dev->load_shader("pbr.vert", SDL_GPU_SHADERSTAGE_VERTEX, 1);
    SDL_GPUShader *pbr_frag = dev->load_shader("pbr.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, num_material_textures);
    SDL_GPUShader *fullscreen_vert = dev->load_shader("fullscreen.vert", SDL_GPU_SHADERSTAGE_VERTEX, 0);
    SDL_GPUShader *depth_only_frag = dev->load_shader("depth_only.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 0);
    SDL_GPUShader *alpha_depth_frag = dev->load_shader("alpha_depth.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    SDL_GPUShader *peel_depth_frag = dev->load_shader("peel_depth.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 2);
    SDL_GPUShader *composite_frag = dev->load_shader("composite.frag", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 1);

    bool ok = mesh_vert && mesh_frag && edge_vert && edge_frag && grid_vert && grid_frag && pbr_vert && pbr_frag;
    bool peel_shaders = fullscreen_vert && depth_only_frag && alpha_depth_frag && peel_depth_frag && composite_frag;
    if(!peel_shaders) {
        peel_supported = false;
    }

    SDL_GPUColorTargetDescription color_target{};
    color_target.format = color_format;

    SDL_GPUGraphicsPipelineTargetInfo target_info{};
    target_info.color_target_descriptions = &color_target;
    target_info.num_color_targets = 1;
    target_info.depth_stencil_format = depth_format;
    target_info.has_depth_stencil_target = true;

    SDL_GPUMultisampleState multisample{};
    multisample.sample_count = sample_count;

    // shaded triangles - pushed back a bit so the edges drawn on top win the depth test
    // (depth is reversed so further away is smaller, hence the negative bias)
    // transparent ones are blended (premultiplied alpha) and don't write depth

    struct mesh_pipeline_info
    {
        char const *name;
        bool pbr;                                  // vertex layout and shaders
        SDL_GPUShader *fragment_shader;            // or null for the CAD/PBR one
        SDL_GPUCullMode cull_mode;
        SDL_GPUColorTargetDescription const *color;    // null for depth only
        SDL_GPUTextureFormat depth;
        SDL_GPUSampleCount samples;
        SDL_GPUCompareOp compare;
        bool write_depth;
        bool depth_bias;
    };

    auto create_mesh_pipeline = [&](mesh_pipeline_info const &info) -> SDL_GPUGraphicsPipeline * {
        SDL_GPUVertexBufferDescription buffer{};
        buffer.slot = 0;
        buffer.pitch = sizeof(mesh_vertex);
        buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

        // CAD shading doesn't need the texture coordinates
        SDL_GPUVertexAttribute attributes[4]{};
        uint32_t num_attributes = 0;
        auto add_attribute = [&](SDL_GPUVertexElementFormat format, uint32_t offset) {
            attributes[num_attributes] = { num_attributes, 0, format, offset };
            num_attributes += 1;
        };
        add_attribute(SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(mesh_vertex, position));
        add_attribute(SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(mesh_vertex, normal));
        if(info.pbr) {
            add_attribute(SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(mesh_vertex, uv));
        }
        add_attribute(SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(mesh_vertex, color));

        SDL_GPUGraphicsPipelineCreateInfo ci{};
        ci.vertex_shader = info.pbr ? pbr_vert : mesh_vert;
        ci.fragment_shader = info.fragment_shader != nullptr ? info.fragment_shader : (info.pbr ? pbr_frag : mesh_frag);
        ci.vertex_input_state.vertex_buffer_descriptions = &buffer;
        ci.vertex_input_state.num_vertex_buffers = 1;
        ci.vertex_input_state.vertex_attributes = attributes;
        ci.vertex_input_state.num_vertex_attributes = num_attributes;
        ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        ci.rasterizer_state.cull_mode = info.cull_mode;
        ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        ci.rasterizer_state.enable_depth_bias = info.depth_bias;
        ci.rasterizer_state.depth_bias_constant_factor = info.depth_bias ? -2.0f : 0.0f;
        ci.rasterizer_state.depth_bias_slope_factor = info.depth_bias ? -1.5f : 0.0f;
        ci.depth_stencil_state.enable_depth_test = true;
        ci.depth_stencil_state.enable_depth_write = info.write_depth;
        ci.depth_stencil_state.compare_op = info.compare;
        ci.multisample_state.sample_count = info.samples;
        ci.target_info.color_target_descriptions = info.color;
        ci.target_info.num_color_targets = info.color != nullptr ? 1 : 0;
        ci.target_info.depth_stencil_format = info.depth;
        ci.target_info.has_depth_stencil_target = true;

        SDL_GPUGraphicsPipeline *pipeline = SDL_CreateGPUGraphicsPipeline(gpu, &ci);
        if(pipeline == nullptr) {
            LOG_ERROR("Can't create {} pipeline: {}", info.name, SDL_GetError());
        }
        return pipeline;
    };

    if(ok) {
        // premultiplied alpha "over"
        SDL_GPUColorTargetDescription blended = color_target;
        blended.blend_state = blend_state(SDL_GPU_BLENDFACTOR_ONE, SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA);

        SDL_GPUCompareOp const greater_equal = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;    // selected parts get drawn twice

        for(bool pbr : { false, true }) {
            auto make = [&](char const *name, SDL_GPUCullMode cull, bool transparent) {
                return create_mesh_pipeline({ name, pbr, nullptr, cull, transparent ? &blended : &color_target, depth_format, sample_count, greater_equal,
                                              !transparent, true });
            };
            (pbr ? pbr_pipeline : mesh_pipeline) = make("mesh", SDL_GPU_CULLMODE_NONE, false);
            (pbr ? pbr_transparent_back_pipeline : transparent_back_pipeline) = make("transparent back", SDL_GPU_CULLMODE_FRONT, true);
            (pbr ? pbr_transparent_front_pipeline : transparent_front_pipeline) = make("transparent front", SDL_GPU_CULLMODE_BACK, true);
            (pbr ? pbr_transparent_both_pipeline : transparent_both_pipeline) = make("transparent", SDL_GPU_CULLMODE_NONE, true);
        }
        for(SDL_GPUGraphicsPipeline *pipeline : { mesh_pipeline,
                                                   transparent_back_pipeline,
                                                   transparent_front_pipeline,
                                                   transparent_both_pipeline,
                                                   pbr_pipeline,
                                                   pbr_transparent_back_pipeline,
                                                   pbr_transparent_front_pipeline,
                                                   pbr_transparent_both_pipeline }) {
            ok = ok && pipeline != nullptr;
        }
    }

    // depth peeling, without MSAA

    if(ok && peel_supported) {
        // the next layer goes under the ones so far (front to back): dst += (1 - dst.a) * src (premultiplied)
        SDL_GPUColorTargetDescription under{};
        under.format = layers_format;
        under.blend_state = blend_state(SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA, SDL_GPU_BLENDFACTOR_ONE);

        // the opaque depth is pushed back like the MSAA one so transparent surfaces lying on opaque ones win
        opaque_depth_pipeline = create_mesh_pipeline({ "opaque depth", false, depth_only_frag, SDL_GPU_CULLMODE_NONE, nullptr, peel_depth_format,
                                                       SDL_GPU_SAMPLECOUNT_1, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, true, true });
        pbr_opaque_depth_pipeline = create_mesh_pipeline({ "pbr opaque depth", true, alpha_depth_frag, SDL_GPU_CULLMODE_NONE, nullptr, peel_depth_format,
                                                           SDL_GPU_SAMPLECOUNT_1, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, true, true });

        // depth and color of each layer use the same vertex shader so the depths are exactly equal
        for(bool pbr : { false, true }) {
            (pbr ? pbr_peel_depth_pipeline : peel_depth_pipeline) = create_mesh_pipeline(
                { "peel depth", pbr, peel_depth_frag, SDL_GPU_CULLMODE_NONE, nullptr, peel_depth_format, SDL_GPU_SAMPLECOUNT_1, SDL_GPU_COMPAREOP_GREATER, true, false });
            (pbr ? pbr_peel_color_pipeline : peel_color_pipeline) = create_mesh_pipeline(
                { "peel color", pbr, nullptr, SDL_GPU_CULLMODE_NONE, &under, peel_depth_format, SDL_GPU_SAMPLECOUNT_1, SDL_GPU_COMPAREOP_EQUAL, false, false });
        }

        // the layers over the opaque image
        SDL_GPUColorTargetDescription over = color_target;
        over.blend_state = blend_state(SDL_GPU_BLENDFACTOR_ONE, SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA);

        SDL_GPUGraphicsPipelineCreateInfo ci{};
        ci.vertex_shader = fullscreen_vert;
        ci.fragment_shader = composite_frag;
        ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        ci.target_info.color_target_descriptions = &over;
        ci.target_info.num_color_targets = 1;
        composite_pipeline = SDL_CreateGPUGraphicsPipeline(gpu, &ci);
        if(composite_pipeline == nullptr) {
            LOG_ERROR("Can't create composite pipeline: {}", SDL_GetError());
        }

        for(SDL_GPUGraphicsPipeline *pipeline : { opaque_depth_pipeline,
                                                   pbr_opaque_depth_pipeline,
                                                   peel_depth_pipeline,
                                                   pbr_peel_depth_pipeline,
                                                   peel_color_pipeline,
                                                   pbr_peel_color_pipeline,
                                                   composite_pipeline }) {
            peel_supported = peel_supported && pipeline != nullptr;
        }
        if(!peel_supported) {
            LOG_WARNING("Depth peeling isn't available");
        }
    }

    // edges: the line list is read a segment (two vertices) per instance, each instance is
    // two triangles making a strip of pixels along the segment, the sides blended

    if(ok) {
        SDL_GPUVertexBufferDescription buffer{};
        buffer.slot = 0;
        buffer.pitch = sizeof(edge_vertex) * 2;
        buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_INSTANCE;

        SDL_GPUVertexAttribute attributes[2] = {
            { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 0 },
            { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, sizeof(edge_vertex) },
        };

        SDL_GPUColorTargetDescription blended_target = color_target;
        blended_target.blend_state = blend_state(SDL_GPU_BLENDFACTOR_ONE, SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA);

        SDL_GPUGraphicsPipelineCreateInfo ci{};
        ci.vertex_shader = edge_vert;
        ci.fragment_shader = edge_frag;
        ci.vertex_input_state.vertex_buffer_descriptions = &buffer;
        ci.vertex_input_state.num_vertex_buffers = 1;
        ci.vertex_input_state.vertex_attributes = attributes;
        ci.vertex_input_state.num_vertex_attributes = 2;
        ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        ci.depth_stencil_state.enable_depth_test = true;
        ci.depth_stencil_state.enable_depth_write = false;
        ci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
        ci.multisample_state = multisample;
        ci.target_info = target_info;
        ci.target_info.color_target_descriptions = &blended_target;

        edge_pipeline = SDL_CreateGPUGraphicsPipeline(gpu, &ci);
        if(edge_pipeline == nullptr) {
            LOG_ERROR("Can't create edge pipeline: {}", SDL_GetError());
            ok = false;
        }

        // depth peeling: over the composited image (no MSAA), hidden by the opaque depth from the peeling
        if(peel_supported) {
            SDL_GPUColorTargetDescription overlay_target = blended_target;
            overlay_target.format = color_format;
            ci.target_info.color_target_descriptions = &overlay_target;
            ci.target_info.depth_stencil_format = peel_depth_format;
            ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
            ci.depth_stencil_state.enable_depth_write = false;
            edge_overlay_pipeline = SDL_CreateGPUGraphicsPipeline(gpu, &ci);
            if(edge_overlay_pipeline == nullptr) {
                LOG_ERROR("Can't create edge overlay pipeline: {}", SDL_GetError());
                peel_supported = false;
            }
        }
    }

    // grid - blended, depth tested but doesn't write depth

    if(ok) {
        SDL_GPUVertexBufferDescription buffer{};
        buffer.slot = 0;
        buffer.pitch = sizeof(grid_vertex);
        buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

        SDL_GPUVertexAttribute attribute{ 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(grid_vertex, corner) };

        SDL_GPUColorTargetDescription blended_target = color_target;
        SDL_GPUColorTargetBlendState &blend = blended_target.blend_state;
        blend = blend_state(SDL_GPU_BLENDFACTOR_SRC_ALPHA, SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA);
        blend.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;

        SDL_GPUGraphicsPipelineCreateInfo ci{};
        ci.vertex_shader = grid_vert;
        ci.fragment_shader = grid_frag;
        ci.vertex_input_state.vertex_buffer_descriptions = &buffer;
        ci.vertex_input_state.num_vertex_buffers = 1;
        ci.vertex_input_state.vertex_attributes = &attribute;
        ci.vertex_input_state.num_vertex_attributes = 1;
        ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP;
        ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        ci.depth_stencil_state.enable_depth_test = true;
        ci.depth_stencil_state.enable_depth_write = false;
        ci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
        ci.multisample_state = multisample;
        ci.target_info = target_info;
        ci.target_info.color_target_descriptions = &blended_target;

        grid_pipeline = SDL_CreateGPUGraphicsPipeline(gpu, &ci);
        if(grid_pipeline == nullptr) {
            LOG_ERROR("Can't create grid pipeline: {}", SDL_GetError());
            ok = false;
        }

    }

    // pipelines keep what they need from the shaders
    for(SDL_GPUShader *shader : { mesh_vert,
                                  mesh_frag,
                                  edge_vert,
                                  edge_frag,
                                  grid_vert,
                                  grid_frag,
                                  pbr_vert,
                                  pbr_frag,
                                  fullscreen_vert,
                                  depth_only_frag,
                                  alpha_depth_frag,
                                  peel_depth_frag,
                                  composite_frag }) {
        if(shader != nullptr) {
            SDL_ReleaseGPUShader(gpu, shader);
        }
    }

    return ok;
}

//////////////////////////////////////////////////////////////////////

void model_renderer::release_pipelines()
{
    for(SDL_GPUGraphicsPipeline **pipeline : { &mesh_pipeline,
                                                &transparent_back_pipeline,
                                                &transparent_front_pipeline,
                                                &transparent_both_pipeline,
                                                &pbr_pipeline,
                                                &pbr_transparent_back_pipeline,
                                                &pbr_transparent_front_pipeline,
                                                &pbr_transparent_both_pipeline,
                                                &edge_pipeline,
                                                &edge_overlay_pipeline,
                                                &grid_pipeline,
                                                &opaque_depth_pipeline,
                                                &pbr_opaque_depth_pipeline,
                                                &peel_depth_pipeline,
                                                &pbr_peel_depth_pipeline,
                                                &peel_color_pipeline,
                                                &pbr_peel_color_pipeline,
                                                &composite_pipeline }) {
        if(*pipeline != nullptr) {
            SDL_ReleaseGPUGraphicsPipeline(dev->gpu, *pipeline);
            *pipeline = nullptr;
        }
    }
}

//////////////////////////////////////////////////////////////////////

void model_renderer::cleanup()
{
    if(dev == nullptr) {
        return;
    }
    clear_model();
    release_targets();
    release_peel_targets();
    if(grid_buffer != nullptr) {
        SDL_ReleaseGPUBuffer(dev->gpu, grid_buffer);
        grid_buffer = nullptr;
    }
    release_pipelines();
    for(SDL_GPUTexture **texture : { &white_texture, &flat_normal_texture }) {
        if(*texture != nullptr) {
            SDL_ReleaseGPUTexture(dev->gpu, *texture);
            *texture = nullptr;
        }
    }
    for(SDL_GPUSampler **s : { &sampler, &point_sampler }) {
        if(*s != nullptr) {
            SDL_ReleaseGPUSampler(dev->gpu, *s);
            *s = nullptr;
        }
    }
    dev = nullptr;
}

//////////////////////////////////////////////////////////////////////

model_renderer::texture_set::texture_set(texture_set &&other) noexcept : gpu(other.gpu), textures(std::move(other.textures))
{
    other.textures.clear();
}

model_renderer::texture_set &model_renderer::texture_set::operator=(texture_set &&other) noexcept
{
    if(this != &other) {
        release();
        gpu = other.gpu;
        textures = std::move(other.textures);
        other.textures.clear();
    }
    return *this;
}

model_renderer::texture_set::~texture_set()
{
    release();
}

void model_renderer::texture_set::release()
{
    for(SDL_GPUTexture *texture : textures) {
        if(texture != nullptr) {
            SDL_ReleaseGPUTexture(gpu, texture);
        }
    }
    textures.clear();
}

//////////////////////////////////////////////////////////////////////

model_renderer::texture_set model_renderer::upload_textures(step_model &model, std::stop_token stop) const
{
    texture_set result;
    result.gpu = dev->gpu;
    for(size_t i = 0; i < model.textures.size() && !stop.stop_requested(); ++i) {
        step_texture &texture = model.textures[i];
        SDL_GPUTexture *gpu_texture = nullptr;
        if(!texture.pixels.empty()) {
            gpu_texture = dev->create_texture(texture.pixels.data(), texture.width, texture.height, texture.srgb, true, std::format("texture {}", i).c_str());
        }
        result.textures.push_back(gpu_texture);
        texture.pixels = {};
    }
    return result;
}

//////////////////////////////////////////////////////////////////////

void model_renderer::set_model(step_model const &model, texture_set &&model_textures)
{
    clear_model();

    if(!model.indices.empty()) {
        vertex_buffer = dev->create_buffer(
            SDL_GPU_BUFFERUSAGE_VERTEX, model.vertices.data(), (uint32_t)(model.vertices.size() * sizeof(mesh_vertex)), "model vertices");
        index_buffer =
            dev->create_buffer(SDL_GPU_BUFFERUSAGE_INDEX, model.indices.data(), (uint32_t)(model.indices.size() * sizeof(uint32_t)), "model indices");
        if(vertex_buffer != nullptr && index_buffer != nullptr) {
            num_indices = (uint32_t)model.indices.size();
            num_opaque_indices = model.num_opaque_indices;
        }
    }

    // materials for realistic shading

    batches = model.batches;
    num_opaque_batches = model.num_opaque_batches;

    // the transparent triangles, for sorting
    for(uint32_t b = num_opaque_batches; b < (uint32_t)batches.size(); ++b) {
        step_batch const &batch = batches[b];
        for(uint32_t i = batch.first_index; i + 2 < batch.first_index + batch.num_indices; i += 3) {
            float const *p[3] = { model.vertices[model.indices[i]].position, model.vertices[model.indices[i + 1]].position,
                                  model.vertices[model.indices[i + 2]].position };
            gpu::vec3 middle{ (p[0][0] + p[1][0] + p[2][0]) / 3, (p[0][1] + p[1][1] + p[2][1]) / 3, (p[0][2] + p[1][2] + p[2][2]) / 3 };
            transparent_triangles.push_back({ middle, batch.part, batch.material });
            transparent_indices.insert(transparent_indices.end(), &model.indices[i], &model.indices[i] + 3);
        }
    }
    if(!transparent_indices.empty() && vertex_buffer != nullptr) {
        uint32_t size = (uint32_t)(transparent_indices.size() * sizeof(uint32_t));
        sorted_index_buffer = dev->create_buffer(SDL_GPU_BUFFERUSAGE_INDEX, transparent_indices.data(), size, "sorted transparent indices");
        SDL_GPUTransferBufferCreateInfo tci{};
        tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        tci.size = size;
        sorted_transfer_buffer = SDL_CreateGPUTransferBuffer(dev->gpu, &tci);
        if(sorted_index_buffer == nullptr || sorted_transfer_buffer == nullptr) {
            LOG_ERROR("Can't create sorted transparency buffers: {}", SDL_GetError());
        }
    }

    // already uploaded (or any which weren't, here)
    textures = std::move(model_textures.textures);
    model_textures.textures.clear();
    for(size_t i = textures.size(); i < model.textures.size(); ++i) {
        step_texture const &texture = model.textures[i];
        SDL_GPUTexture *gpu_texture = nullptr;
        if(!texture.pixels.empty()) {
            gpu_texture = dev->create_texture(texture.pixels.data(), texture.width, texture.height, texture.srgb, true, std::format("texture {}", i).c_str());
        }
        textures.push_back(gpu_texture);
    }

    auto texture_or = [&](int index, SDL_GPUTexture *fallback) {
        return (index >= 0 && textures[index] != nullptr) ? textures[index] : fallback;
    };

    for(step_material const &m : model.materials) {
        float alpha_mode = m.opaque ? -1.0f : m.alpha_cutoff;
        materials.push_back({ { m.emissive[0], m.emissive[1], m.emissive[2], alpha_mode },
                              { m.metallic, m.roughness, texture_or(m.normal_texture, nullptr) != nullptr ? 1.0f : 0.0f, 0 },
                              { texture_or(m.base_color_texture, white_texture),
                                texture_or(m.metallic_roughness_texture, white_texture),
                                texture_or(m.normal_texture, flat_normal_texture),
                                texture_or(m.occlusion_texture, white_texture),
                                texture_or(m.emissive_texture, white_texture) } });
    }

    // a long way, perspective has no far plane so they go off to the horizon
    {
        gpu::vec3 origin{ (float)-model.center[0], (float)-model.center[1], (float)-model.center[2] };
        float length = (float)model.radius * 1e4f;
        edge_vertex axes[6];
        for(int axis = 0; axis < 3; ++axis) {
            gpu::vec3 direction{ axis == 0 ? length : 0.0f, axis == 1 ? length : 0.0f, axis == 2 ? length : 0.0f };
            gpu::vec3 a = origin - direction;
            gpu::vec3 b = origin + direction;
            axes[axis * 2] = { { a.x, a.y, a.z } };
            axes[axis * 2 + 1] = { { b.x, b.y, b.z } };
        }
        axes_buffer = dev->create_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, axes, sizeof(axes), "axes");
    }

    if(!model.edges.empty()) {
        edge_buffer =
            dev->create_buffer(SDL_GPU_BUFFERUSAGE_VERTEX, model.edges.data(), (uint32_t)(model.edges.size() * sizeof(edge_vertex)), "model edges");
        if(edge_buffer != nullptr) {
            num_edge_vertices = (uint32_t)model.edges.size();
        }
    }
}

//////////////////////////////////////////////////////////////////////

void model_renderer::clear_model()
{
    for(SDL_GPUBuffer **buffer : { &vertex_buffer, &index_buffer, &edge_buffer, &axes_buffer, &sorted_index_buffer }) {
        if(*buffer != nullptr) {
            SDL_ReleaseGPUBuffer(dev->gpu, *buffer);
            *buffer = nullptr;
        }
    }
    num_indices = 0;
    num_opaque_indices = 0;
    num_edge_vertices = 0;

    for(SDL_GPUTexture *texture : textures) {
        if(texture != nullptr) {
            SDL_ReleaseGPUTexture(dev->gpu, texture);
        }
    }
    textures.clear();
    materials.clear();
    batches.clear();
    num_opaque_batches = 0;

    if(sorted_transfer_buffer != nullptr) {
        SDL_ReleaseGPUTransferBuffer(dev->gpu, sorted_transfer_buffer);
        sorted_transfer_buffer = nullptr;
    }
    transparent_triangles.clear();
    transparent_indices.clear();
    sorted_indices.clear();
    sorted_runs.clear();
    sorted_valid = false;
}

//////////////////////////////////////////////////////////////////////

void model_renderer::create_targets(uint32_t width, uint32_t height)
{
    release_targets();

    SDL_GPUTextureCreateInfo ci{};
    ci.type = SDL_GPU_TEXTURETYPE_2D;
    ci.width = width;
    ci.height = height;
    ci.layer_count_or_depth = 1;
    ci.num_levels = 1;
    ci.sample_count = sample_count;

    if(sample_count != SDL_GPU_SAMPLECOUNT_1) {
        ci.format = color_format;
        ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        msaa_texture = SDL_CreateGPUTexture(dev->gpu, &ci);
        if(msaa_texture == nullptr) {
            LOG_ERROR("Can't create MSAA target: {}", SDL_GetError());
            return;
        }
    }

    ci.format = depth_format;
    ci.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
    depth_texture = SDL_CreateGPUTexture(dev->gpu, &ci);
    if(depth_texture == nullptr) {
        LOG_ERROR("Can't create depth target: {}", SDL_GetError());
        release_targets();
        return;
    }

    target_width = width;
    target_height = height;
}

//////////////////////////////////////////////////////////////////////

void model_renderer::release_targets()
{
    for(SDL_GPUTexture **texture : { &msaa_texture, &depth_texture }) {
        if(*texture != nullptr) {
            SDL_ReleaseGPUTexture(dev->gpu, *texture);
            *texture = nullptr;
        }
    }
    target_width = 0;
    target_height = 0;
}

//////////////////////////////////////////////////////////////////////

void model_renderer::create_peel_targets(uint32_t width, uint32_t height)
{
    release_peel_targets();

    SDL_GPUTextureCreateInfo ci{};
    ci.type = SDL_GPU_TEXTURETYPE_2D;
    ci.width = width;
    ci.height = height;
    ci.layer_count_or_depth = 1;
    ci.num_levels = 1;
    ci.sample_count = SDL_GPU_SAMPLECOUNT_1;

    ci.format = peel_depth_format;
    ci.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    for(SDL_GPUTexture **texture : { &opaque_depth_texture, &peel_depth_textures[0], &peel_depth_textures[1] }) {
        *texture = SDL_CreateGPUTexture(dev->gpu, &ci);
    }

    ci.format = layers_format;
    ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    layers_texture = SDL_CreateGPUTexture(dev->gpu, &ci);

    if(opaque_depth_texture == nullptr || peel_depth_textures[0] == nullptr || peel_depth_textures[1] == nullptr || layers_texture == nullptr) {
        LOG_ERROR("Can't create depth peeling targets: {}", SDL_GetError());
        release_peel_targets();
        return;
    }
    peel_width = width;
    peel_height = height;
}

//////////////////////////////////////////////////////////////////////

void model_renderer::release_peel_targets()
{
    for(SDL_GPUTexture **texture : { &opaque_depth_texture, &peel_depth_textures[0], &peel_depth_textures[1], &layers_texture }) {
        if(*texture != nullptr) {
            SDL_ReleaseGPUTexture(dev->gpu, *texture);
            *texture = nullptr;
        }
    }
    peel_width = 0;
    peel_height = 0;
}

//////////////////////////////////////////////////////////////////////
// realistic shading: a material's textures and settings, tinted if it's selected

void model_renderer::bind_material(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, draw_params const &params, int material_index, float const *tint) const
{
    gpu_material const &material = materials[material_index];
    pbr_fragment_uniforms u{};
    std::copy(tint, tint + 4, u.tint);
    u.eye[0] = params.eye.x;
    u.eye[1] = params.eye.y;
    u.eye[2] = params.eye.z;
    u.eye[3] = params.exposure;
    std::copy(material.emissive, material.emissive + 4, u.emissive);
    std::copy(material.params, material.params + 4, u.params);
    SDL_PushGPUFragmentUniformData(cmd, 0, &u, sizeof(u));
    SDL_GPUTextureSamplerBinding bindings[num_material_textures];
    for(int i = 0; i < num_material_textures; ++i) {
        bindings[i] = { material.textures[i], sampler };
    }
    SDL_BindGPUFragmentSamplers(pass, 0, bindings, num_material_textures);
}

//////////////////////////////////////////////////////////////////////
// Sort the visible transparent triangles furthest first (when the view or what's
// visible/selected changes) and upload them. Consecutive ones which look the same
// (material, selected) are drawn together

void model_renderer::update_sorted(SDL_GPUCommandBuffer *cmd, draw_params const &params, bool realistic)
{
    std::vector<step_part> const &parts = *params.parts;

    // what's visible/selected and how it's shaded, so it only gets sorted again when something changes
    uint64_t signature = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { signature = (signature ^ v) * 1099511628211ull; };
    for(step_part const &part : parts) {
        mix(part.visible ? 1 : 0);
    }
    if(params.selected_parts != nullptr) {
        for(int part : *params.selected_parts) {
            mix((uint64_t)part + 2);
        }
    }
    mix(realistic ? 7 : 11);
    mix(params.orthographic ? 13 : 17);

    bool same_view = sorted_eye.x == params.eye.x && sorted_eye.y == params.eye.y && sorted_eye.z == params.eye.z &&
                     (!params.orthographic || (sorted_forward.x == params.forward.x && sorted_forward.y == params.forward.y && sorted_forward.z == params.forward.z));
    if(sorted_valid && signature == sorted_signature && same_view) {
        return;
    }
    sorted_valid = true;
    sorted_signature = signature;
    sorted_eye = params.eye;
    sorted_forward = params.forward;

    std::vector<char> selected(parts.size(), 0);
    if(params.selected_parts != nullptr) {
        for(int part : *params.selected_parts) {
            selected[part] = 1;
        }
    }

    std::vector<std::pair<float, uint32_t>> order;
    order.reserve(transparent_triangles.size());
    for(uint32_t i = 0; i < (uint32_t)transparent_triangles.size(); ++i) {
        transparent_triangle const &triangle = transparent_triangles[i];
        if(parts[triangle.part].visible) {
            gpu::vec3 d = triangle.middle - params.eye;
            float dist = params.orthographic ? gpu::dot(d, params.forward) : (d.x * d.x + d.y * d.y + d.z * d.z);
            if(!std::isfinite(dist)) {
                dist = 0.0f;
            }
            order.emplace_back(dist, i);
        }
    }
    std::sort(order.begin(), order.end(), [](auto const &a, auto const &b) { return a.first > b.first; });

    sorted_indices.clear();
    sorted_runs.clear();
    for(auto const &[distance, i] : order) {
        transparent_triangle const &triangle = transparent_triangles[i];
        int material = realistic ? triangle.material : 0;
        bool is_selected_part = selected[triangle.part] != 0;
        if(sorted_runs.empty() || sorted_runs.back().material != material || sorted_runs.back().selected != is_selected_part) {
            sorted_runs.push_back({ (uint32_t)sorted_indices.size(), 0, material, is_selected_part });
        }
        sorted_indices.insert(sorted_indices.end(), &transparent_indices[i * 3], &transparent_indices[i * 3] + 3);
        sorted_runs.back().num_indices += 3;
    }

    if(sorted_indices.empty()) {
        return;
    }

    // cycle so the GPU can still be drawing with the old ones
    uint32_t size = (uint32_t)(sorted_indices.size() * sizeof(uint32_t));
    void *mapped = SDL_MapGPUTransferBuffer(dev->gpu, sorted_transfer_buffer, true);
    if(mapped == nullptr) {
        LOG_ERROR("SDL_MapGPUTransferBuffer failed for sorted transparency: {}", SDL_GetError());
        sorted_runs.clear();
        sorted_valid = false;
        return;
    }
    memcpy(mapped, sorted_indices.data(), size);
    SDL_UnmapGPUTransferBuffer(dev->gpu, sorted_transfer_buffer);

    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTransferBufferLocation src{ sorted_transfer_buffer, 0 };
    SDL_GPUBufferRegion dst{ sorted_index_buffer, 0, size };
    SDL_UploadToGPUBuffer(copy, &src, &dst, true);
    SDL_EndGPUCopyPass(copy);
}

//////////////////////////////////////////////////////////////////////

void model_renderer::draw_sorted(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, draw_params const &params, bool realistic) const
{
    if(sorted_runs.empty()) {
        return;
    }
    vertex_uniforms uniforms{ params.view, params.projection };
    SDL_BindGPUGraphicsPipeline(pass, realistic ? pbr_transparent_both_pipeline : transparent_both_pipeline);
    SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
    SDL_GPUBufferBinding vertices{ vertex_buffer, 0 };
    SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
    SDL_GPUBufferBinding indices{ sorted_index_buffer, 0 };
    SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);

    float const no_tint[4]{};
    for(sorted_run const &run : sorted_runs) {
        float const *tint = run.selected ? params.selection_tint : no_tint;
        if(realistic) {
            bind_material(cmd, pass, params, run.material, tint);
        } else {
            color_uniforms color;
            std::copy(tint, tint + 4, color.color);
            SDL_PushGPUFragmentUniformData(cmd, 0, &color, sizeof(color));
        }
        SDL_DrawGPUIndexedPrimitives(pass, run.num_indices, 1, run.first_index, 0, 0);
    }
}

//////////////////////////////////////////////////////////////////////
// each visible part's transparent triangles, with its tint and materials (whichever pipeline is bound)

void model_renderer::draw_transparent_parts(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, draw_params const &params, bool realistic) const
{
    float const no_tint[4]{};
    for(int part_index = 0; part_index < (int)params.parts->size(); ++part_index) {
        step_part const &part = (*params.parts)[part_index];
        if(!part.visible || part.num_transparent_indices == 0) {
            continue;
        }
        float const *tint = is_selected(params, part_index) ? params.selection_tint : no_tint;
        if(realistic) {
            for(uint32_t i = part.first_transparent_batch; i < part.first_transparent_batch + part.num_transparent_batches; ++i) {
                bind_material(cmd, pass, params, batches[i].material, tint);
                SDL_DrawGPUIndexedPrimitives(pass, batches[i].num_indices, 1, batches[i].first_index, 0, 0);
            }
        } else {
            color_uniforms color;
            std::copy(tint, tint + 4, color.color);
            SDL_PushGPUFragmentUniformData(cmd, 0, &color, sizeof(color));
            SDL_DrawGPUIndexedPrimitives(pass, part.num_transparent_indices, 1, part.first_transparent_index, 0, 0);
        }
    }
}

//////////////////////////////////////////////////////////////////////
// Edges and axes. They go on top of the transparent surfaces so they're always the same
// color (otherwise edges behind glass get washed out and look inconsistent), only opaque
// surfaces hide them. Each segment (two edge vertices) is an instance of 6 vertices

void model_renderer::draw_lines(SDL_GPUCommandBuffer *cmd, SDL_GPURenderPass *pass, draw_params const &params, SDL_GPUGraphicsPipeline *pipeline) const
{
    viewport_t const &viewport = params.viewport;

    if(params.show_edges && num_edge_vertices != 0) {
        edge_vertex_uniforms edge_vertex_data{ params.view, params.projection, { viewport.w, viewport.h, params.edge_width, 0 } };
        edge_fragment_uniforms edge{ { edge_color[0], edge_color[1], edge_color[2], edge_color[3] }, { params.edge_width, 0, 0, 0 } };
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        SDL_PushGPUVertexUniformData(cmd, 0, &edge_vertex_data, sizeof(edge_vertex_data));
        SDL_PushGPUFragmentUniformData(cmd, 0, &edge, sizeof(edge));
        SDL_GPUBufferBinding vertices{ edge_buffer, 0 };
        SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
        draw_visible(
            0,
            num_edge_vertices,
            params.parts,
            [](step_part const &part) { return std::pair{ part.first_edge_vertex, part.num_edge_vertices }; },
            [&](uint32_t first, uint32_t count) { SDL_DrawGPUPrimitives(pass, 6, count / 2, 0, first / 2); });
    }

    if(params.show_axes && axes_buffer != nullptr) {
        edge_vertex_uniforms axis_vertex_data{ params.view, params.projection, { viewport.w, viewport.h, params.axis_width, 0 } };
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        SDL_PushGPUVertexUniformData(cmd, 0, &axis_vertex_data, sizeof(axis_vertex_data));
        SDL_GPUBufferBinding vertices{ axes_buffer, 0 };
        SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
        for(int axis = 0; axis < 3; ++axis) {
            edge_fragment_uniforms axis_color{ {}, { params.axis_width, 0, 0, 0 } };
            std::copy(axis_colors[axis], axis_colors[axis] + 4, axis_color.color);
            SDL_PushGPUFragmentUniformData(cmd, 0, &axis_color, sizeof(axis_color));
            SDL_DrawGPUPrimitives(pass, 6, 1, 0, axis);
        }
    }
}

//////////////////////////////////////////////////////////////////////
// Depth peeling: the transparent surfaces a layer at a time, front to back, into
// layers_texture, which then goes over the opaque image (already in the swapchain)

void model_renderer::render_peeled(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *swapchain_texture, draw_params const &params, bool realistic)
{
    if(peel_width != target_width || peel_height != target_height) {
        create_peel_targets(target_width, target_height);
    }
    if(layers_texture == nullptr) {
        return;
    }

    viewport_t const &viewport = params.viewport;
    SDL_GPUViewport vp{ viewport.x, viewport.y, viewport.w, viewport.h, 0.0f, 1.0f };
    SDL_Rect scissor = clamped_scissor(viewport, peel_width, peel_height);
    if(scissor.w <= 0 || scissor.h <= 0) {
        return;
    }
    vertex_uniforms uniforms{ params.view, params.projection };
    SDL_GPUBufferBinding vertices{ vertex_buffer, 0 };
    SDL_GPUBufferBinding indices{ index_buffer, 0 };

    auto begin = [&](SDL_GPUColorTargetInfo const *color, SDL_GPUDepthStencilTargetInfo const *depth) {
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, color, color != nullptr ? 1 : 0, depth);
        SDL_SetGPUViewport(pass, &vp);
        SDL_SetGPUScissor(pass, &scissor);
        return pass;
    };

    auto depth_target = [](SDL_GPUTexture *texture, bool clear) {
        SDL_GPUDepthStencilTargetInfo depth{};
        depth.texture = texture;
        depth.clear_depth = 0.0f;    // reversed, 0 is far
        depth.load_op = clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
        depth.store_op = SDL_GPU_STOREOP_STORE;
        depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
        depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        depth.cycle = clear;
        return depth;
    };

    auto draw_transparent_ranges = [&](SDL_GPURenderPass *pass) {
        draw_visible(
            num_opaque_indices,
            num_indices,
            params.parts,
            [](step_part const &part) { return std::pair{ part.first_transparent_index, part.num_transparent_indices }; },
            [&](uint32_t first, uint32_t count) { SDL_DrawGPUIndexedPrimitives(pass, count, 1, first, 0, 0); });
    };

    // the opaque depth, without MSAA
    {
        SDL_GPUDepthStencilTargetInfo depth = depth_target(opaque_depth_texture, true);
        SDL_GPURenderPass *pass = begin(nullptr, &depth);
        SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
        SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);

        bool has_alpha_mask = false;
        if(realistic) {
            for(uint32_t i = 0; i < num_opaque_batches; ++i) {
                if(materials[batches[i].material].emissive[3] > 0.0f) {
                    has_alpha_mask = true;
                    break;
                }
            }
        }

        if(!has_alpha_mask) {
            SDL_BindGPUGraphicsPipeline(pass, opaque_depth_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            draw_visible(
                0,
                num_opaque_indices,
                params.parts,
                [](step_part const &part) { return std::pair{ part.first_index, part.num_indices }; },
                [&](uint32_t first, uint32_t count) { SDL_DrawGPUIndexedPrimitives(pass, count, 1, first, 0, 0); });
        } else {
            auto is_visible = [&](int part_index) { return params.parts == nullptr || (*params.parts)[part_index].visible; };

            // solid opaque batches first (no texture fetches)
            SDL_BindGPUGraphicsPipeline(pass, opaque_depth_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            uint32_t run_first = 0;
            uint32_t run_count = 0;
            auto draw_solid_run = [&]() {
                if(run_count != 0) {
                    SDL_DrawGPUIndexedPrimitives(pass, run_count, 1, run_first, 0, 0);
                    run_count = 0;
                }
            };
            for(uint32_t i = 0; i < num_opaque_batches; ++i) {
                step_batch const &batch = batches[i];
                if(!is_visible(batch.part) || materials[batch.material].emissive[3] > 0.0f) {
                    continue;
                }
                if(run_count != 0 && batch.first_index == run_first + run_count) {
                    run_count += batch.num_indices;
                } else {
                    draw_solid_run();
                    run_first = batch.first_index;
                    run_count = batch.num_indices;
                }
            }
            draw_solid_run();

            // alpha-masked opaque batches (discard cutout pixels so transparent surfaces behind them stay visible)
            SDL_BindGPUGraphicsPipeline(pass, pbr_opaque_depth_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            for(uint32_t i = 0; i < num_opaque_batches; ++i) {
                step_batch const &batch = batches[i];
                float cutoff = materials[batch.material].emissive[3];
                if(!is_visible(batch.part) || cutoff <= 0.0f) {
                    continue;
                }
                float alpha_params[4] = { cutoff, 0, 0, 0 };
                SDL_PushGPUFragmentUniformData(cmd, 0, alpha_params, sizeof(alpha_params));
                SDL_GPUTextureSamplerBinding binding{ materials[batch.material].textures[0], sampler };
                SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
                SDL_DrawGPUIndexedPrimitives(pass, batch.num_indices, 1, batch.first_index, 0, 0);
            }
        }
        SDL_EndGPURenderPass(pass);
    }

    int layers = std::clamp(params.peel_layers, 1, 32);
    for(int layer = 0; layer < layers; ++layer) {

        SDL_GPUTexture *layer_depth = peel_depth_textures[layer % 2];
        SDL_GPUTexture *previous_depth = layer == 0 ? opaque_depth_texture : peel_depth_textures[(layer + 1) % 2];

        // the nearest surfaces behind the previous layer
        {
            SDL_GPUDepthStencilTargetInfo depth = depth_target(layer_depth, true);
            SDL_GPURenderPass *pass = begin(nullptr, &depth);
            SDL_BindGPUGraphicsPipeline(pass, realistic ? pbr_peel_depth_pipeline : peel_depth_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            peel_uniforms peel{ { layer == 0 ? 1.0f : 0.0f, 0, 0, 0 } };
            SDL_PushGPUFragmentUniformData(cmd, 0, &peel, sizeof(peel));
            SDL_GPUTextureSamplerBinding samplers[2] = { { previous_depth, point_sampler }, { opaque_depth_texture, point_sampler } };
            SDL_BindGPUFragmentSamplers(pass, 0, samplers, 2);
            SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
            SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);
            draw_transparent_ranges(pass);
            SDL_EndGPURenderPass(pass);
        }

        // their color, under the layers so far
        {
            SDL_GPUColorTargetInfo color{};
            color.texture = layers_texture;
            color.clear_color = { 0, 0, 0, 0 };
            color.load_op = layer == 0 ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
            color.store_op = SDL_GPU_STOREOP_STORE;
            color.cycle = layer == 0;
            SDL_GPUDepthStencilTargetInfo depth = depth_target(layer_depth, false);
            SDL_GPURenderPass *pass = begin(&color, &depth);
            SDL_BindGPUGraphicsPipeline(pass, realistic ? pbr_peel_color_pipeline : peel_color_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
            SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);
            draw_transparent_parts(cmd, pass, params, realistic);
            SDL_EndGPURenderPass(pass);
        }
    }

    // over the opaque image
    {
        SDL_GPUColorTargetInfo color{};
        color.texture = swapchain_texture;
        color.load_op = SDL_GPU_LOADOP_LOAD;
        color.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass *pass = begin(&color, nullptr);
        SDL_BindGPUGraphicsPipeline(pass, composite_pipeline);
        SDL_GPUTextureSamplerBinding binding{ layers_texture, point_sampler };
        SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
        SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
        SDL_EndGPURenderPass(pass);
    }

    // edges and axes on top, hidden by the opaque surfaces
    if(params.show_edges || params.show_axes) {
        SDL_GPUColorTargetInfo color{};
        color.texture = swapchain_texture;
        color.load_op = SDL_GPU_LOADOP_LOAD;
        color.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPUDepthStencilTargetInfo depth = depth_target(opaque_depth_texture, false);
        depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
        SDL_GPURenderPass *pass = begin(&color, &depth);
        draw_lines(cmd, pass, params, edge_overlay_pipeline);
        SDL_EndGPURenderPass(pass);
    }
}

//////////////////////////////////////////////////////////////////////

void model_renderer::render(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *swapchain_texture, uint32_t width, uint32_t height, draw_params const &params)
{
    viewport_t const &viewport = params.viewport;
    float const *background = params.background;

    if(width != target_width || height != target_height) {
        create_targets(width, height);
    }

    SDL_Rect scissor = clamped_scissor(viewport, width, height);
    bool targets_ok = depth_texture != nullptr && (sample_count == SDL_GPU_SAMPLECOUNT_1 || msaa_texture != nullptr);
    bool pipelines_ok = mesh_pipeline != nullptr && pbr_pipeline != nullptr && edge_pipeline != nullptr && grid_pipeline != nullptr &&
                        transparent_back_pipeline != nullptr && transparent_front_pipeline != nullptr && transparent_both_pipeline != nullptr &&
                        pbr_transparent_back_pipeline != nullptr && pbr_transparent_front_pipeline != nullptr && pbr_transparent_both_pipeline != nullptr;
    bool drawing = has_model() && targets_ok && pipelines_ok && viewport.w >= 1 && viewport.h >= 1 && scissor.w > 0 && scissor.h > 0;
    bool realistic = params.realistic && !materials.empty();

    // how to do the transparent parts, if there are any
    int transparency = transparency_none;
    if(drawing && num_indices > num_opaque_indices && params.parts != nullptr) {
        transparency = params.transparency;
        if(transparency == transparency_peeled && !peel_supported) {
            transparency = transparency_sorted;
        }
        if(transparency == transparency_sorted && (sorted_index_buffer == nullptr || sorted_transfer_buffer == nullptr)) {
            transparency = transparency_none;
        }
    }
    if(transparency == transparency_sorted) {
        update_sorted(cmd, params, realistic);    // a copy pass, so before the render pass
    }
    bool peeling = transparency == transparency_peeled &&
                   std::any_of(params.parts->begin(), params.parts->end(), [](step_part const &part) { return part.visible && part.num_transparent_indices != 0; });

    bool msaa = targets_ok && msaa_texture != nullptr;

    SDL_GPUColorTargetInfo color{};
    color.clear_color = { background[0], background[1], background[2], 1.0f };
    color.load_op = SDL_GPU_LOADOP_CLEAR;
    if(msaa) {
        color.texture = msaa_texture;
        color.store_op = SDL_GPU_STOREOP_RESOLVE;
        color.resolve_texture = swapchain_texture;
        color.cycle = true;
    } else {
        color.texture = swapchain_texture;
        color.store_op = SDL_GPU_STOREOP_STORE;
    }

    SDL_GPUDepthStencilTargetInfo depth{};
    depth.texture = depth_texture;
    depth.clear_depth = 0.0f;    // reversed, 0 is far
    depth.load_op = SDL_GPU_LOADOP_CLEAR;
    depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
    depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
    depth.cycle = true;

    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &color, 1, targets_ok ? &depth : nullptr);

    if(drawing) {

        SDL_GPUViewport vp{ viewport.x, viewport.y, viewport.w, viewport.h, 0.0f, 1.0f };
        SDL_SetGPUViewport(pass, &vp);
        SDL_SetGPUScissor(pass, &scissor);

        vertex_uniforms uniforms{ params.view, params.projection };

        auto is_visible = [&](int part_index) { return params.parts == nullptr || (*params.parts)[part_index].visible; };

        float const no_tint[4]{};

        if(num_indices != 0 && realistic) {
            SDL_BindGPUGraphicsPipeline(pass, pbr_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            SDL_GPUBufferBinding vertices{ vertex_buffer, 0 };
            SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
            SDL_GPUBufferBinding indices{ index_buffer, 0 };
            SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);

            // consecutive batches with the same material are drawn together
            uint32_t run_first = 0;
            uint32_t run_count = 0;
            int run_material = 0;
            auto draw_run = [&]() {
                if(run_count != 0) {
                    bind_material(cmd, pass, params, run_material, no_tint);
                    SDL_DrawGPUIndexedPrimitives(pass, run_count, 1, run_first, 0, 0);
                    run_count = 0;
                }
            };
            for(uint32_t i = 0; i < num_opaque_batches; ++i) {
                step_batch const &batch = batches[i];
                if(!is_visible(batch.part)) {
                    continue;
                }
                if(run_count != 0 && batch.material == run_material && batch.first_index == run_first + run_count) {
                    run_count += batch.num_indices;
                } else {
                    draw_run();
                    run_first = batch.first_index;
                    run_count = batch.num_indices;
                    run_material = batch.material;
                }
            }
            draw_run();

            // selected parts again on top, tinted
            if(params.parts != nullptr && params.selected_parts != nullptr) {
                for(int part_index : *params.selected_parts) {
                    step_part const &part = (*params.parts)[part_index];
                    if(part.visible) {
                        for(uint32_t i = part.first_batch; i < part.first_batch + part.num_batches; ++i) {
                            bind_material(cmd, pass, params, batches[i].material, params.selection_tint);
                            SDL_DrawGPUIndexedPrimitives(pass, batches[i].num_indices, 1, batches[i].first_index, 0, 0);
                        }
                    }
                }
            }
        } else if(num_indices != 0) {
            SDL_BindGPUGraphicsPipeline(pass, mesh_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
            SDL_GPUBufferBinding vertices{ vertex_buffer, 0 };
            SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
            SDL_GPUBufferBinding indices{ index_buffer, 0 };
            SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);

            color_uniforms untinted{};
            SDL_PushGPUFragmentUniformData(cmd, 0, &untinted, sizeof(untinted));
            draw_visible(
                0,
                num_opaque_indices,
                params.parts,
                [](step_part const &part) { return std::pair{ part.first_index, part.num_indices }; },
                [&](uint32_t first, uint32_t count) { SDL_DrawGPUIndexedPrimitives(pass, count, 1, first, 0, 0); });

            // selected parts again on top, tinted
            if(params.parts != nullptr && params.selected_parts != nullptr && !params.selected_parts->empty()) {
                color_uniforms tint;
                std::copy(params.selection_tint, params.selection_tint + 4, tint.color);
                SDL_PushGPUFragmentUniformData(cmd, 0, &tint, sizeof(tint));
                for(int part_index : *params.selected_parts) {
                    step_part const &part = (*params.parts)[part_index];
                    if(part.visible && part.num_indices != 0) {
                        SDL_DrawGPUIndexedPrimitives(pass, part.num_indices, 1, part.first_index, 0, 0);
                    }
                }
            }
        }

        // grid, transparent parts blend over it
        if(params.show_grid && grid_buffer != nullptr) {
            grid_vertex_uniforms grid_vertex_data{ params.view, params.projection, {} };
            std::copy(params.grid_plane, params.grid_plane + 4, grid_vertex_data.plane);
            grid_fragment_uniforms grid_fragment_data{};
            std::copy(params.grid_color, params.grid_color + 4, grid_fragment_data.color);
            std::copy(params.grid_lines, params.grid_lines + 4, grid_fragment_data.lines);
            std::copy(&params.grid_offsets[0][0], &params.grid_offsets[0][0] + draw_params::grid_levels * 2, grid_fragment_data.offsets);
            SDL_BindGPUGraphicsPipeline(pass, grid_pipeline);
            SDL_PushGPUVertexUniformData(cmd, 0, &grid_vertex_data, sizeof(grid_vertex_data));
            SDL_PushGPUFragmentUniformData(cmd, 0, &grid_fragment_data, sizeof(grid_fragment_data));
            SDL_GPUBufferBinding vertices{ grid_buffer, 0 };
            SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
            SDL_DrawGPUPrimitives(pass, 4, 1, 0, 0);
        }

        if(transparency == transparency_sorted) {
            draw_sorted(cmd, pass, params, realistic);
        } else if(transparency == transparency_none) {

            // transparent parts, furthest first, each one back faces then front faces
            std::vector<std::pair<float, int>> order;
            if(params.parts != nullptr) {
                for(int i = 0; i < (int)params.parts->size(); ++i) {
                    step_part const &part = (*params.parts)[i];
                    if(part.visible && part.num_transparent_indices != 0) {
                        gpu::vec3 middle = (part.bounds_min + part.bounds_max) * 0.5f;
                        gpu::vec3 d = middle - params.eye;
                        float dist = params.orthographic ? gpu::dot(d, params.forward) : (d.x * d.x + d.y * d.y + d.z * d.z);
                        if(!std::isfinite(dist)) {
                            dist = 0.0f;
                        }
                        order.emplace_back(dist, i);
                    }
                }
            }
            std::sort(order.begin(), order.end(), [](auto const &a, auto const &b) { return a.first > b.first; });

            SDL_GPUBufferBinding vertices{ vertex_buffer, 0 };
            SDL_GPUBufferBinding indices{ index_buffer, 0 };

            SDL_GPUGraphicsPipeline *back_pipeline = realistic ? pbr_transparent_back_pipeline : transparent_back_pipeline;
            SDL_GPUGraphicsPipeline *front_pipeline = realistic ? pbr_transparent_front_pipeline : transparent_front_pipeline;

            for(auto const &[distance, part_index] : order) {
                step_part const &part = (*params.parts)[part_index];
                float const *tint = is_selected(params, part_index) ? params.selection_tint : no_tint;
                for(SDL_GPUGraphicsPipeline *pipeline : { back_pipeline, front_pipeline }) {
                    SDL_BindGPUGraphicsPipeline(pass, pipeline);
                    SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
                    SDL_BindGPUVertexBuffers(pass, 0, &vertices, 1);
                    SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);
                    if(realistic) {
                        for(uint32_t i = part.first_transparent_batch; i < part.first_transparent_batch + part.num_transparent_batches; ++i) {
                            bind_material(cmd, pass, params, batches[i].material, tint);
                            SDL_DrawGPUIndexedPrimitives(pass, batches[i].num_indices, 1, batches[i].first_index, 0, 0);
                        }
                    } else {
                        color_uniforms part_tint;
                        std::copy(tint, tint + 4, part_tint.color);
                        SDL_PushGPUFragmentUniformData(cmd, 0, &part_tint, sizeof(part_tint));
                        SDL_DrawGPUIndexedPrimitives(pass, part.num_transparent_indices, 1, part.first_transparent_index, 0, 0);
                    }
                }
            }
        }

        // depth peeling draws them after the layers
        if(!peeling) {
            draw_lines(cmd, pass, params, edge_pipeline);
        }
    }

    SDL_EndGPURenderPass(pass);

    if(peeling) {
        render_peeled(cmd, swapchain_texture, params, realistic);
    }
}
