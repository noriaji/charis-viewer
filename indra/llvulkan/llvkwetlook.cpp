/**
 * @file llvkwetlook.cpp
 * @brief Wet look (wet ground and puddles) recorded directly in Vulkan
 *        (research/120 section 6).
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Charis Viewer Source Code
 * Copyright (C) 2026, Charis Viewer contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 * $/LicenseInfo$
 */

#include "linden_common.h"

#include "llvkwetlook.h"

#include "llrhiskinsss.h"
#include "llrhiwetlook.h"
#include "llvkshader.h"
#include "llvkfullscreen.h"
#include "llvkrain.h"
#include "llvksnow.h"
#include "llvktracker.h"

#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

const char* const LLVKWetLook::SNOW_NOISE_GLSL = R"GLSL(
// The snow noise (research/403 section 4.1): the same one the wet look paints the snow with and the
// snow's heights are shaped by. WORLD_PERIOD (LLRHI::WET_LOOK_WORLD_PERIOD), the lattice hash and its
// wrapping, the noise's constants and octaves: snowNoise(world) is 0..1. In front
// of the wet look's compute shader (llvkwetlook.cpp) and the snow's ring pass (llvksnow.cpp), so that the
// paint and the mesh agree and the noise is written once.
const float WORLD_PERIOD = 4096.0;

uint hash(uvec2 q, uint seed)
{
    uint h = q.x * 0x8da6b343u ^ q.y * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

// A lattice cell's coordinates wrapped at period cells.
uvec2 wrapCell(vec2 cell, float period)
{
    return uvec2(mod(cell, period));
}

// The noise: three octaves of gradient noise (fix-round81: value noise on a
// 4 m square lattice, with a 0.5 m one on the same lines, showed the lattice
// as soft square blocks). Each octave's lattice is turned by the whole-number
// matrix (x, -y; y, x) of its SNOW_TURN_*, so no two share their lines and
// none runs along the world axes, and it stays seamless where the world
// wraps (every SNOW_CELL_* divides WORLD_PERIOD). The size of a drift is the
// cell divided by the turn's length: about 3.6 m, 0.9 m and 0.2 m.
const float SNOW_CELL_LARGE = 8.0;      // m: the drifts across the ground
const float SNOW_CELL_MID = 2.0;        // m: their ragged outline
const float SNOW_CELL_SMALL = 1.0;      // m: the small bumps underfoot
const vec2 SNOW_TURN_LARGE = vec2(2.0, 1.0);    // 26.6 degrees, length 2.24
const vec2 SNOW_TURN_MID = vec2(1.0, 2.0);      // 63.4 degrees, length 2.24
const vec2 SNOW_TURN_SMALL = vec2(3.0, 4.0);    // 53.1 degrees, length 5
const float SNOW_LARGE_SHARE = 0.55;    // each octave's weight (the small one takes the rest)
const float SNOW_MID_SHARE = 0.3;
const float SNOW_NOISE_CONTRAST = 2.0;  // the summed noise (about -0.3..0.3) to 0..1 around 0.5
// The lattice moved off the world's origin (lattice units; any fraction).
const vec2 SNOW_LATTICE_OFFSET = vec2(0.37, 0.71);
// How the noise cuts the cover into patches: snow where
// cover * face * SNOW_THICKNESS > (1 - noise) * SNOW_RAGGED, so a thin cover
// shows only on the noise's highs and a deep one everywhere; it fades in over
// SNOW_EDGE of that difference (wider: softer, hazier edges).
const float SNOW_THICKNESS = 1.6;
const float SNOW_RAGGED = 0.8;
const float SNOW_EDGE = 0.35;

// A lattice point's gradient, each component -1..1.
vec2 gradientAt(uvec2 q, uint seed)
{
    uint h = hash(q, seed);
    return vec2(float(h & 0xffffu), float(h >> 16)) * (2.0 / 65535.0) - 1.0;
}

// Gradient noise (Perlin) at q (lattice units), the lattice wrapped at
// period cells: x is the value, mostly within -0.4..0.4 (at most about
// -1..1), 0 at the lattice points, smooth (quintic) between them, with no flat
// plateau at a lattice point to show its grid; yz its slope per lattice unit,
// worked out exactly from the same corners (no extra samples).
vec3 gradientNoise(vec2 q, float period, uint seed)
{
    vec2 i = floor(q);
    vec2 f = q - i;
    vec2 s = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 ds = 30.0 * f * f * (f - 1.0) * (f - 1.0);
    vec2 ga = gradientAt(wrapCell(i, period), seed);
    vec2 gb = gradientAt(wrapCell(i + vec2(1.0, 0.0), period), seed);
    vec2 gc = gradientAt(wrapCell(i + vec2(0.0, 1.0), period), seed);
    vec2 gd = gradientAt(wrapCell(i + vec2(1.0, 1.0), period), seed);
    float a = dot(ga, f);
    float b = dot(gb, f - vec2(1.0, 0.0));
    float c = dot(gc, f - vec2(0.0, 1.0));
    float d = dot(gd, f - vec2(1.0, 1.0));
    float ab = mix(a, b, s.x);
    float cd = mix(c, d, s.x);
    vec2 slope = mix(mix(ga, gb, s.x), mix(gc, gd, s.x), s.y) +
                 ds * vec2(mix(b - a, d - c, s.y), cd - ab);
    return vec3(mix(ab, cd, s.y), slope);
}

// One octave of the snow's noise at world xy: the lattice of cell m turned by
// (turn.x, -turn.y; turn.y, turn.x). A step of WORLD_PERIOD in world x or y
// moves q by whole multiples of the period, so the wrap leaves no seam.
// x: the value, yz: its slope per metre of world xy.
vec3 snowOctave(vec2 world, float cell, vec2 turn, uint seed)
{
    vec2 turned = vec2(turn.x * world.x - turn.y * world.y, turn.y * world.x + turn.x * world.y);
    vec3 g = gradientNoise(turned / cell + SNOW_LATTICE_OFFSET, WORLD_PERIOD / cell, seed);
    // The turn's transpose takes the slope back to world axes.
    return vec3(g.x, vec2(turn.x * g.y + turn.y * g.z, turn.x * g.z - turn.y * g.y) / cell);
}

// The snow's noise at world xy, 0..1 (mostly 0.1..0.9, around 0.5).
float snowNoise(vec2 world)
{
    vec3 sum = SNOW_LARGE_SHARE * snowOctave(world, SNOW_CELL_LARGE, SNOW_TURN_LARGE, 3u) +
               SNOW_MID_SHARE * snowOctave(world, SNOW_CELL_MID, SNOW_TURN_MID, 4u) +
               (1.0 - SNOW_LARGE_SHARE - SNOW_MID_SHARE) * snowOctave(world, SNOW_CELL_SMALL, SNOW_TURN_SMALL, 5u);
    return clamp(0.5 + SNOW_NOISE_CONTRAST * sum.x, 0.0, 1.0);
}
)GLSL";

const char* const LLVKWetLook::SNOW_LOOK_GLSL = R"GLSL(
// The snow's look (research/403 section 4.5): shared by the wet look's paint and the snow's mesh.
const float SNOW_FLAT_LOW = 0.35;       // N.up from which snow settles ...
const float SNOW_FLAT_HIGH = 0.95;      // ... and where it settles fully
// Fresh snow: bright, a little blue, matte. PBR: roughness SNOW_ROUGHNESS, no metal.
const vec3 SNOW_ALBEDO = vec3(0.82, 0.86, 0.92);    // linear
const float SNOW_ROUGHNESS = 0.8;
// globalF.glsl's encodeNormal (the eye-space normal into the G-buffer's two channels).
vec2 encodeNormal(vec3 n)
{
    float f = sqrt(max(8.0 * n.z + 8.0, 1e-6));
    return n.xy / f + 0.5;
}
)GLSL";

namespace
{
    // ------------------------------------------------------------------
    // Shaders

    // The compute pass (LLRHI::WetLookCompute): the G-buffer as the official
    // lighting will read it (softenLightF.glsl, gbufferUtil.glsl), made wet,
    // into the three attachments of the copy target. Pixels that are not
    // lit by the sun (the sky, HDRI, no atmospherics) are copied as they are.
    // In seven parts: this head, the overhead map's lookup (LLVKRain::OVERHEAD_GLSL), the snow noise (LLVKWetLook::SNOW_NOISE_GLSL), the snow's look
    // (SNOW_LOOK_GLSL), the snow's top (LLVKSnow::TOP_GLSL), the glints' grid constants (glintConstants()), the rain drops' life (rippleConstants()), the body.
    const char* const COMPUTE_HEAD = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform WetLookCompute
{
    mat4 inverse_projection;    // clip -> eye
    mat4 eye_to_world;          // eye -> world (agent coordinates plus the wrapped offset)
    mat4 to_map;                // eye -> the overhead map's clip space (research/120 section 8)
    vec4 up;                    // xyz: world up in eye space
    vec4 wet;                   // x: film, y: darkening share, z: puddle coverage, w: ripple tilt
    vec4 map_info;              // x: 1 with a map, y: cover bias (clip z), w: edge fade (clip)
    vec4 map_info2;             // xy: the map's depth to ndc, z: normal offset (m)
    vec4 map_shift;             // xy: clip per metre of height, towards where the rain comes from
    vec2 depth_to_ndc;          // ndc z = depth * x + y
    ivec2 size;                 // the target's size (the G-buffer's too)
    float time;                 // s, wrapped
    float ripple_rate;          // how dense the drops are (drops per square metre in each cycle: RIPPLE_DROPS_PER_RATE_SQUARED times this squared, at most RIPPLE_LAYERS)
    float soaked;               // 0..1: how much of the film is falling rain's
    float water_height;         // world z of the water: nothing below it is made wet
    vec4 snow;                  // x: snow cover, y: window pixels per pixel (a snapshot's, for the rain's rings; z, w: unused)
    vec4 look;                  // x: puddle reflection 0..1, y: surface wobble 0..1
    vec4 wave_offset;           // m: where the wobble's two octaves have drifted to (xy the large one, zw the small), kept by the CPU
    vec4 snow_ring[3];          // the snow's top (LLRHI::SnowTop): each ring's xy origin (agent m), z cell (m), w cells across
    vec4 snow_base_box;         // the top's base T's box
    vec4 snow_offset;           // xy: agent -> world xy (eye_to_world's offset), z: 1 with a top (the snow's mesh drawn)
    vec4 glint;                 // x: 1 to work the snow's glints out (PlusSnowGlint above 0), y: twice the setting's cell size in pixels (the finer level's cells are y/2 to y pixels, the next one's y to 2y), z: window pixels per pixel (a snapshot), w: a point's radius in pixels
    vec4 glint_light;           // xyz: the sun's (or the moon's) direction in eye space, unit length, towards it
    vec4 glint_local;           // xy: the eye's world xy minus the glints' origin (m), zw: that origin in the coarsest level's cells (whole numbers)
} u;

layout(set = 0, binding = 1) uniform sampler2D scene_depth;
layout(set = 0, binding = 2) uniform sampler2D diffuse_map;
layout(set = 0, binding = 3) uniform sampler2D specular_map;
layout(set = 0, binding = 4) uniform sampler2D normal_map;
layout(set = 0, binding = 5) uniform sampler2D overhead_map;
layout(set = 0, binding = 6) uniform sampler2D snow_atlas;
layout(set = 0, binding = 7) uniform sampler2D snow_base;

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) out vec4 out_normal;
)GLSL";

    const char* const COMPUTE_BODY = R"GLSL(
const float PI = 3.14159265;

// The G-buffer flags (llshadermgr.cpp: GBUFFER_FLAG_*, GET_GBUFFER_FLAG).
const float FLAG_HAS_ATMOS = 0.34;
const float FLAG_HAS_PBR = 0.67;
const float FLAG_TOLERANCE = 0.1;

// The water film by how a surface faces: all of it facing up from UP_FULL
// (N.up), WALL_SHARE on a vertical wall, none on faces turned down by
// UNDERSIDE_FADE or more.
const float UP_FULL = 0.7;
const float WALL_SHARE = 0.35;
const float UNDERSIDE_FADE = 0.5;
// Falling rain (u.soaked) wets walls more: they take this share instead.
const float RAIN_WALL_SHARE = 0.75;

// Darker and more saturated where water soaks in (Lagarde, "Water drop 3b -
// Physically based wet surfaces", 2013): porous (rough) surfaces most,
// sealed ones (glossy, metal) only by SEALED_SHARE.
const float WET_DARKEN = 0.45;          // the base colour of a soaked porous surface, times
const float WET_SATURATION = 0.35;      // its saturation raised by this share
const float POROUS_LOW = 0.15;          // PBR roughness from which a surface soaks up water
const float POROUS_HIGH = 0.6;          // ... up to which it soaks up more
const float SEALED_SHARE = 0.15;

// Glossier: a soaked surface's PBR roughness goes down to FILM_ROUGHNESS,
// still water's to PUDDLE_ROUGHNESS. Legacy materials (specular colour and
// gloss as stored, sRGB; environment intensity) rise to at least these.
const float FILM_ROUGHNESS = 0.3;
const float PUDDLE_ROUGHNESS = 0.03;
const float LEGACY_FILM_SPECULAR = 0.25;
const float LEGACY_FILM_GLOSS = 0.6;
const float LEGACY_FILM_ENV = 0.08;
const float LEGACY_PUDDLE_SPECULAR = 0.6;
const float LEGACY_PUDDLE_GLOSS = 0.95;
const float LEGACY_PUDDLE_ENV = 0.45;
// Clearer puddles (research/400, u.look.x 0..1): the ground under water goes
// darker (the reflection stands out against it) and legacy materials mirror
// more. At 0 these are the values above; at 0.8 (the default): the darkening 0.25, the legacy environment
// intensity 0.89 and specular 0.90.
const float PUDDLE_DARKEN_MAX = 0.2;            // WET_DARKEN falls to this under a puddle at 1
const float LEGACY_PUDDLE_SPECULAR_MAX = 0.98;
const float LEGACY_PUDDLE_ENV_MAX = 1.0;     // the G-buffer's channel is UNORM: no more than 1
// Under falling rain (u.soaked) a surface facing up carries a thin sheet of
// water: its film goes glossier still, between the after-rain film above
// and a puddle. Walls keep the after-rain film's values.
const float RAIN_FILM_ROUGHNESS = 0.15;
const float LEGACY_RAIN_FILM_SPECULAR = 0.3;
const float LEGACY_RAIN_FILM_GLOSS = 0.8;
const float LEGACY_RAIN_FILM_ENV = 0.2;

// Puddles: where two octaves of value noise in world xy rise above a level
// (lower with more coverage), on ground flat enough to hold water. Every
// cell size divides WORLD_PERIOD (LLRHI::WET_LOOK_WORLD_PERIOD).
const float PUDDLE_CELL_LARGE = 8.0;    // m
const float PUDDLE_CELL_SMALL = 2.0;    // m
const float PUDDLE_LARGE_SHARE = 0.65;
const float PUDDLE_LEVEL_FEW = 0.78;    // the noise level above which there is water, at coverage 0+
const float PUDDLE_LEVEL_MANY = 0.42;   // ... at coverage 1 (about half the flat ground)
const float PUDDLE_EDGE = 0.035;        // noise units from the dry edge to water
const float DAMP_RING = 0.12;           // noise units below the edge where the ground is soaked
const float DRY_PATCH_SHARE = 0.75;     // the film on flat ground far from any puddle, times
// Low coverage (u.wet.z) makes the few puddles shallow too, so they come and
// go smoothly as the rain fills them and they dry, not all at once.
const float PUDDLE_FADE_IN = 0.1;
// Below the water nothing is wet (the bed, what stands in it); the wetness
// fades in over this much (m) below the waterline.
const float WATERLINE_FADE = 0.15;
const float LEVEL_LOW = 0.94;           // the geometry's N.up from which water gathers
const float LEVEL_HIGH = 0.985;

// Rain ripples on the puddles (research/422): in each RIPPLE_CELL square a drop
// sends out a packet of fine concentric waves (as a real puddle's rings: 4..10 waves),
// spreading at the same speed whatever the rain (RIPPLE_LIFE); the rain's strength
// (u.ripple_rate) changes how many drops there are, not how fast the rings
// spread. Each drop differs in size, wavelength and strength. They fade as they
// grow; RIPPLE_LAYERS layers of cells, offset.
const float RIPPLE_CELL = 1.0;          // m (divides WORLD_PERIOD)
const float RIPPLE_MAX_RADIUS = 0.36;   // m, the biggest drop's front at the end of its life: it stays inside
                                        // its cell, the centre lying 0.4..0.6 from the edge
const float RIPPLE_MIN_SIZE = 0.55;     // the smallest drop's share of that
const float RIPPLE_WAVELENGTH = 0.022;  // m, the waves behind the front (+-15 % by drop)
const float RIPPLE_PACKET_MIN = 0.08;   // m, the packet's width at its start, ...
const float RIPPLE_PACKET_GROW = 0.14;  // ... and how much wider it gets by the end of its life
// Each layer's lattice is shifted by this (a low-discrepancy sequence: the layers' cells' middles, where the drops fall,
// spread over the cell evenly; 0.37, 0.61 clumped, and the 1 m lattice showed as light and dark).
const vec2 RIPPLE_LAYER_SHIFT = vec2(0.7548776662, 0.5698402910);
const uint RIPPLE_LAYERS = 24u;       // the most drops per square metre and cycle (a downpour)
// RIPPLE_CLOCK (the clock's period), RIPPLE_LIFE (s a drop's rings take to spread and fade) and RIPPLE_CYCLES (the clock's period over it: the cycle count
// wraps with the clock, so the wrap shows nothing) come before this, written from LLRHI::WET_LOOK_RIPPLE_LIFE (rippleConstants()).
const float RIPPLE_DROPS_PER_RATE_SQUARED = 1.5;   // drops per square metre and cycle = this times u.ripple_rate squared (a drizzle 1.6: 4, 2.4: 9, a downpour 4: 24)
const float RIPPLE_FAR_FULL_DROPS = 8.0;           // the far shimmer is at full strength from this many drops per square metre
// The rings' tilt of the water's normal is what bends the reflection (the rings
// themselves are drawn by nothing else): RIPPLE_GAIN times the ripple tilt
// (u.wet.w), at most RIPPLE_MAX_SLOPE (about 30 degrees) where rings overlap.
const float RIPPLE_GAIN = 1.2;
const float RIPPLE_MAX_SLOPE = 0.6;
// Waves finer than the pixels only flicker: as one pixel's span on the water (m) grows from
// RIPPLE_ALIAS_FULL to RIPPLE_ALIAS_NONE times the wavelength the fine waves give way to one broad ring
// (the packet's width, which fades the same way by its own width).
const float RIPPLE_ALIAS_FULL = 0.2;
const float RIPPLE_ALIAS_NONE = 0.5;
// Far away, where even the broad ring is finer than a pixel (and the drops' rings only flicker), a puddle still shows
// the rain as a faint, slow shimmer: smooth noise on two turned lattices whose cells rock on their own (rippleFar()), about RIPPLE_FAR_SLOPE strong
// (times the rain's density share), in over one pixel's span (m) of RIPPLE_FAR_IN_LOW..RIPPLE_FAR_IN_HIGH and out again
// over RIPPLE_FAR_OUT_LOW..RIPPLE_FAR_OUT_HIGH (where its cells, about 0.22 m and 0.36 m across, near the Nyquist limit).
const float RIPPLE_FAR_SLOPE = 0.12;
const float RIPPLE_FAR_IN_LOW = 0.012;
const float RIPPLE_FAR_IN_HIGH = 0.035;
const float RIPPLE_FAR_OUT_LOW = 0.05;
const float RIPPLE_FAR_OUT_HIGH = 0.1;
// One pixel's span on the water (m) from which nothing shows: the broadest ring (RIPPLE_PACKET_*) and the far shimmer both have faded.
const float RIPPLE_REACH = max(RIPPLE_ALIAS_NONE * (RIPPLE_PACKET_MIN + RIPPLE_PACKET_GROW), RIPPLE_FAR_OUT_HIGH);

// globalF.glsl's decodeNormal (encodeNormal: SNOW_LOOK_GLSL).
vec3 decodeNormal(vec2 encoded)
{
    vec2 fenc = encoded * 4.0 - 2.0;
    float f = dot(fenc, fenc);
    float g = sqrt(max(1.0 - f / 4.0, 0.0));
    return vec3(fenc * g, 1.0 - f / 2.0);
}

vec3 srgbToLinear(vec3 c)
{
    vec3 low = c / 12.92;
    vec3 high = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(high, low, lessThanEqual(c, vec3(0.04045)));
}

vec3 linearToSrgb(vec3 c)
{
    c = max(c, vec3(0.0));
    vec3 low = c * 12.92;
    vec3 high = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return mix(high, low, lessThanEqual(c, vec3(0.0031308)));
}

vec3 eyePosition(ivec2 pixel)
{
    ivec2 p = clamp(pixel, ivec2(0), u.size - 1);
    float depth = texelFetch(scene_depth, p, 0).r;
    vec2 ndc_xy = (vec2(p) + 0.5) / vec2(u.size) * 2.0 - 1.0;
    vec4 eye = u.inverse_projection * vec4(ndc_xy, depth * u.depth_to_ndc.x + u.depth_to_ndc.y, 1.0);
    return eye.xyz / eye.w;
}

// The geometry's normal from the depth (not the normal map: water fills the
// bumps), from the neighbours on the nearer side (not across an edge),
// facing the camera.
vec3 geometryNormal(ivec2 pixel, vec3 pos)
{
    vec3 left = eyePosition(pixel - ivec2(1, 0));
    vec3 right = eyePosition(pixel + ivec2(1, 0));
    vec3 below = eyePosition(pixel - ivec2(0, 1));
    vec3 above = eyePosition(pixel + ivec2(0, 1));
    bool use_right = pixel.x == 0 || (pixel.x + 1 < u.size.x && abs(right.z - pos.z) < abs(pos.z - left.z));
    bool use_above = pixel.y == 0 || (pixel.y + 1 < u.size.y && abs(above.z - pos.z) < abs(pos.z - below.z));
    vec3 dx = use_right ? right - pos : pos - left;
    vec3 dy = use_above ? above - pos : pos - below;
    vec3 n = cross(dx, dy);
    float len = length(n);
    if (len <= 0.0)
    {
        return vec3(0.0, 0.0, 1.0);
    }
    n /= len;
    return dot(n, pos) > 0.0 ? -n : n;
}
)GLSL"
    R"GLSL(

float random(uvec2 q, uint seed)
{
    return float(hash(q, seed) >> 8) * (1.0 / 16777216.0);
}

float valueNoise(vec2 p, float cell_size, uint seed)
{
    float period = WORLD_PERIOD / cell_size;
    vec2 q = p / cell_size;
    vec2 i = floor(q);
    vec2 f = q - i;
    vec2 s = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float a = random(wrapCell(i, period), seed);
    float b = random(wrapCell(i + vec2(1.0, 0.0), period), seed);
    float c = random(wrapCell(i + vec2(0.0, 1.0), period), seed);
    float d = random(wrapCell(i + vec2(1.0, 1.0), period), seed);
    return mix(mix(a, b, s.x), mix(c, d, s.x), s.y);
}

// At a point of flat ground: x how much of it is under water, y how close
// it is to a puddle (1 at the edge, 0 a damp ring away).
vec2 puddleAt(vec2 world)
{
    float n = PUDDLE_LARGE_SHARE * valueNoise(world, PUDDLE_CELL_LARGE, 1u) +
              (1.0 - PUDDLE_LARGE_SHARE) * valueNoise(world, PUDDLE_CELL_SMALL, 2u);
    float level = mix(PUDDLE_LEVEL_FEW, PUDDLE_LEVEL_MANY, u.wet.z);
    return vec2(smoothstep(level, level + PUDDLE_EDGE, n), smoothstep(level - DAMP_RING, level, n));
}

// How many drops a square metre holds in each cycle (a fraction: the last layer holds one only so often).
float rippleDrops()
{
    return min(RIPPLE_DROPS_PER_RATE_SQUARED * u.ripple_rate * u.ripple_rate, float(RIPPLE_LAYERS));
}

// One octave of the far shimmer: smooth noise on a lattice turned by the whole-number step (turn.x, turn.y) (the snow's
// SNOW_TURN_* pair (1,2) and (2,1): the lines run slantwise, 36.9 degrees apart between the octaves, so no grid lines show
// along the world's axes, and the lattice repeats with WORLD_PERIOD) of cells of cell_m (divides WORLD_PERIOD), moved by
// the constant shift (in cells) so the two octaves' corners, where the slope is 0, do not meet on a regular grid.
// What stays: the corners of each octave still lie on a lattice (the nearest meetings about 4 m apart, in four directions).
// Each corner rocks up and down on its own: a random phase and
// 3, 4 or 5 turns per 10 s (whole turns over the clock's period, so the clock's wrap shows nothing; see the static_assert at
// WET_LOOK_TIME_PERIOD). Returns the height's slope across the world's xy times the cell's length (components about 0.94 RMS, 3 at most in length), worked out
// from the interpolation's own derivative.
vec2 rippleFarOctave(vec2 world, vec2 turn, float cell_m, vec2 shift, uint seed)
{
    vec2 q = vec2(turn.x * world.x - turn.y * world.y, turn.y * world.x + turn.x * world.y) / cell_m + shift;
    vec2 cell = floor(q);
    vec2 f = q - cell;
    vec2 w = f * f * (3.0 - 2.0 * f);
    vec2 dw = 6.0 * f * (1.0 - f);
    float period = WORLD_PERIOD / cell_m;
    float corner[4];
    for (uint k = 0u; k < 4u; ++k)
    {
        uvec2 id = wrapCell(cell + vec2(float(k & 1u), float(k >> 1u)), period);
        float turns = (3.0 + floor(3.0 * random(id, seed + 1u))) * (RIPPLE_CLOCK / 10.0);   // per clock period
        corner[k] = sin(2.0 * PI * (fract(u.time * turns / RIPPLE_CLOCK) + random(id, seed)));
    }
    float across = corner[1] - corner[0] + (corner[0] - corner[1] - corner[2] + corner[3]) * w.y;
    float along = corner[2] - corner[0] + (corner[0] - corner[1] - corner[2] + corner[3]) * w.x;
    vec2 grad = vec2(across * dw.x, along * dw.y);      // d height / d q
    return vec2(turn.x * grad.x + turn.y * grad.y, -turn.y * grad.x + turn.x * grad.y) / length(turn);
}

// The faint far-away shimmer of the rain on a puddle: see RIPPLE_FAR_SLOPE. Two octaves, turned differently.
vec2 rippleFar(vec2 world, float footprint)
{
    float gate = smoothstep(RIPPLE_FAR_IN_LOW, RIPPLE_FAR_IN_HIGH, footprint) *
                 (1.0 - smoothstep(RIPPLE_FAR_OUT_LOW, RIPPLE_FAR_OUT_HIGH, footprint));
    if (gate <= 0.0)
    {
        return vec2(0.0);
    }
    vec2 slope = rippleFarOctave(world, vec2(1.0, 2.0), 0.5, vec2(0.0), 250u) +
                 rippleFarOctave(world, vec2(2.0, 1.0), 0.8, vec2(0.37, 0.71), 252u);
    return slope * (gate * RIPPLE_FAR_SLOPE * 0.4 * clamp(rippleDrops() / RIPPLE_FAR_FULL_DROPS, 0.0, 1.0));
}

// The rain ripples' slope (d height / d world xy, at most 1 in length for one drop) at world;
// footprint: one pixel's span on the water (m).
vec2 rippleSlope(vec2 world, float footprint)
{
    // Beyond the reach of the broadest ring and of the far shimmer: none, and no layers to go through.
    if (footprint >= RIPPLE_REACH)
    {
        return vec2(0.0);
    }
    vec2 slope = vec2(0.0);
    float period = WORLD_PERIOD / RIPPLE_CELL;
    float fine_share = 1.0 - smoothstep(RIPPLE_ALIAS_FULL, RIPPLE_ALIAS_NONE, footprint / RIPPLE_WAVELENGTH);
    float drops = rippleDrops();
    for (uint layer = 0u; layer < RIPPLE_LAYERS && float(layer) < drops; ++layer)
    {
        vec2 q = world / RIPPLE_CELL + RIPPLE_LAYER_SHIFT * float(layer);
        vec2 cell = floor(q);
        uvec2 id = wrapCell(cell, period);
        // Every drop lasts RIPPLE_LIFE whatever the rain (so its rings always spread at the same speed); the
        // rain's strength only decides how many cycles hold a drop. Each cycle puts its drop at a new spot.
        float phase = u.time / RIPPLE_LIFE + random(id, 96u + layer);
        float life = fract(phase);
        // Out of reach of any drop of this cell (the centre lies within 0.15 cell of the middle): no more draws.
        if (length((q - cell - 0.5) * RIPPLE_CELL) > RIPPLE_MAX_RADIUS * life + 0.15 * RIPPLE_CELL)
        {
            continue;
        }
        uint cycle = uint(floor(phase)) % RIPPLE_CYCLES;
        uvec2 idc = id + uvec2(cycle * 73856093u, cycle * 19349663u);
        if (random(idc, 128u + layer) >= clamp(drops - float(layer), 0.0, 1.0))
        {
            continue;
        }
        vec2 centre = 0.4 + 0.2 * vec2(random(idc, 32u + layer), random(idc, 64u + layer));
        vec2 d = (q - cell - centre) * RIPPLE_CELL;     // m from the drop
        float dist = length(d);
        float size = mix(RIPPLE_MIN_SIZE, 1.0, random(idc, 160u + layer));
        float front = life * RIPPLE_MAX_RADIUS * size;
        // (Never wider than the front is far from the drop: the packet ends at the centre, where d / dist turns over.)
        float width = min((RIPPLE_PACKET_MIN + RIPPLE_PACKET_GROW * life) * size, front);
        float behind = front - dist;            // 0 at the front, growing inward
        if (dist > 0.0 && behind > 0.0 && behind < width)
        {
            float wavelength = RIPPLE_WAVELENGTH * mix(0.85, 1.15, random(idc, 192u + layer));
            float strength = mix(0.6, 1.0, random(idc, 224u + layer));
            float fade = smoothstep(0.0, 0.06, life) * (1.0 - life) * sqrt(1.0 - life);
            // The slope across the rings: fine waves under an envelope that is 0 at both ends of the packet,
            // or (the pixels too coarse for them) one broad ring over the packet's width.
            float envelope = sin(PI * behind / width);
            float fine = cos(2.0 * PI * behind / wavelength) * envelope;
            float broad = sin(2.0 * PI * behind / width) * (1.0 - smoothstep(RIPPLE_ALIAS_FULL, RIPPLE_ALIAS_NONE, footprint / width));
            slope += (d / dist) * (mix(broad, fine, fine_share) * fade * strength);
        }
    }
    return slope + rippleFar(world, footprint);
}

// Slanted rain reaches a surface from upwind: OVERHEAD_GLSL's EAVE_HEIGHT,
// MAX_EAVE_REACH and COVERED_REACH_SHARE (shared with the rain's streaks and
// splashes, fix-round67 2).

// The wet edge under a roof's edge is softened over about twice this (m):
// the map is looked up at the point and this far to its four sides (world x
// and y), the point weighing ROOF_EDGE_CENTRE.
const float ROOF_EDGE_SOFTEN = 0.25;
const float ROOF_EDGE_CENTRE = 0.4;

// overheadOpen at c (the map's clip xy), z, softened over its four sides.
float softOpen(vec2 c, float z, vec2 step_x, vec2 step_y)
{
    float sides = overheadOpen(vec3(c + step_x, z), u.map_info, u.map_info2.xy) +
                  overheadOpen(vec3(c - step_x, z), u.map_info, u.map_info2.xy) +
                  overheadOpen(vec3(c + step_y, z), u.map_info, u.map_info2.xy) +
                  overheadOpen(vec3(c - step_y, z), u.map_info, u.map_info2.xy);
    return ROOF_EDGE_CENTRE * overheadOpen(vec3(c, z), u.map_info, u.map_info2.xy) + (1.0 - ROOF_EDGE_CENTRE) * 0.25 * sides;
}

// How much of the rain reaches a point (eye space, its normal): the overhead
// map (research/120 section 8) says 0 under a roof, 1 in the open (and
// everywhere without a map). Looked up a little out along the normal, so a
// wall beside a roof's edge takes the rain and one under the eaves does not.
// With wind, also where the rain comes from: the lee of a roof's edge stays
// dry, the windward eaves get a little wet.
float skyExposure(vec3 eye_pos, vec3 n)
{
    if (u.map_info.x < 0.5)
    {
        return 1.0;     // no map: open everywhere
    }
    vec4 m = u.to_map * vec4(eye_pos + n * u.map_info2.z, 1.0);
    // World x and y in eye space (the rows of eye -> world's rotation), into the map.
    mat3 world_to_eye = transpose(mat3(u.eye_to_world));
    vec2 step_x = (u.to_map * vec4(world_to_eye[0] * ROOF_EDGE_SOFTEN, 0.0)).xy;
    vec2 step_y = (u.to_map * vec4(world_to_eye[1] * ROOF_EDGE_SOFTEN, 0.0)).xy;
    float here = softOpen(m.xy, m.z, step_x, step_y);
    // The upwind shift, at most MAX_EAVE_REACH (step_x is ROOF_EDGE_SOFTEN m long in the map).
    float clip_per_metre = length(step_x) / ROOF_EDGE_SOFTEN;
    vec2 shift = upwindShift(u.map_shift.xy, clip_per_metre);
    if (length(shift) <= clip_per_metre * MAX_EAVE_REACH * 0.05)
    {
        return here;    // calm: straight down
    }
    float upwind = softOpen(m.xy + shift, m.z, step_x, step_y);
    return windOpen(here, upwind);
}

)GLSL"
    // (Several literals: MSVC takes at most 16 KB in one.)
    R"GLSL(
// Snow cover (u.snow.x, 0..1: the layer laid by falling snow, or the ground
// snow the photo tools ask for): it settles on what faces up first and
// spreads to steeper faces as it gets deeper; walls take only patches of it,
// undersides none. A world-space noise breaks it into soft, irregular drifts:
// thin cover lies only where the noise is high (patches), deep cover
// everywhere (the noise only shades it). Where it settles and its PBR material:
// SNOW_LOOK_GLSL (SNOW_FLAT_LOW, SNOW_FLAT_HIGH, SNOW_ALBEDO, SNOW_ROUGHNESS).
const float SNOW_WALL_SHARE = 0.25;     // the share of the cover a vertical wall takes
// Legacy: specular colour SNOW_LEGACY_SPECULAR, gloss SNOW_LEGACY_GLOSS,
// environment intensity SNOW_LEGACY_ENV. The normal leans up by this share.
const float SNOW_LEGACY_SPECULAR = 0.06;
const float SNOW_LEGACY_GLOSS = 0.3;
const float SNOW_LEGACY_ENV = 0.04;
const float SNOW_NORMAL_LEAN = 0.5;
// The glints (research/420): a bright point a grain of the snow sends to the eye when the sun (or moon), the grain's facet
// and the eye line up. No material and no normal is changed (a turned normal darkened the grains turned away from the
// sun: the black specks): this works out how much a pixel glints now (0..1) and hands it on in the copy target's alpha;
// the lighting adds the light (softenLightF.glsl). The grains are on a grid fixed to the world, in levels (each twice the
// size of the one before) picked so that the finer level's cells are u.glint.y / 2 to u.glint.y pixels (the setting's size at the least)
// whatever the distance; two
// neighbouring levels are mixed by the fraction (two sets of points, one fading as the other comes up), and a point
// is a round profile measured in pixels (its core 1 pixel, gone at 2 pixels wide), not in metres: it stays that size far
// away and close up. The glints' own coordinates start near the eye (u.glint_local: the world's metres in a float
// are half a millimetre apart at 4000 m, the cells of 8 mm would jump), the cell numbers carry the origin's whole cells.
// Each cell holds one grain with a facet of its own, turned from the snow's normal by up to
// SNOW_GLINT_TILT_MAX in a way of its own; it glints when its normal is within SNOW_GLINT_LOBE_IN..OUT of the half
// vector between the light and the eye.
// SNOW_GLINT_CELLS (cells per metre in the finest level) and SNOW_GLINT_LEVELS (the levels; whole numbers: a level's cells divide the
// world's period) come before this, written from LLRHI::WET_LOOK_GLINT_CELLS and _LEVELS (glintConstants()).
const float SNOW_GLINT_TILT_MAX = 0.8727;   // radians (50 degrees): the most a facet is turned
const float SNOW_GLINT_LOBE_IN = 0.99985;   // cos 1 degree: from this on a facet glints fully
const float SNOW_GLINT_LOBE_OUT = 0.99905;  // cos 2.5 degrees: no glint beyond
const float SNOW_GLINT_CENTRE_LOW = 0.3;    // the point's centre lies in 0.3..0.7 of its cell; the finest cell of the two levels is at least the setting's pixels (3.5 and more), so a point of up to 0.3 of that (setGlint's radius) stays inside it
const float SNOW_GLINT_CORE_PX = 0.25;      // the profile is full inside this radius (pixels) and gone at SNOW_GLINT_RADIUS_PX
const float SNOW_GLINT_RADIUS_PX = 1.0;
const float SNOW_GLINT_NEAR = 20.0;         // m: the glints fade out from here ... (the point stays a pixel big, so farther than the old specks)
const float SNOW_GLINT_FAR = 50.0;          // ... to here
const float SNOW_GLINT_COVER_LOW = 0.6;     // the snow's amount from which the glints show (a thin cover and a patch's edge do not glint)
const float SNOW_GLINT_COVER_HIGH = 0.95;
const float SNOW_GLINT_GRAZING_LOW = 0.08;  // |cos| of the view to the ground: no glints at a grazing view ...
const float SNOW_GLINT_GRAZING_HIGH = 0.25;


// The puddles' surface wobble (research/400): two octaves of gradient noise
// (wavelengths about WAVE_CELL_LARGE and WAVE_CELL_SMALL m; both divide
// WORLD_PERIOD) as the slope (d height / d world xy, from the noise's
// analytic derivative). The pattern drifts downwind: where it has drifted to
// is u.wave_offset, summed by the CPU frame by frame (so a change of the wind
// or of the time's wrap moves it on smoothly, and it stops with the world).
// The amplitude: a little when calm, more as the rain's ripples (u.wet.w) get
// stronger.
const float WAVE_CELL_LARGE = 1.0;      // m
const float WAVE_CELL_SMALL = 0.25;     // m
const float WAVE_SLOPE_CALM = 0.025;    // the slope per noise unit, calm ...
const float WAVE_SLOPE_RAIN = 0.15;     // ... plus this times the ripples' tilt
const float WAVE_SMALL_SHARE = 0.6;

// The derivative of gradientNoise (per lattice unit) at q.
vec2 gradientNoiseSlope(vec2 q, float period, uint seed)
{
    vec2 i = floor(q);
    vec2 f = q - i;
    vec2 s = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 ds = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    vec2 ga = gradientAt(wrapCell(i, period), seed);
    vec2 gb = gradientAt(wrapCell(i + vec2(1.0, 0.0), period), seed);
    vec2 gc = gradientAt(wrapCell(i + vec2(0.0, 1.0), period), seed);
    vec2 gd = gradientAt(wrapCell(i + vec2(1.0, 1.0), period), seed);
    float a = dot(ga, f);
    float b = dot(gb, f - vec2(1.0, 0.0));
    float c = dot(gc, f - vec2(0.0, 1.0));
    float d = dot(gd, f - vec2(1.0, 1.0));
    float k = a - b - c + d;
    return ga + s.x * (gb - ga) + s.y * (gc - ga) + s.x * s.y * (ga - gb - gc + gd) +
           ds * (s.yx * k + vec2(b, c) - a);
}

vec2 waveOctave(vec2 world, float cell, vec2 offset, uint seed)
{
    return gradientNoiseSlope((world - offset) / cell, WORLD_PERIOD / cell, seed);
}

vec2 waveSlope(vec2 world)
{
    vec2 slope = waveOctave(world, WAVE_CELL_LARGE, u.wave_offset.xy, 6u) +
                 WAVE_SMALL_SHARE * waveOctave(world, WAVE_CELL_SMALL, u.wave_offset.zw, 7u);
    return slope * u.look.y * (WAVE_SLOPE_CALM + WAVE_SLOPE_RAIN * u.wet.w);
}

// How much of a surface (world position, its normal in eye space, how much
// sky it sees) is under snow, 0..1. (The inner layer: how far into the snow it is,
// below 0 outside the patch, SNOW_EDGE and more where it is all snow.)
float snowAmount(vec2 world, vec3 n, vec3 up, float exposure)
{
    float facing = dot(n, up);
    float flat_face = smoothstep(SNOW_FLAT_LOW, SNOW_FLAT_HIGH, facing);
    float face = mix(SNOW_WALL_SHARE, 1.0, flat_face) * smoothstep(-0.2, 0.1, facing);
    float ragged = SNOW_RAGGED * smoothstep(0.0, 0.2, u.snow.x);
    float layer = u.snow.x * face * SNOW_THICKNESS - (1.0 - snowNoise(world)) * ragged;
    return smoothstep(0.0, SNOW_EDGE, layer) * exposure;
}

)GLSL"
    // (and a third: the same limit, so each literal stays under 16 KB.)
    R"GLSL(
// One level of the glints at world xy: how much the grain of the cell glints (0..1). The cells of 2^level / SNOW_GLINT_CELLS m
// each hold one grain: a point somewhere in the cell (radius_px: its size in window pixels, measured on the screen from
// the eye-space position pos of the pixel) and a facet turned
// from `base` (the snow's normal, eye space) by an angle and a way of its own; it glints when that normal is
// within the lobe of `half_vec` (the half vector of the light and the eye, eye space). The cell numbers wrap with
// the world (the period is a whole number of cells).
float glintLevel(vec2 local, float level, vec3 pos, float radius_px, vec3 base, vec3 half_vec)
{
    float cells = SNOW_GLINT_CELLS / exp2(level);
    vec2 at = local * cells;
    // The origin is a whole number of coarsest cells (2^LEVELS / CELLS m), so of this level's too.
    uvec2 id = wrapCell(floor(at) + u.glint_local.zw * exp2(SNOW_GLINT_LEVELS - level), WORLD_PERIOD * cells);
    uint place = hash(id, 80u + uint(level));
    uint turn = hash(id, 90u + uint(level));
    vec2 centre = mix(vec2(SNOW_GLINT_CENTRE_LOW), vec2(1.0 - SNOW_GLINT_CENTRE_LOW),
                      vec2(float(place & 0xFFFFu), float(place >> 16)) * (1.0 / 65535.0));
    // The point by its distance in pixels: this pixel's centre (not a sample: the TAA's jitter cannot make it come and go).
    // The offset on the ground (world xy, metres) turned to eye space, put on the screen to the first order (the
    // perspective's derivative at pos: x_ndc = P00 x / -z, so d = P00 (dx / -z + x dz / z^2), the same for y), in
    // window pixels: a point is as round on the screen at its edge and on slanted ground as in the middle.
    vec3 offset = transpose(mat3(u.eye_to_world)) * vec3((fract(at) - centre) / cells, 0.0);
    vec2 on_screen = (offset.xy * -pos.z + pos.xy * offset.z) / (pos.z * pos.z) /
                     vec2(abs(u.inverse_projection[0][0]), abs(u.inverse_projection[1][1])) * 0.5 * vec2(u.size) / u.glint.z;
    float d_px = length(on_screen) / radius_px;
    float shape = 1.0 - smoothstep(SNOW_GLINT_CORE_PX, SNOW_GLINT_RADIUS_PX, d_px);
    if (shape <= 0.0)
    {
        return 0.0;
    }
    // The facet: a turn of up to SNOW_GLINT_TILT_MAX, the way spread evenly (16 bits each).
    float way = float(turn & 0xFFFFu) * (2.0 * PI / 65535.0);
    float tilt = tan(float(turn >> 16) * (SNOW_GLINT_TILT_MAX / 65535.0));
    vec3 facet = normalize(base + transpose(mat3(u.eye_to_world)) * vec3(vec2(cos(way), sin(way)) * tilt, 0.0));
    return shape * smoothstep(SNOW_GLINT_LOBE_OUT, SNOW_GLINT_LOBE_IN, dot(facet, half_vec));
}

// The glints for a pixel that spans footprint metres of ground: the level whose cells are u.glint.y / 2 to u.glint.y pixels
// (log2 of how many times the finest cell is smaller) and the next one (u.glint.y to twice that), mixed by the
// fraction; none past the coarsest level. 0..1.
float glintAt(vec2 local, float footprint, vec3 pos, float radius_px, vec3 base, vec3 half_vec)
{
    float want = log2(max(footprint * u.glint.y * SNOW_GLINT_CELLS, 1.0));
    float level = min(floor(want), SNOW_GLINT_LEVELS - 1.0);
    float blend = min(want - level, 1.0);
    float glint = (1.0 - blend) * glintLevel(local, level, pos, radius_px, base, half_vec);
    if (blend > 0.0)
    {
        glint += blend * glintLevel(local, level + 1.0, pos, radius_px, base, half_vec);
    }
    return glint * (1.0 - smoothstep(SNOW_GLINT_LEVELS, SNOW_GLINT_LEVELS + 0.6, want));
}

// How much a pixel of snow (eye position pos, the surface's normal n, snow 0..1, the grains' base normal) glints
// now, 0..1 (square-rooted: it goes in 8 bits of alpha, and the lighting squares it back). Only on the
// snow's flat top, only where it lies deep, near, not at a grazing view and not with the light below the surface.
float snowGlint(vec3 pos, vec3 n, vec3 up, float snow, vec3 grain_base)
{
    float depth = length(pos);
    float gate = (1.0 - smoothstep(SNOW_GLINT_NEAR, SNOW_GLINT_FAR, depth)) *
                 smoothstep(SNOW_GLINT_COVER_LOW, SNOW_GLINT_COVER_HIGH, snow) *
                 smoothstep(SNOW_FLAT_LOW, SNOW_FLAT_HIGH, dot(n, up));
    vec3 base = normalize(grain_base);
    vec3 light = u.glint_light.xyz;
    vec3 view = -pos / max(depth, 1e-4);
    float cos_g = abs(dot(view, up));
    // The eye on the surface's side (the snow's mesh seen from below, with the camera in the snow, faces up with the eye
    // under it: none), and the light above it, and not at a grazing view (|cos|: a slope higher than the eye counts).
    gate *= smoothstep(0.0, 0.05, dot(view, n)) * smoothstep(0.0, 0.1, dot(base, light)) *
            smoothstep(SNOW_GLINT_GRAZING_LOW, SNOW_GLINT_GRAZING_HIGH, cos_g);
    if (gate <= 0.0)
    {
        return 0.0;
    }
    // What one pixel spans on the ground here (as the window's pixel: a snapshot's finer pixels count as the window's).
    // (The ray's length, not the depth along the view: at the screen's edge that is the larger span, which keeps the
    // levels' cells at least as many pixels wide as the point's reach needs.)
    float footprint = depth * 2.0 * abs(u.inverse_projection[1][1]) / float(u.size.y) * u.glint.z / max(cos_g, 0.1);
    vec2 local = (mat3(u.eye_to_world) * pos).xy + u.glint_local.xy;
    float glint = glintAt(local, footprint, pos, u.glint.w, base, normalize(light + view));
    return sqrt(clamp(glint * gate, 0.0, 1.0));
}

// Under the snow's top (research/403 sections 4.6 and 13, the camera in the snow): 0..1, how far the point (world:
// agent plus the offset) lies under the top, over the ring's least height; 0 without a top (u.snow_offset.z 0) or snow.
// A point under the base T is not under its snow (a house's floor, the ground under a roof, a soffit, a ceiling): a
// pixel facing up (by the geometry's normal) counts from BURIED_BASE_FROM to BURIED_BASE_TO under the base, any other
// from BURIED_UNDER_TO under it up, and by a step of the base (a wall's, a box's face, an eave's edge) from the step's
// foot, the least of the four texels. The normal is worked out only under the base or by a step.
const float BURIED_BASE_FROM = 0.1;
const float BURIED_BASE_TO = 0.15;
const float BURIED_UNDER_TO = 0.02;

float buriedInSnow(vec3 world, ivec2 pixel, vec3 pos, vec3 up)
{
    if (u.snow_offset.z < 0.5)
    {
        return 0.0;
    }
    vec2 p = world.xy - u.snow_offset.xy;
    float cell;
    float h = snowTopHeightAt(snow_atlas, u.snow_ring, p, cell);
    float least = SNOW_MESH_MIN_SHARE * cell;
    if (h < least)
    {
        return 0.0;
    }
    float foot;
    float land = snowBaseFetch(snow_base, p, u.snow_base_box, foot);
    if (land < SNOW_NO_TERRAIN_BELOW)
    {
        return 0.0;
    }
    float inside = smoothstep(0.0, least, land + h - least - world.z);
    if (inside <= 0.0)
    {
        return 0.0;                     // not under the top (the foot is lower: not under it from there either)
    }
    float under = land - world.z;       // how far under the base
    bool by_step = foot < land - SNOW_BASE_STEP_BLEND;
    if (!by_step && under <= 0.0)
    {
        return inside;                  // not under the base, and no step: no face to ask
    }
    float facing_up = smoothstep(0.3, 0.8, dot(geometryNormal(pixel, pos), up));
    float base = by_step ? mix(foot, land, facing_up) : land;
    inside = smoothstep(0.0, least, base + h - least - world.z);
    under = base - world.z;
    return inside * (1.0 - smoothstep(BURIED_BASE_FROM * facing_up, mix(BURIED_UNDER_TO, BURIED_BASE_TO, facing_up), under));
}

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 base = texelFetch(diffuse_map, pixel, 0);
    vec4 spec = texelFetch(specular_map, pixel, 0);
    vec4 normal_info = texelFetch(normal_map, pixel, 0);
    out_diffuse = vec4(base.rgb, 0.0);     // alpha: how much the pixel glints now (the snow's glints, below); the G-buffer's own alpha is kept by the write-back
    out_specular = spec;
    out_normal = normal_info;

    bool pbr = abs(normal_info.a - FLAG_HAS_PBR) < FLAG_TOLERANCE;
    bool legacy = abs(normal_info.a - FLAG_HAS_ATMOS) < FLAG_TOLERANCE;
    if (!pbr && !legacy)
    {
        return;     // the sky, HDRI, no atmospherics: as it is
    }

    vec3 pos = eyePosition(pixel);
    vec3 n = normalize(decodeNormal(normal_info.xy));
    vec3 up = u.up.xyz;
    // Under the water (the bed, what stands in it) nothing is wetter for the
    // rain; a little above the waterline it is.
    vec3 world_pos = (u.eye_to_world * vec4(pos, 1.0)).xyz;
    float world_z = world_pos.z;
    float above_water = clamp((world_z - u.water_height) / WATERLINE_FADE + 1.0, 0.0, 1.0);
    float exposure = above_water > 0.0 ? skyExposure(pos, n) * above_water : 0.0;

    // The water film by how the surface faces.
    float facing = dot(n, up);
    float standing = smoothstep(0.0, UP_FULL, facing);     // 1 facing up, 0 on a wall or below
    float wall_share = mix(WALL_SHARE, RAIN_WALL_SHARE, u.soaked);
    float share = facing >= 0.0 ? mix(wall_share, 1.0, standing)
                                : wall_share * clamp(1.0 + facing / UNDERSIDE_FADE, 0.0, 1.0);
    float film = u.wet.x * share * exposure;
    // Falling rain's sheet of water on what faces up.
    float sheet = u.soaked * standing;

    // Puddles on level ground; around them the ground is soaked, farther
    // away a little less.
    float puddle = 0.0;
    vec2 world = vec2(0.0);
    if (u.wet.z > 0.0 && exposure > 0.0)
    {
        float level_ground = smoothstep(LEVEL_LOW, LEVEL_HIGH, dot(geometryNormal(pixel, pos), up));
        if (level_ground > 0.0)
        {
            world = (u.eye_to_world * vec4(pos, 1.0)).xy;
            vec2 water = puddleAt(world);
            puddle = water.x * level_ground * exposure * smoothstep(0.0, PUDDLE_FADE_IN, u.wet.z);
            // Falling rain leaves no dry patches.
            float patch_share = mix(mix(DRY_PATCH_SHARE, 1.0, water.y), 1.0, u.soaked);
            film *= mix(1.0, patch_share, level_ground);
        }
    }

    // The surface: its base colour (linear), how much of it the sun lights
    // (legacy fullbright is left as it is) and how porous it is.
    vec3 albedo;
    float porosity;
    if (pbr)
    {
        albedo = base.rgb;
        porosity = smoothstep(POROUS_LOW, POROUS_HIGH, spec.g) * (1.0 - spec.b);
    }
    else
    {
        albedo = srgbToLinear(base.rgb);
        porosity = 1.0 - spec.a;
        film *= 1.0 - base.a;
        puddle *= 1.0 - base.a;
    }
    float snow = 0.0;
    if (u.snow.x > 0.0 && exposure > 0.0)
    {
        if (world == vec2(0.0))
        {
            world = (u.eye_to_world * vec4(pos, 1.0)).xy;
        }
        float fullbright = pbr ? 0.0 : base.a;
        snow = snowAmount(world, n, up, exposure) * (1.0 - fullbright);
    }
    // Under the snow's top (the camera in the snow): snow all over, with no glints.
    float buried = buriedInSnow(world_pos, pixel, pos, up);
    if (buried > 0.0)
    {
        snow = max(snow, buried);
        world = world_pos.xy;
    }
    if (film <= 0.0 && puddle <= 0.0 && snow <= 0.0)
    {
        return;
    }
    // Snow is laid over the wet look: under it the surface is not wet.
    film *= 1.0 - snow;
    puddle *= 1.0 - snow;

    // Darker and more saturated by the water soaked in (under a puddle, all
    // the surface can take).
    float soak = max(film, puddle) * mix(SEALED_SHARE, 1.0, porosity) * u.wet.y;
    float darken = mix(WET_DARKEN, mix(WET_DARKEN, PUDDLE_DARKEN_MAX, u.look.x), puddle);
    vec3 wet_albedo = albedo * mix(1.0, darken, soak);
    float luma = dot(wet_albedo, vec3(0.2126, 0.7152, 0.0722));
    wet_albedo = max(vec3(luma) + (wet_albedo - vec3(luma)) * (1.0 + WET_SATURATION * soak), vec3(0.0));

    if (pbr)
    {
        out_diffuse.rgb = wet_albedo;
        float film_roughness = mix(FILM_ROUGHNESS, RAIN_FILM_ROUGHNESS, sheet);
        float roughness = mix(spec.g, min(spec.g, film_roughness), film);
        out_specular.g = mix(roughness, PUDDLE_ROUGHNESS, puddle);
        out_specular.b = spec.b * (1.0 - puddle);   // under water the surface is the water's
    }
    else
    {
        out_diffuse.rgb = linearToSrgb(wet_albedo);
        float film_specular = mix(LEGACY_FILM_SPECULAR, LEGACY_RAIN_FILM_SPECULAR, sheet);
        float film_gloss = mix(LEGACY_FILM_GLOSS, LEGACY_RAIN_FILM_GLOSS, sheet);
        float film_env = mix(LEGACY_FILM_ENV, LEGACY_RAIN_FILM_ENV, sheet);
        vec3 specular = mix(spec.rgb, max(spec.rgb, vec3(film_specular)), film);
        float gloss = mix(spec.a, max(spec.a, film_gloss), film);
        float env = mix(normal_info.b, max(normal_info.b, film_env), film);
        float puddle_specular = mix(LEGACY_PUDDLE_SPECULAR, LEGACY_PUDDLE_SPECULAR_MAX, u.look.x);
        float puddle_env = mix(LEGACY_PUDDLE_ENV, LEGACY_PUDDLE_ENV_MAX, u.look.x);
        out_specular = vec4(mix(specular, max(specular, vec3(puddle_specular)), puddle),
                            mix(gloss, max(gloss, LEGACY_PUDDLE_GLOSS), puddle));
        out_normal.b = mix(env, max(env, puddle_env), puddle);
    }

    // Still water is level whatever the surface's own bumps; the rain
    // ripples tilt it.
    if (puddle > 0.0)
    {
        // One pixel's span on the water (the ray's length, as the snow's glints do): the rings' waves finer than it fade.
        float depth = length(pos);
        float cos_v = abs(dot(-pos / max(depth, 1e-4), up));
        // (A very low view over-estimates it: the far waves' Nyquist limit holds there too. As the window's pixel: a snapshot's finer pixels count as the window's, so its rings are as thick and as many.)
        float footprint = depth * 2.0 * abs(u.inverse_projection[1][1]) / float(u.size.y) * u.snow.y / max(cos_v, 0.03);
        vec2 slope = u.wet.w > 0.0 ? rippleSlope(world, footprint) * (u.wet.w * RIPPLE_GAIN) : vec2(0.0);
        float slope_length = length(slope);
        slope *= slope_length > RIPPLE_MAX_SLOPE ? RIPPLE_MAX_SLOPE / slope_length : 1.0;
        if (u.look.y > 0.0)
        {
            slope += waveSlope(world);
        }
        vec3 water = normalize(transpose(mat3(u.eye_to_world)) * normalize(vec3(-slope, 1.0)));
        vec3 surface = mix(n, water, puddle);
        float len = length(surface);
        out_normal.xy = encodeNormal(len > 1e-4 ? surface / len : water);
    }

    // Snow over it all: white, matte, the normal leaning up a little (the
    // layer fills the small bumps). The glints
    // are not in the material: how much the pixel glints goes in alpha.
    if (snow > 0.0)
    {
        if (pbr)
        {
            out_diffuse.rgb = mix(out_diffuse.rgb, SNOW_ALBEDO, snow);
            out_specular.g = mix(out_specular.g, SNOW_ROUGHNESS, snow);
            out_specular.b = out_specular.b * (1.0 - snow);
        }
        else
        {
            out_diffuse.rgb = mix(out_diffuse.rgb, linearToSrgb(SNOW_ALBEDO), snow);
            out_specular = vec4(mix(out_specular.rgb, vec3(SNOW_LEGACY_SPECULAR), snow), mix(out_specular.a, SNOW_LEGACY_GLOSS, snow));
            out_normal.b = mix(out_normal.b, SNOW_LEGACY_ENV, snow);
        }
        vec3 grain_base = mix(n, up, SNOW_NORMAL_LEAN * snow);     // the glints' grains are turned from this: the snow's normal
        // What lies buried faces straight up, as the snow's mesh seen from below (seenFromBelow, llvksnowglsl.cpp): all one white.
        vec3 leaned = mix(grain_base, up, buried);
        float lean_length = length(leaned);
        out_normal.xy = encodeNormal(lean_length > 1e-4 ? leaned / lean_length : n);
        if (u.glint.x > 0.0 && buried < 1.0)
        {
            // (None on what lies buried under the snow's top: the glints' gate above only fades with it.)
            out_diffuse.a = snowGlint(pos, n, up, snow, grain_base) * (1.0 - buried);
        }
    }
}
)GLSL";

    // The glints' grid, from the numbers the viewer's side shares (LLRHI::WET_LOOK_GLINT_CELLS, _LEVELS: its origin's cell is worked out from them).
    std::string glintConstants()
    {
        char text[160];
        snprintf(text, sizeof(text), "const float SNOW_GLINT_CELLS = %.1f;\nconst float SNOW_GLINT_LEVELS = %.1f;\n",
                 (double)LLRHI::WET_LOOK_GLINT_CELLS, (double)LLRHI::WET_LOOK_GLINT_LEVELS);
        return text;
    }

    // The rain drops' life and cycle count, from the numbers the viewer's side shares.
    std::string rippleConstants()
    {
        char text[160];
        snprintf(text, sizeof(text), "const float RIPPLE_LIFE = %.4f;\nconst uint RIPPLE_CYCLES = %uu;\nconst float RIPPLE_CLOCK = %.1f;\n",
                 (double)LLRHI::WET_LOOK_RIPPLE_LIFE, (unsigned)LLRHI::WET_LOOK_RIPPLE_CYCLES, (double)LLRHI::WET_LOOK_TIME_PERIOD);
        return text;
    }

    // The write-back (LLRHI::WetLookWriteBack): the copy target's three
    // attachments into the G-buffer's first three, except on the sky. With
    // the G-buffer's emissive attachment (RenderEnableEmissiveBuffer), a
    // fourth output that the pass's write mask keeps out of it.
    const char* const WRITE_BACK_BODY = R"GLSL(
layout(set = 0, binding = 1) uniform sampler2D wet_diffuse;
layout(set = 0, binding = 2) uniform sampler2D wet_specular;
layout(set = 0, binding = 3) uniform sampler2D wet_normal;

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) out vec4 out_normal;
#ifdef EMISSIVE_ATTACHMENT
layout(location = 3) out vec4 out_emissive;
#endif

const float FLAG_HAS_ATMOS = 0.34;
const float FLAG_HAS_PBR = 0.67;
const float FLAG_TOLERANCE = 0.1;

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 normal_info = texelFetch(wet_normal, pixel, 0);
    if (abs(normal_info.a - FLAG_HAS_PBR) >= FLAG_TOLERANCE && abs(normal_info.a - FLAG_HAS_ATMOS) >= FLAG_TOLERANCE)
    {
        discard;    // the sky: the compute pass left it as it is
    }
    out_diffuse = texelFetch(wet_diffuse, pixel, 0);
    out_specular = texelFetch(wet_specular, pixel, 0);
    out_normal = normal_info;
#ifdef EMISSIVE_ATTACHMENT
    out_emissive = vec4(0.0);
#endif
}
)GLSL";

    // ------------------------------------------------------------------
    // Uniform blocks, as the shaders' std140 blocks lay them out.

    struct ComputeUniforms
    {
        F32 inverse_projection[16];
        F32 eye_to_world[16];
        F32 to_map[16];
        F32 up[4];
        F32 wet[4];
        F32 map_info[4];
        F32 map_info2[4];
        F32 map_shift[4];
        F32 depth_to_ndc[2];
        S32 size[2];
        F32 time;
        F32 ripple_rate;
        F32 soaked;
        F32 water_height;
        F32 snow[4];
        F32 look[4];
        F32 wave_offset[4];
        F32 snow_ring[LLRHI::SNOW_RINGS][4];
        F32 snow_base_box[4];
        F32 snow_offset[4];
        F32 glint[4];
        F32 glint_light[4];
        F32 glint_local[4];
    };
    static_assert(sizeof(ComputeUniforms) == 480 && LLRHI::SNOW_RINGS == 3, "ComputeUniforms must match the std140 block WetLookCompute");

    // The write-back reads no uniforms; the pass still binds a block.
    struct WriteBackUniforms
    {
        F32 unused[4];
    };

    static_assert(LLRHI::WET_LOOK_WORLD_PERIOD == 4096.f, "SNOW_NOISE_GLSL's WORLD_PERIOD");
    static_assert(LLRHI::WET_LOOK_TIME_PERIOD == 1000.f, "the wrapped clock's period (rippleFarOctave: 3, 4 or 5 turns per 10 s are whole turns over it only if it is a multiple of 10 s)");
    static_assert(LLRHI::WET_LOOK_RIPPLE_CYCLES * LLRHI::WET_LOOK_RIPPLE_LIFE > LLRHI::WET_LOOK_TIME_PERIOD - 0.01f &&
                  LLRHI::WET_LOOK_RIPPLE_CYCLES * LLRHI::WET_LOOK_RIPPLE_LIFE < LLRHI::WET_LOOK_TIME_PERIOD + 0.01f,
                  "WET_LOOK_RIPPLE_LIFE must divide WET_LOOK_TIME_PERIOD whole, or the rain drops jump at the clock's wrap (and rippleFarOctave's turns per clock period must be whole)");

    constexpr U32 COMPUTE_IMAGES = 7;       // depth, diffuse, specular, normal, the overhead map, the snow's atlas and land
    constexpr U32 WRITE_BACK_IMAGES = 3;    // the copy target's three attachments
    constexpr U32 COPY_COLORS = 3;          // the copy target's attachments (the G-buffer's first three)
    constexpr U32 PIXEL_CHOICES = LLRHI::WET_LOOK_PIXEL_CHOICES;

    // The stencil test of each LLRHI::WetLookPixels, and the compute pass's name for it.
    constexpr LLVKFullscreen::StencilTest STENCIL_TESTS[PIXEL_CHOICES] =
    {
        {},                                             // everywhere
        { true, 0, LLRHI::STENCIL_AVATAR },             // not on avatars
        { true, LLRHI::STENCIL_AVATAR, LLRHI::STENCIL_AVATAR },   // on avatars
        { true, LLRHI::STENCIL_AVATAR_SKIN, LLRHI::STENCIL_AVATAR_SKIN },     // on avatars' bare skin
        { true, 0, LLRHI::STENCIL_SNOW },               // not on the snow's mesh
        { true, 0, LLRHI::STENCIL_AVATAR | LLRHI::STENCIL_SNOW },     // on neither
    };
    const char* const COMPUTE_NAMES[PIXEL_CHOICES] =
    {
        "wet look", "wet look not avatars", "wet look avatars", "wet look avatar skin", "wet look not snow", "wet look not avatars nor snow",
    };
    static_assert(LLRHI::WET_LOOK_NOT_AVATARS_NOR_SNOW == PIXEL_CHOICES - 1, "a stencil test and a compute pass for each LLRHI::WetLookPixels");

    // The write-back's pixels (where the compute pass drew), by its index in Renderer::mWriteBack; -1 for the others.
    constexpr LLRHI::WetLookPixels WRITE_BACK_PIXELS[] =
    {
        LLRHI::WET_LOOK_EVERYWHERE, LLRHI::WET_LOOK_NOT_AVATARS, LLRHI::WET_LOOK_NOT_SNOW, LLRHI::WET_LOOK_NOT_AVATARS_NOR_SNOW,
    };
    constexpr U32 WRITE_BACK_CHOICES = sizeof(WRITE_BACK_PIXELS) / sizeof(WRITE_BACK_PIXELS[0]);
    // The write-back's attachments: the G-buffer without the emissive one, with it, and with the motion vectors' too.
    constexpr U32 WRITE_BACK_TARGETS = 3;

    S32 writeBackIndex(LLRHI::WetLookPixels pixels)
    {
        for (U32 i = 0; i < WRITE_BACK_CHOICES; ++i)
        {
            if (WRITE_BACK_PIXELS[i] == pixels)
            {
                return (S32)i;
            }
        }
        return -1;
    }

    // The snow's glints (research/420): worked out only with a light direction that is a real unit vector.
    void setGlint(ComputeUniforms& uniforms, const LLRHI::WetLookCompute& pass)
    {
        const F32 light_length = sqrtf(pass.glint_light[0] * pass.glint_light[0] + pass.glint_light[1] * pass.glint_light[1] +
                                       pass.glint_light[2] * pass.glint_light[2]);
        if (!(pass.glint_cell_pixels > 0.f) || !std::isfinite(light_length) || light_length <= 0.5f ||
            !std::isfinite(pass.glint_local[0]) || !std::isfinite(pass.glint_local[1]) ||
            !std::isfinite(pass.glint_origin[0]) || !std::isfinite(pass.glint_origin[1]))
        {
            return;     // alpha 0 everywhere
        }
        uniforms.glint[0] = 1.f;
        // The levels' cells run from the finer level's (half to one of glint[1] pixels) to twice that: glint[1] is
        // twice the setting's, so the finest cell shown is the setting's (2 to 16 pixels).
        const F32 cell_pixels = llclamp(pass.glint_cell_pixels, 2.f, 16.f);
        uniforms.glint[1] = 2.f * cell_pixels;
        uniforms.glint[2] = std::isfinite(pass.glint_scale) ? llclamp(pass.glint_scale, 1.f, 16.f) : 1.f;
        // A point is about a pixel of the window's, a snapshot's a little bigger (the root of its scale), never
        // so big that it crosses its cell (the centre is 0.3 of the finest cell from its edge at the least).
        uniforms.glint[3] = llmax(1.f, llmin(sqrtf(uniforms.glint[2]), 0.3f * cell_pixels));
        uniforms.glint_local[0] = pass.glint_local[0];
        uniforms.glint_local[1] = pass.glint_local[1];
        uniforms.glint_local[2] = pass.glint_origin[0];
        uniforms.glint_local[3] = pass.glint_origin[1];
        for (U32 i = 0; i < 3; ++i)
        {
            uniforms.glint_light[i] = pass.glint_light[i] / light_length;
        }
    }

    // ------------------------------------------------------------------
    // The renderer

    class Renderer
    {
    public:
        bool compute(const LLRHI::WetLookCompute& pass);
        bool writeBack(const LLRHI::WetLookWriteBack& pass);

        // research/159 3.1 (--bake-shaders): the passes set up ahead of their first use.
        bool bake() { return ready() && motionWriteBackReady(); }   // the motion variant too (made lazily in a session)

    private:
        bool ready();

        bool mTried = false;
        bool mReady = false;
        LLVKFullscreen::Pass mCompute[PIXEL_CHOICES];
        // The write-back onto a G-buffer with the motion vectors' slot (research/373: five attachments; the emissive
        // one and the vectors are not written), made at the first such G-buffer (none while the vectors are off).
        bool motionWriteBackReady();

        // [0]: the G-buffer without the emissive attachment, [1]: with it, [2]: with it and the motion vectors' slot
        // (motionWriteBackReady); by WRITE_BACK_PIXELS.
        LLVKFullscreen::Pass mWriteBack[WRITE_BACK_TARGETS][WRITE_BACK_CHOICES];
        // The write-backs of one G-buffer's kind (the attachments it writes: colors), from source.
        bool initWriteBacks(U32 target, const char* source, U32 colors);
        std::string mWriteBackEmissive;     // the source of [1] and [2]
        bool mMotionTried = false;
        bool mMotionReady = false;
        bool mLoggedCompute = false;
        bool mLoggedWriteBack = false;
        // The textures each pass samples: kept so that no frame allocates them anew. (fix-round67 6)
        std::vector<LLVKTracker::GLName> mComputeSampled;
        std::vector<LLVKTracker::GLName> mWriteBackSampled;
    };

    Renderer sRenderer;

    // The write-backs' names, by the target's kind and WRITE_BACK_PIXELS (Pass::init keeps the pointer).
    const char* const WRITE_BACK_NAMES[WRITE_BACK_TARGETS][WRITE_BACK_CHOICES] =
    {
        { "wet look write-back", "wet look write-back not avatars", "wet look write-back not snow",
          "wet look write-back not avatars nor snow" },
        { "wet look write-back emissive", "wet look write-back emissive not avatars", "wet look write-back emissive not snow",
          "wet look write-back emissive not avatars nor snow" },
        { "wet look write-back motion", "wet look write-back motion not avatars", "wet look write-back motion not snow",
          "wet look write-back motion not avatars nor snow" },
    };

    bool Renderer::initWriteBacks(U32 target, const char* source, U32 colors)
    {
        // The first three written; the emissive attachment and the motion vectors (when there) kept.
        // (The base colour's alpha stays the G-buffer's own: the fullbright mix, the shadow's override. The copy target's
        // alpha is the snow's glint, research/420.)
        const VkColorComponentFlags write_three[LLVKFullscreen::MAX_COLORS] = { LLVKFullscreen::WRITE_RGB, LLVKFullscreen::WRITE_RGBA,
                                                                              LLVKFullscreen::WRITE_RGBA, 0, 0 };
        for (U32 i = 0; i < WRITE_BACK_CHOICES; ++i)
        {
            if (!mWriteBack[target][i].initColors(WRITE_BACK_NAMES[target][i], source, WRITE_BACK_IMAGES, colors, write_three,
                                                  STENCIL_TESTS[WRITE_BACK_PIXELS[i]]))
            {
                return false;
            }
        }
        return true;
    }

    bool Renderer::ready()
    {
        if (!mTried)
        {
            mTried = true;
            // The three attachments of the copy target, all written.
            const VkColorComponentFlags write_all[LLVKFullscreen::MAX_COLORS] = { LLVKFullscreen::WRITE_RGBA, LLVKFullscreen::WRITE_RGBA,
                                                                                LLVKFullscreen::WRITE_RGBA, 0, 0 };
            const std::string write_back = std::string("#version 450\n") + WRITE_BACK_BODY;
            mWriteBackEmissive = std::string("#version 450\n#define EMISSIVE_ATTACHMENT\n") + WRITE_BACK_BODY;
            const std::string compute = std::string(COMPUTE_HEAD) + LLVKRain::OVERHEAD_GLSL + LLVKWetLook::SNOW_NOISE_GLSL +
                                        LLVKWetLook::SNOW_LOOK_GLSL + LLVKSnow::TOP_GLSL + glintConstants() + rippleConstants() + COMPUTE_BODY;
            mReady = true;
            for (U32 i = 0; mReady && i < PIXEL_CHOICES; ++i)
            {
                mReady = mCompute[i].initColors(COMPUTE_NAMES[i], compute.c_str(), COMPUTE_IMAGES, COPY_COLORS, write_all, STENCIL_TESTS[i]);
            }
            mReady = mReady && initWriteBacks(0, write_back.c_str(), COPY_COLORS) &&
                     initWriteBacks(1, mWriteBackEmissive.c_str(), COPY_COLORS + 1);
            if (!mReady)
            {
                LL_WARNS("VKWetLook") << "The wet look passes could not be set up; they stay off" << LL_ENDL;
            }
        }
        return mReady;
    }

    bool Renderer::compute(const LLRHI::WetLookCompute& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        if (!ready() || !pass.depth_texture || !pass.diffuse_texture || !pass.specular_texture || !pass.normal_texture ||
            pass.pixels >= PIXEL_CHOICES)
        {
            return false;
        }
        // The overhead map only when there is one (a missing one is bound as a 1x1 white stand-in).
        const LLRHI::RainOverhead& map = pass.overhead;
        mComputeSampled.assign({ pass.depth_texture, pass.diffuse_texture, pass.specular_texture, pass.normal_texture });
        if (map.depth_texture)
        {
            mComputeSampled.push_back(map.depth_texture);
        }
        // The snow's top: both textures or none.
        const LLRHI::SnowTop& top = pass.snow_top;
        const bool snow_top = top.atlas && top.base;
        if (snow_top)
        {
            mComputeSampled.push_back(top.atlas);
            mComputeSampled.push_back(top.base);
        }
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mComputeSampled, target);
        if (!cmd)
        {
            return false;
        }

        ComputeUniforms uniforms = {};
        memcpy(uniforms.inverse_projection, pass.inverse_projection, sizeof(uniforms.inverse_projection));
        memcpy(uniforms.eye_to_world, pass.eye_to_world, sizeof(uniforms.eye_to_world));
        memcpy(uniforms.to_map, map.to_map, sizeof(uniforms.to_map));
        memcpy(uniforms.up, pass.up, sizeof(pass.up));
        uniforms.wet[0] = llclamp(pass.wetness, 0.f, 1.f);
        uniforms.wet[1] = llclamp(pass.darkening, 0.f, 1.f);
        uniforms.wet[2] = llclamp(pass.puddles, 0.f, 1.f);
        uniforms.wet[3] = llmax(pass.ripples, 0.f);
        LLVKFullscreen::depthToNDC(uniforms.depth_to_ndc);
        uniforms.map_info[0] = map.depth_texture ? 1.f : 0.f;
        uniforms.map_info[1] = llmax(map.cover_bias, 0.f);
        uniforms.map_info[3] = llmax(map.edge, 1e-4f);
        uniforms.map_info2[0] = uniforms.depth_to_ndc[0];
        uniforms.map_info2[1] = uniforms.depth_to_ndc[1];
        uniforms.map_info2[2] = llmax(map.normal_offset, 0.f);
        uniforms.map_shift[0] = map.rain_shift[0];
        uniforms.map_shift[1] = map.rain_shift[1];
        uniforms.size[0] = (S32)target.width;
        uniforms.size[1] = (S32)target.height;
        uniforms.time = pass.time;
        uniforms.ripple_rate = pass.ripple_rate > 0.f ? pass.ripple_rate : LLRHI::WET_LOOK_RIPPLE_RATE;
        uniforms.soaked = llclamp(pass.soaked, 0.f, 1.f);
        uniforms.water_height = std::isfinite(pass.water_height) ? pass.water_height : LLRHI::WET_LOOK_NO_WATER;
        uniforms.snow[0] = llclamp(pass.snow, 0.f, 1.f);
        uniforms.snow[1] = std::isfinite(pass.ripple_scale) ? llclamp(pass.ripple_scale, 1.f, 16.f) : 1.f;
        uniforms.look[0] = llclamp(pass.puddle_reflect, 0.f, 1.f);
        uniforms.look[1] = llclamp(pass.puddle_wobble, 0.f, 1.f);
        for (U32 i = 0; i < 4; ++i)
        {
            uniforms.wave_offset[i] = std::isfinite(pass.wave_offset[i]) ? pass.wave_offset[i] : 0.f;
        }
        setGlint(uniforms, pass);
        if (snow_top)
        {
            for (U32 r = 0; r < LLRHI::SNOW_RINGS; ++r)
            {
                uniforms.snow_ring[r][0] = top.rings[r].origin[0];
                uniforms.snow_ring[r][1] = top.rings[r].origin[1];
                uniforms.snow_ring[r][2] = top.rings[r].cell;
                uniforms.snow_ring[r][3] = (F32)LLRHI::SNOW_RING_CELLS[r];
            }
            uniforms.snow_base_box[0] = top.base_box.centre[0];
            uniforms.snow_base_box[1] = top.base_box.centre[1];
            uniforms.snow_base_box[2] = top.base_box.top;
            uniforms.snow_base_box[3] = top.base_box.half;
            uniforms.snow_offset[0] = pass.snow_offset[0];
            uniforms.snow_offset[1] = pass.snow_offset[1];
            uniforms.snow_offset[2] = 1.f;
        }

        // The scene depth is the target's own (shared): attached read-only and sampled in that layout.
        LLVKFullscreen::Image images[COMPUTE_IMAGES];
        images[0] = { pass.depth_texture, target.depth_read_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                                 : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        images[1].texture = pass.diffuse_texture;
        images[2].texture = pass.specular_texture;
        images[3].texture = pass.normal_texture;
        images[4].texture = map.depth_texture;      // 0: the stand-in (map_info.x 0: never read)
        images[5].texture = snow_top ? top.atlas : 0;       // 0: the stand-in (snow_offset.z 0: never read)
        images[6].texture = snow_top ? top.base : 0;
        // A stencil test needs the scene depth attached (its stencil holds the avatar mark).
        const bool drawn = (pass.pixels == LLRHI::WET_LOOK_EVERYWHERE || target.depth_read_only) &&
                           mCompute[pass.pixels].draw(cmd, target, &uniforms, sizeof(uniforms), images, COMPUTE_IMAGES);
        LLVKTracker::endPass();
        if (drawn && !mLoggedCompute)
        {
            mLoggedCompute = true;
            LL_INFOS("VKWetLook") << "Wet look: " << target.width << "x" << target.height << ", " << target.color_count
                                  << " attachments, depth format " << (U32)target.depth_format
                                  << (target.stencil ? " with" : " without") << " stencil" << LL_ENDL;
        }
        return drawn;
    }

    bool Renderer::motionWriteBackReady()
    {
        if (!mMotionTried)
        {
            mMotionTried = true;
            mMotionReady = initWriteBacks(2, mWriteBackEmissive.c_str(), COPY_COLORS + 2);
            if (!mMotionReady)
            {
                LL_WARNS("VKWetLook") << "The wet look's write-back onto a G-buffer with motion vectors could not be set up" << LL_ENDL;
            }
        }
        return mMotionReady;
    }

    bool Renderer::writeBack(const LLRHI::WetLookWriteBack& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        const S32 choice = writeBackIndex(pass.pixels);
        if (!ready() || !pass.diffuse_texture || !pass.specular_texture || !pass.normal_texture || choice < 0)
        {
            return false;
        }
        mWriteBackSampled.assign({ pass.diffuse_texture, pass.specular_texture, pass.normal_texture });
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mWriteBackSampled, target);
        if (!cmd)
        {
            return false;
        }
        bool drawn = false;
        if (target.color_count >= COPY_COLORS && target.color_count <= COPY_COLORS + 2 &&
            (target.color_count < COPY_COLORS + 2 || motionWriteBackReady()))
        {
            const WriteBackUniforms uniforms = {};
            LLVKFullscreen::Image images[WRITE_BACK_IMAGES];
            images[0].texture = pass.diffuse_texture;
            images[1].texture = pass.specular_texture;
            images[2].texture = pass.normal_texture;
            LLVKFullscreen::Pass& draw_pass = mWriteBack[target.color_count - COPY_COLORS][choice];
            drawn = draw_pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, WRITE_BACK_IMAGES);
        }
        LLVKTracker::endPass();
        if (drawn && !mLoggedWriteBack)
        {
            mLoggedWriteBack = true;
            LL_INFOS("VKWetLook") << "Wet look: written back into the G-buffer, " << target.color_count << " attachments" << LL_ENDL;
        }
        return drawn;
    }

    bool record_compute(const LLRHI::WetLookCompute& pass)
    {
        return sRenderer.compute(pass);
    }

    bool record_write_back(const LLRHI::WetLookWriteBack& pass)
    {
        return sRenderer.writeBack(pass);
    }
}

void LLVKWetLook::install()
{
    if (!LLRHI::sWetLook)
    {
        LL_INFOS("VKWetLook") << "Wet look off (LLRHI_WET_LOOK=0)" << LL_ENDL;
        return;
    }
    LLRHI::sWetLookCompute = &record_compute;
    LLRHI::sWetLookWriteBack = &record_write_back;
    LLVKShader::addBakeStep("wet look", []() { std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock()); return sRenderer.bake(); });   // research/159 3.1
}
