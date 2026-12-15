// Depth only with alpha mask discard (for depth peeling opaque pass)

cbuffer Uniforms : register(b0, space3)
{
    float4 alpha_params;    // x = alpha cutoff
};

[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] Texture2D<float4> base_color_texture : register(t0, space2);
[[vk::combinedImageSampler]] [[vk::binding(0, 2)]] SamplerState base_color_sampler : register(s0, space2);

struct PSInput
{
    float4 pos : SV_Position;
    float3 world_pos : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float2 uv : TEXCOORD2;
    float4 color : TEXCOORD3;
};

void main(PSInput input)
{
    float alpha = input.color.a * base_color_texture.Sample(base_color_sampler, input.uv).a;
    if(alpha < alpha_params.x) {
        discard;
    }
}
