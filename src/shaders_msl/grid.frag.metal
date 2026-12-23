// Grid fragment shader - adaptive antialiased lines fading out with distance
//
// The spacing is a power of 10 times the base spacing, picked per pixel so the cells are
// a sensible size on the screen. Every 10th line is a major line. Zooming out, the minor
// lines fade away and the major lines become the minor ones, so it changes smoothly

#include <metal_stdlib>
using namespace metal;

struct Uniforms
{
    float4 color;
    float4 grid;          // x = spacing of level 0, y = biggest minor cell in pixels, z = radius where it's gone, w = unused
    float4 offsets[6];    // where the lines are for levels 0..11 (two per float4), in cells
};

struct PSInput
{
    float4 pos [[position]];
    float2 plane_pos;    // relative to the middle of the grid
};

constant int num_levels = 12;
constant float minor_alpha = 0.5;

static float2 level_offset(constant Uniforms& u, int level)
{
    float4 o = u.offsets[level >> 1];
    return (level & 1) != 0 ? o.zw : o.xy;
}

// 1 on a line, 0 away from it (about a pixel wide), fades out when the cells get too small to see
// width is the size of a pixel in cells
static float lines(float2 coord, float2 width)
{
    float2 g = abs(fract(coord - 0.5) - 0.5) / width;
    float line_alpha = 1.0 - min(min(g.x, g.y), 1.0);
    return line_alpha * (1.0 - smoothstep(0.15, 0.5, max(width.x, width.y)));
}

static float level_lines(constant Uniforms& u, float2 p, float2 pixel, int level, float spacing)
{
    return lines(p / spacing + level_offset(u, level), pixel / spacing);
}

fragment float4 main0(
    PSInput in [[stage_in]],
    constant Uniforms& u [[buffer(0)]])
{
    float2 p = in.plane_pos;
    float2 pixel = fwidth(p);

    // size of a pixel on the plane, the bigger way if it's at an angle
    float2 dx = dfdx(p);
    float2 dy = dfdy(p);
    float pixel_size = max(length(float2(dx.x, dy.x)), length(float2(dx.y, dy.y)));

    // level 0 lines are grid.y pixels apart at lod 0 and fade out as lod goes up to 1
    float lod = clamp(log10(max(pixel_size, 1e-30) * u.grid.y / u.grid.x), 0.0, float(num_levels - 2) - 0.001);
    float level = floor(lod);
    float t = lod - level;
    int l = int(level);
    float spacing = u.grid.x * pow(10.0, level);

    float fine = level_lines(u, p, pixel, l, spacing);
    float middle = level_lines(u, p, pixel, l + 1, spacing * 10.0);
    float coarse = level_lines(u, p, pixel, l + 2, spacing * 100.0);
    float alpha = max(max(fine * minor_alpha * (1.0 - t), middle * mix(1.0, minor_alpha, t)), coarse);

    float distance_fade = 1.0 - smoothstep(u.grid.z * 0.4, u.grid.z, length(p));
    return float4(u.color.rgb, u.color.a * alpha * distance_fade);
}
