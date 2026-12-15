// Depth only with alpha mask discard (for depth peeling opaque pass)

#include <metal_stdlib>
using namespace metal;

struct Uniforms
{
    float4 alpha_params;    // x = alpha cutoff
};

struct PSInput
{
    float4 pos [[position]];
    float3 world_pos;
    float3 normal;
    float2 uv;
    float4 color;
};

fragment void main0(
    PSInput in [[stage_in]],
    constant Uniforms& u [[buffer(0)]],
    texture2d<float> base_color_texture [[texture(0)]],
    sampler base_color_sampler [[sampler(0)]])
{
    float alpha = in.color.a * base_color_texture.sample(base_color_sampler, in.uv).a;
    if(alpha < u.alpha_params.x) {
        discard_fragment();
    }
}
