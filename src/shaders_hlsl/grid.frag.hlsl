// Grid fragment shader - adaptive antialiased lines fading out with distance
//
// The spacing is a power of 10 times the base spacing, picked per pixel so the cells are
// a sensible size on the screen. Every 10th line is a major line. Zooming out, the minor
// lines fade away and the major lines become the minor ones, so it changes smoothly

cbuffer Uniforms : register(b0, space3)
{
    float4 color;
    float4 grid;          // x = spacing of level 0, y = biggest minor cell in pixels, z = radius where it's gone, w = unused
    float4 offsets[6];    // where the lines are for levels 0..11 (two per float4), in cells
};

struct PSInput
{
    float4 pos : SV_Position;
    float2 plane_pos : TEXCOORD0;    // relative to the middle of the grid
};

static const int num_levels = 12;
static const float minor_alpha = 0.5f;

float2 level_offset(int level)
{
    float4 o = offsets[level >> 1];
    return (level & 1) != 0 ? o.zw : o.xy;
}

// 1 on a line, 0 away from it (about a pixel wide), fades out when the cells get too small to see
// width is the size of a pixel in cells
float lines(float2 coord, float2 width)
{
    float2 g = abs(frac(coord - 0.5f) - 0.5f) / width;
    float line_alpha = 1.0f - min(min(g.x, g.y), 1.0f);
    return line_alpha * (1.0f - smoothstep(0.15f, 0.5f, max(width.x, width.y)));
}

float level_lines(float2 p, float2 pixel, int level, float spacing)
{
    return lines(p / spacing + level_offset(level), pixel / spacing);
}

float4 main(PSInput input) : SV_Target
{
    float2 p = input.plane_pos;
    float2 pixel = fwidth(p);

    // size of a pixel on the plane, the bigger way if it's at an angle
    float2 dx = ddx(p);
    float2 dy = ddy(p);
    float pixel_size = max(length(float2(dx.x, dy.x)), length(float2(dx.y, dy.y)));

    // level 0 lines are grid.y pixels apart at lod 0 and fade out as lod goes up to 1
    float lod = clamp(log10(max(pixel_size, 1e-30f) * grid.y / grid.x), 0.0f, (float)(num_levels - 2) - 0.001f);
    float level = floor(lod);
    float t = lod - level;
    int l = (int)level;
    float spacing = grid.x * pow(10.0f, level);

    float fine = level_lines(p, pixel, l, spacing);
    float middle = level_lines(p, pixel, l + 1, spacing * 10.0f);
    float coarse = level_lines(p, pixel, l + 2, spacing * 100.0f);
    float alpha = max(max(fine * minor_alpha * (1.0f - t), middle * lerp(1.0f, minor_alpha, t)), coarse);

    float distance_fade = 1.0f - smoothstep(grid.z * 0.4f, grid.z, length(p));
    return float4(color.rgb, color.a * alpha * distance_fade);
}
