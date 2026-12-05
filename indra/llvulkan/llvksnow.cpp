/**
 * @file llvksnow.cpp
 * @brief Snow with a real height (research/403, stage 1) recorded directly
 *        in Vulkan: the passes that make the snow's height field, and the
 *        snow's mesh in the G-buffer.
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

#include "llvksnow.h"

#include "llrhi.h"
#include "llrhisnow.h"
#include "llvkdevice.h"
#include "llvkfullscreen.h"
#include "llvkmirror.h"
#include "llvkshader.h"
#include "llvksnowmesh.h"
#include "llvksnowray.h"
#include "llvksnowshell.h"
#include "llvktracker.h"
#include "llvkwetlook.h"

#include "vk_mem_alloc.h"
#include "llvkdispatch.h"     // after VMA: it declares members with Vulkan function names

#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

const char* const LLVKSnow::TOP_GLSL = R"GLSL(
// The snow's top (research/403 sections 4.1, 4.4, 4.5): the base plus the ring atlas's height.
const float SNOW_NO_TERRAIN = -10000.0;         // LLRHI::SNOW_NO_TERRAIN
const float SNOW_NO_TERRAIN_BELOW = -5000.0;    // a height under this is SNOW_NO_TERRAIN
const float SNOW_BASE_MAP = 1024.0;             // LLRHI::SNOW_MAP_RESOLUTION: the base T's texels across
const float SNOW_TOP_UNKNOWN = -1.0;            // LLRHI::SNOW_HEIGHT_UNKNOWN
// LLRHI::SNOW_HEIGHT_INSIDE: a vertex inside what stands on the land holds this less how far (m) the mesh puts it
// under the land; a height at or under SNOW_TOP_INSIDE_FROM is one.
const float SNOW_TOP_INSIDE = -2.0;
const float SNOW_TOP_INSIDE_FROM = -1.5;
const float SNOW_MESH_MIN_SHARE = 0.25;         // LLRHI::SNOW_MESH_MIN_SHARE
const int SNOW_RING_ROW[3] = int[3](0, 171, 342);   // LLRHI::SNOW_RING_ROW
// Four texels of the base this far (m) apart step (LLRHI::SNOW_BASE_STEP_LIMIT: the seeds' own step): a roof's, a
// wall's, a box's edge, whose face lies at the texels' boundary. The base is not blended up the face there.
const float SNOW_BASE_STEP_BLEND = 0.25;
// A point this close (a share of a texel) to the boundary of two texels lies on it: the mesh's vertices sit on the
// texels' corners (the rings' lattices are whole texels, the box's centre whole 3 m), and a float's rounding must not
// pick a side.
const float SNOW_BASE_TIE = 0.002;
// Against what stands on the base the snow's face goes into the ground by it (research/403 section 13): a vertex
// past the face goes SNOW_INSIDE_SINK_SHARE x its distance past the face / SNOW_FACE_FROM_LAND (half a texel: from a
// texel's centre to its edge) x the snow beside it under the ground, at most SNOW_INSIDE_SINK_MOST_SHARE x that snow
// (the ring pass's vertices inside what the opening took off T, and the mesh's corners over a step of T).
const float SNOW_FACE_FROM_LAND = 0.046875;
const float SNOW_INSIDE_SINK_SHARE = 1.25;
const float SNOW_INSIDE_SINK_MOST_SHARE = 5.0;

// The base T's four texels around agent xy (x: the lower left, y: right, z: upper left, w: right; each the z the
// snow lies on at its centre: the land, or the top of a roof, a floor, what is wide enough to carry snow) and where
// xy lies between their centres; false outside the map. box: xy the map's centre, w half its span (the map's texel
// (i, j) centre is at the box's corner plus (i + 0.5, j + 0.5) texels).
bool snowBaseTexels(sampler2D base_map, vec2 p, vec4 box, out vec4 texels, out vec2 f)
{
    vec2 t = ((p - box.xy) / box.w * 0.5 + 0.5) * SNOW_BASE_MAP - 0.5;
    texels = vec4(SNOW_NO_TERRAIN);
    f = vec2(0.0);
    if (t.x < 0.0 || t.y < 0.0 || t.x > SNOW_BASE_MAP - 1.0 || t.y > SNOW_BASE_MAP - 1.0)
    {
        return false;
    }
    ivec2 i = min(ivec2(floor(t)), ivec2(int(SNOW_BASE_MAP) - 2));
    f = t - vec2(i);
    texels = vec4(texelFetch(base_map, i, 0).r, texelFetch(base_map, i + ivec2(1, 0), 0).r,
                  texelFetch(base_map, i + ivec2(0, 1), 0).r, texelFetch(base_map, i + ivec2(1, 1), 0).r);
    return true;
}

// Whether four texels of the base step (SNOW_BASE_STEP_BLEND).
bool snowBaseStepping(vec4 texels)
{
    return max(max(texels.x, texels.y), max(texels.z, texels.w)) - min(min(texels.x, texels.y), min(texels.z, texels.w)) >
           SNOW_BASE_STEP_BLEND;
}

// Which of four texels (snowBaseTexels' order) a point at f between their centres lies in, as its offset from the
// lower left one; on a boundary of two or four (SNOW_BASE_TIE), the lowest of them (the foot of a face: the snow
// lies up to the face whichever way the wall stands).
ivec2 snowBaseNearest(vec4 q, vec2 f)
{
    bvec2 low = lessThanEqual(f, vec2(0.5 + SNOW_BASE_TIE));
    bvec2 high = greaterThanEqual(f, vec2(0.5 - SNOW_BASE_TIE));
    ivec2 best = ivec2(0, 0);
    float least = 1.0e30;
    if (low.x && low.y && q.x < least)
    {
        least = q.x;
        best = ivec2(0, 0);
    }
    if (high.x && low.y && q.y < least)
    {
        least = q.y;
        best = ivec2(1, 0);
    }
    if (low.x && high.y && q.z < least)
    {
        least = q.z;
        best = ivec2(0, 1);
    }
    if (high.x && high.y && q.w < least)
    {
        best = ivec2(1, 1);
    }
    return best;
}

// The texel at offset o of four (snowBaseTexels' order).
float snowBaseTexelOf(vec4 q, ivec2 o)
{
    return o.y == 0 ? (o.x == 0 ? q.x : q.y) : (o.x == 0 ? q.z : q.w);
}

// The base T's z at agent xy (research/403 section 4.3): bilinear over the four texels around it, except where they
// step: there the texel xy lies in (the face at their boundary; no height between the ground and the top of a wall
// up its face; on the boundary the foot's, snowBaseNearest). SNOW_NO_TERRAIN outside the map or where one of the
// four holds none. `lowest`: the least of the four (the foot of a face there).
float snowBaseFetch(sampler2D base_map, vec2 p, vec4 box, out float lowest)
{
    vec4 q;
    vec2 f;
    bool inside = snowBaseTexels(base_map, p, box, q, f);
    lowest = min(min(q.x, q.y), min(q.z, q.w));
    if (!inside || lowest < SNOW_NO_TERRAIN_BELOW)
    {
        lowest = SNOW_NO_TERRAIN;
        return SNOW_NO_TERRAIN;
    }
    if (snowBaseStepping(q))
    {
        return snowBaseTexelOf(q, snowBaseNearest(q, f));
    }
    return mix(mix(q.x, q.y, f.x), mix(q.z, q.w, f.x), f.y);
}

float snowBaseFetch(sampler2D base_map, vec2 p, vec4 box)
{
    float lowest;
    return snowBaseFetch(base_map, p, box, lowest);
}

// The base T's texel agent xy lies in, as snowBaseNearest picks it (SNOW_NO_TERRAIN outside the map): one texel read
// off the texels' boundaries, the four on one (SNOW_BASE_TIE).
float snowBaseTexelFetch(sampler2D base_map, vec2 p, vec4 box)
{
    vec2 t = ((p - box.xy) / box.w * 0.5 + 0.5) * SNOW_BASE_MAP - 0.5;
    if (t.x < 0.0 || t.y < 0.0 || t.x > SNOW_BASE_MAP - 1.0 || t.y > SNOW_BASE_MAP - 1.0)
    {
        return SNOW_NO_TERRAIN;
    }
    if (all(greaterThan(abs(fract(t) - vec2(0.5)), vec2(SNOW_BASE_TIE))))
    {
        return texelFetch(base_map, min(ivec2(floor(t + 0.5)), ivec2(int(SNOW_BASE_MAP) - 1)), 0).r;
    }
    vec4 q;
    vec2 f;
    return snowBaseTexels(base_map, p, box, q, f) ? snowBaseTexelOf(q, snowBaseNearest(q, f)) : SNOW_NO_TERRAIN;
}

// Ring r's vertex v's height (m; SNOW_TOP_UNKNOWN where the maps do not reach it, SNOW_TOP_INSIDE's inside what
// stands on the land).
float snowRingVertex(sampler2D atlas, int r, ivec2 v)
{
    return texelFetch(atlas, ivec2(v.x, SNOW_RING_ROW[r] + v.y), 0).r;
}

bool snowTopInside(float h)
{
    return h <= SNOW_TOP_INSIDE_FROM;
}

// Whether a vertex's height is not known (the maps do not reach it): below 0, not inside.
bool snowTopUnknown(float h)
{
    return h < 0.0 && !snowTopInside(h);
}

// Ring r's inner box (r 0 or 1), in its vertex indices: xy the first, zw the last vertex on the next ring's
// lattice. The cells inside are the finer ring's, the cells outside the coarser one's: the box's sides lie
// on both lattices, so no cell is drawn twice and none is left out. ring[r]: xy the origin (agent m), z the
// cell (m), w the cells across; the next ring's origin is a whole number k of this ring's cells off, and a
// vertex i is on its lattice when i + k is even.
ivec4 snowInnerBox(vec4 ring[3], int r)
{
    ivec2 k = ivec2(round((ring[r].xy - ring[r + 1].xy) / ring[r].z));
    ivec2 n = ivec2(int(ring[r].w));
    return ivec4(k & 1, n - ((n + k) & 1));
}

// The same box in the next ring's vertex indices.
ivec4 snowInnerBoxOuter(vec4 ring[3], int r)
{
    ivec2 k = ivec2(round((ring[r].xy - ring[r + 1].xy) / ring[r].z));
    ivec4 box = snowInnerBox(ring, r);
    return ivec4((box.xy + k) / 2, (box.zw + k) / 2);
}

// The snow's height at agent xy, bilinear over the cell of the finest ring whose inner part holds it, and that
// ring's cell size; SNOW_TOP_UNKNOWN where none does or a corner is unknown or inside what stands on the land
// (there the mesh's face goes down into the ground by the wall: nothing beside it is taken for buried).
float snowTopHeightAt(sampler2D atlas, vec4 ring[3], vec2 p, out float cell)
{
    cell = ring[2].z;
    for (int r = 0; r < 3; ++r)
    {
        vec2 g = (p - ring[r].xy) / ring[r].z;
        ivec4 box = r < 2 ? snowInnerBox(ring, r) : ivec4(0, 0, int(ring[2].w), int(ring[2].w));
        if (any(lessThan(g, vec2(box.xy))) || any(greaterThanEqual(g, vec2(box.zw))))
        {
            continue;
        }
        cell = ring[r].z;
        ivec2 i = ivec2(floor(g));
        vec2 f = g - vec2(i);
        float a = snowRingVertex(atlas, r, i);
        float b = snowRingVertex(atlas, r, i + ivec2(1, 0));
        float c = snowRingVertex(atlas, r, i + ivec2(0, 1));
        float d = snowRingVertex(atlas, r, i + ivec2(1, 1));
        if (min(min(a, b), min(c, d)) < 0.0)
        {
            return SNOW_TOP_UNKNOWN;
        }
        return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
    }
    return SNOW_TOP_UNKNOWN;
}
)GLSL";

namespace
{
    // ------------------------------------------------------------------
    // Shaders. Each pass is its head (the uniform block, the textures, the output), the shared helpers
    // (COMMON), and its body. A "box" in the shaders is a vec4: xy the map's centre (agent m), z its top (agent
    // m), w half its span (m). Texels are read as texelFetch reads them (GL's rows: y up).

    const char* const COMMON = R"GLSL(
const float MAP = 1024.0;               // LLRHI::SNOW_MAP_RESOLUTION
const float DEPTH_RANGE = 200.0;        // LLRHI::SNOW_MAP_RANGE
const float NO_SURFACE = 0.99999;       // a depth texel the map was cleared to
const float UNKNOWN = -1.0;             // LLRHI::SNOW_HEIGHT_UNKNOWN

// The agent xy at the centre of texel (whole numbers) of a map's box.
vec2 texelToAgent(vec2 texel, vec4 box)
{
    return box.xy + ((texel + 0.5) / MAP * 2.0 - 1.0) * box.w;
}

// Where agent xy lies in a map's box, in texels with the texel centres on whole numbers.
vec2 agentToTexel(vec2 p, vec4 box)
{
    return ((p - box.xy) / box.w * 0.5 + 0.5) * MAP - 0.5;
}

bool insideMap(ivec2 texel)
{
    return texel.x >= 0 && texel.y >= 0 && texel.x < int(MAP) && texel.y < int(MAP);
}

// The agent z of the surface a depth texel holds (the shadow caster path's orthographic depth, from the
// box's top down DEPTH_RANGE m; LLVKFullscreen::depthToNDC).
float depthToZ(float stored, vec4 box, vec2 depth_to_ndc)
{
    return box.z - (stored * depth_to_ndc.x + depth_to_ndc.y + 1.0) * 0.5 * DEPTH_RANGE;
}

// The cross-fade of a distance field: from previous to current over `rise` seconds where it grows (snow
// comes up), `fall` where it shrinks (snow goes down).
float mixField(float previous, float current, float seconds, float rise, float fall)
{
    float duration = current < previous ? fall : rise;
    return previous + (current - previous) * clamp(seconds / max(duration, 1e-3), 0.0, 1.0);
}

// Both distances of a field: x to the nearest hard texel (the snow comes up as it grows), y to the nearest land
// (the snow goes down as it grows).
vec2 mixFields(vec2 previous, vec2 current, float seconds, float rise, float fall)
{
    return vec2(mixField(previous.x, current.x, seconds, rise, fall),
                -mixField(-previous.y, -current.y, seconds, rise, fall));
}
)GLSL";

    // Base (research/403 section 4.3, stage 2): the base T, the height the snow lies on, in passes over R32F maps of the
    // snow map's size: PREP (the snow map's surface or the land, whichever is higher), then the closing (a dilation, an
    // erosion: the gaps narrower than the structuring square are filled) and the opening (an erosion, a dilation:
    // what is narrower than it, a post, a rail, a thin wall, is taken off) as separate passes along x and y, then RESTORE (the
    // corners the opening cut give back, not under the land); then BAKE and MIX, the cross-fade of the base the last frame showed into the chain's.
    // Needs TOP_GLSL's constants and COMMON.
    const char* const BASE_HEAD = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowBase
{
    vec4 snow_box;              // the maps' box, and the terrain texture's
    vec4 info;                  // x: the op (LLRHI::SnowBaseOp), y: MORPH's radius (texels), z: 1 for a dilation
    ivec4 shift;                // xy: MORPH's direction; BAKE: where this texel is in `a`, from this texel
    vec4 mix_info;              // x: seconds since the chain's T was made, y: rise (s), z: fall (s)
    vec2 depth_to_ndc;
    vec2 prep_info;             // x: PREP takes the snow map's surface (1, PlusSnowOnObjects) or the land alone (0)
} u;

layout(set = 0, binding = 1) uniform sampler2D snow_depth;
layout(set = 0, binding = 2) uniform sampler2D terrain;
layout(set = 0, binding = 3) uniform sampler2D map_a;
layout(set = 0, binding = 4) uniform sampler2D map_b;

layout(location = 0) out vec4 frag_base;
)GLSL";

    // The land's z at agent xy, by the land mesh's two triangles to a metre square (LLSurface::resolveHeightRegion);
    // SNOW_NO_TERRAIN where a corner has no land. The terrain texture's point (i, j) is at the box's corner plus
    // (i, j) m. box: xy the centre, w half the span.
    const char* const TERRAIN_GLSL = R"GLSL(
const float SNOW_TERRAIN_LAST_CELL = 95.0;      // LLRHI::SNOW_TERRAIN_POINTS - 2

float snowTerrainAt(sampler2D terrain_map, vec2 p, vec4 box)
{
    vec2 f = p - box.xy + box.w;
    ivec2 i = ivec2(clamp(floor(f), vec2(0.0), vec2(SNOW_TERRAIN_LAST_CELL)));
    vec2 d = clamp(f - vec2(i), 0.0, 1.0);
    float lb = texelFetch(terrain_map, i, 0).r;
    float rb = texelFetch(terrain_map, i + ivec2(1, 0), 0).r;
    float lt = texelFetch(terrain_map, i + ivec2(0, 1), 0).r;
    float rt = texelFetch(terrain_map, i + ivec2(1, 1), 0).r;
    if (min(min(lb, rb), min(lt, rt)) < SNOW_NO_TERRAIN_BELOW)
    {
        return SNOW_NO_TERRAIN;
    }
    return d.y > d.x ? lb + d.x * (rt - lt) + d.y * (lt - lb) : lb + d.x * (rb - lb) + d.y * (rt - rb);
}
)GLSL";

    const char* const BASE_BODY = R"GLSL(
const int OP_PREP = 0;
const int OP_MORPH = 1;
const int OP_BAKE = 2;
const int OP_RESTORE = 4;
const int RESTORE_REACH = 2;            // LLRHI::SNOW_BASE_RESTORE_REACH
const float RESTORE_LEVEL = 0.04;       // LLRHI::SNOW_BASE_RESTORE_LEVEL
const float RESTORE_PLANE = 0.02;       // LLRHI::SNOW_BASE_RESTORE_PLANE
const float OPEN_SHIFT = 4.0;           // 2 * LLRHI::SNOW_BASE_OPEN_RADIUS: the most the opening shifts a surface (texels)
const int PLANE_REACH = 1;              // the plane's square: 3 by 3

// The land's z under a texel's centre; SNOW_NO_TERRAIN where there is none.
float landAt(ivec2 p)
{
    return snowTerrainAt(terrain, texelToAgent(vec2(p), u.snow_box), u.snow_box);
}

// The higher of the snow map's surface and the land: the map's surface may lie a little under the land (the land
// mesh's LOD) and a texel the map left empty (no surface) holds the land. None where there is no land. The land alone
// where what stands on it is not taken in (prep_info.x 0, PlusSnowOnObjects off: no snow on roofs and floors).
float prep(ivec2 p)
{
    float land = landAt(p);
    if (land < SNOW_NO_TERRAIN_BELOW)
    {
        return SNOW_NO_TERRAIN;
    }
    if (u.prep_info.x < 0.5)
    {
        return land;
    }
    float stored = texelFetch(snow_depth, p, 0).r;
    return stored >= NO_SURFACE ? land : max(land, depthToZ(stored, u.snow_box, u.depth_to_ndc));
}

// The lowest (erosion) or highest (dilation) of the texels within the radius along the direction; the map's edge repeats.
float morph(ivec2 p)
{
    ivec2 direction = u.shift.xy;
    int radius = int(u.info.y + 0.5);
    bool dilation = u.info.z > 0.5;
    float best = texelFetch(map_a, p, 0).r;
    for (int i = 1; i <= radius; ++i)
    {
        float before = texelFetch(map_a, clamp(p - direction * i, ivec2(0), ivec2(int(MAP) - 1)), 0).r;
        float after = texelFetch(map_a, clamp(p + direction * i, ivec2(0), ivec2(int(MAP) - 1)), 0).r;
        best = dilation ? max(best, max(before, after)) : min(best, min(before, after));
    }
    return best;
}

// The closed T (b) at a texel, clamped to the map.
float closedAt(ivec2 p)
{
    return texelFetch(map_b, clamp(p, ivec2(0), ivec2(int(MAP) - 1)), 0).r;
}

// The opened T (a) where the opening kept it; where it took something off (the closed T, b, is higher), the closed one when a
// surface goes on to it from a texel q within RESTORE_REACH texels (not more than a step from this one's height: a cheap first cut)
// as a plane: q is intact (the opened T there is the closed one; for a surface over the land by more than a step, also under it by up
// to the shift of a pitched surface, OPEN_SHIFT texels of its gradient: the opening shifts a roof's eave along the fall), the closed
// T round q (3 by 3) lies on a plane (within RESTORE_PLANE), and that plane carried to this texel is at this one's closed T (within
// RESTORE_LEVEL). That gives back the corners, the ends and the ridge of a roof the opening's square cut, flat or pitched (research/433).
// On a flat surface what stands over it (a kerb, a stone, a rail, a log, a gutter on a floor: the plane carried to it is under it by its
// height) stays off, and so does a post by a wall (the wall's plane is far from the post's top). On a pitched roof or a steep slope it may
// not: a thin board on a pitched roof, or a thing over the land by more than a step on a slope, gets its snow by the shift allowance, and
// a low thing on a steep slope (from about 30 degrees) gets what the opening's own bumps join to; what it is given is at most its
// height (accepted: snow lying on a thin thing there looks natural; held by count in snowedge_check). What is lower than the plane by no
// more than the level (0.04 m) is given back with it. Not under the land. Costs: landAt (4 reads of the land) for every texel, and for a
// texel the opening cut, up to (2 * RESTORE_REACH + 1)^2 texels each 1 read, then 4 for the gradient and 9 for the plane (3 by 3, shared).
float restore(ivec2 p)
{
    float opened = texelFetch(map_a, p, 0).r;
    float closed = texelFetch(map_b, p, 0).r;
    float best = opened;
    float land = landAt(p);
    // a surface over the land by more than a step may be opened to a shifted copy of itself (a pitched roof's eave): the opened T
    // at q may be under the closed one by what that shift makes; a low thing (a log, a kerb, a stone on a slope) is not given that
    float shift = closed - land > SNOW_BASE_STEP_BLEND ? OPEN_SHIFT : 0.0;
    if (closed > opened + 1.0e-4 && closed >= SNOW_NO_TERRAIN_BELOW)
    {
        bool level = false;
        for (int j = -RESTORE_REACH; j <= RESTORE_REACH && !level; ++j)
        {
            for (int i = -RESTORE_REACH; i <= RESTORE_REACH; ++i)
            {
                ivec2 q = p + ivec2(i, j);
                float qb = closedAt(q);
                if (qb < SNOW_NO_TERRAIN_BELOW || abs(qb - closed) > SNOW_BASE_STEP_BLEND)
                {
                    continue;
                }
                float gx = (closedAt(q + ivec2(1, 0)) - closedAt(q - ivec2(1, 0))) * 0.5;
                float gy = (closedAt(q + ivec2(0, 1)) - closedAt(q - ivec2(0, 1))) * 0.5;
                if (abs(qb - gx * float(i) - gy * float(j) - closed) > RESTORE_LEVEL)
                {
                    continue;
                }
                bool plane = qb - texelFetch(map_a, clamp(q, ivec2(0), ivec2(int(MAP) - 1)), 0).r <= 1.0e-4 + shift * (abs(gx) + abs(gy));
                for (int dv = -PLANE_REACH; dv <= PLANE_REACH && plane; ++dv)
                {
                    for (int du = -PLANE_REACH; du <= PLANE_REACH; ++du)
                    {
                        if (abs(closedAt(q + ivec2(du, dv)) - (qb + gx * float(du) + gy * float(dv))) > RESTORE_PLANE)
                        {
                            plane = false;
                            break;
                        }
                    }
                }
                if (plane)
                {
                    level = true;
                    break;
                }
            }
        }
        if (level)
        {
            best = closed;
        }
    }
    return land < SNOW_NO_TERRAIN_BELOW ? SNOW_NO_TERRAIN : max(best, land);
}

// What the last frame showed in this texel's place, or this chain's (b) where that did not reach or holds none.
float bake(ivec2 p)
{
    float now = texelFetch(map_b, p, 0).r;
    ivec2 q = p + u.shift.xy;
    if (now < SNOW_NO_TERRAIN_BELOW || !insideMap(q))
    {
        return now;
    }
    float before = texelFetch(map_a, q, 0).r;
    return before < SNOW_NO_TERRAIN_BELOW ? now : before;
}

// The baked one (a) into this chain's (b): up over `rise` seconds, down over `fall`; b where either holds none.
float mixBase(ivec2 p)
{
    float before = texelFetch(map_a, p, 0).r;
    float now = texelFetch(map_b, p, 0).r;
    if (before < SNOW_NO_TERRAIN_BELOW || now < SNOW_NO_TERRAIN_BELOW)
    {
        return now;
    }
    return mixField(before, now, u.mix_info.x, u.mix_info.y, u.mix_info.z);
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    int op = int(u.info.x + 0.5);
    float z = op == OP_PREP ? prep(p)
            : (op == OP_MORPH ? morph(p) : (op == OP_BAKE ? bake(p) : (op == OP_RESTORE ? restore(p) : mixBase(p))));
    frag_base = vec4(z, 0.0, 0.0, 0.0);
}
)GLSL";

    // Cover: the rain map's surface over the snow map's by more than the bias, this time and the time before.
    // The cover memory, R8: 0.5 when covered now, plus 0.25 when it was before (the last memory's "now").
    const char* const COVER_HEAD = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowCover
{
    vec4 rain_box;
    vec4 snow_box;
    vec4 info;                  // x: the bias (m), y: 1 with a previous memory
    ivec4 shift;                // xy: where this texel is in the previous memory, from this texel
    vec2 depth_to_ndc;
    vec2 unused;
} u;

layout(set = 0, binding = 1) uniform sampler2D rain_depth;
layout(set = 0, binding = 2) uniform sampler2D snow_depth;
layout(set = 0, binding = 3) uniform sampler2D previous;

layout(location = 0) out vec4 frag_cover;
)GLSL";

    const char* const COVER_BODY = R"GLSL(
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    float covered = 0.0;
    float rain_stored = texelFetch(rain_depth, p, 0).r;
    if (rain_stored < NO_SURFACE)
    {
        float rain_z = depthToZ(rain_stored, u.rain_box, u.depth_to_ndc);
        vec2 xy = texelToAgent(vec2(p), u.rain_box);
        ivec2 q = ivec2(floor(agentToTexel(xy, u.snow_box) + 0.5));
        if (insideMap(q))
        {
            float snow_stored = texelFetch(snow_depth, q, 0).r;
            if (snow_stored < NO_SURFACE)
            {
                covered = rain_z > depthToZ(snow_stored, u.snow_box, u.depth_to_ndc) + u.info.x ? 1.0 : 0.0;
            }
        }
    }
    float was = 0.0;
    if (u.info.y > 0.5)
    {
        ivec2 b = p + u.shift.xy;
        if (insideMap(b))
        {
            was = texelFetch(previous, b, 0).r > 0.45 ? 1.0 : 0.0;     // the previous memory's "now"
        }
    }
    frag_cover = vec4(0.5 * covered + 0.25 * was, 0.0, 0.0, 0.0);
}
)GLSL";

    // The base (needs TOP_GLSL, the head's `base_map` and SNOW_BASE_BOX); follows TOP_GLSL in the seed, ring and
    // mesh passes.
    const char* const BASE_GLSL = R"GLSL(
// The base: the height the snow lies on at agent xy (SNOW_NO_TERRAIN where there is none): the processed top of
// what is wide enough to carry snow, the land, a roof, a floor (the base T, snowBaseFetch of the pass's `base_map`
// and SNOW_BASE_BOX, which the pass's head defines; the wet look has its own). Everything that needs the base goes
// through this one function (research/424-s1.md section 8).
float snowBaseAt(vec2 p)
{
    return snowBaseFetch(base_map, p, SNOW_BASE_BOX);
}

// The texel of the base agent xy lies in.
float snowBaseTexelAt(vec2 p)
{
    return snowBaseTexelFetch(base_map, p, SNOW_BASE_BOX);
}

// Where the base steps at agent xy (snowBaseStepping), the offset of the texel it reads there from the lower left of
// the four (snowBaseNearest); (-1, -1) where it does not (it blends them).
ivec2 snowBaseNearestAt(vec2 p)
{
    vec4 q;
    vec2 f;
    return snowBaseTexels(base_map, p, SNOW_BASE_BOX, q, f) && snowBaseStepping(q) ? snowBaseNearest(q, f) : ivec2(-1);
}

// A kink of the base along an axis (m: the change over the half metre beyond a texel less the change over the half
// metre before it; 0 on any even slope, however steep) from SNOW_BASE_STEP_FROM fades that axis's slope out, and at
// SNOW_BASE_STEP_TO it is none: a step (the edge of a roof, the foot of a wall) is not a slope that thins the snow or
// makes the texel too steep. A smooth fade, so that a step of 0.5 to 1 m does not jump from a slope to none.
const float SNOW_BASE_STEP_FROM = 0.5;
const float SNOW_BASE_STEP_TO = 1.0;

float snowBaseAxisSlope(float before, float here, float beyond)
{
    float kink = abs((beyond - here) - (here - before));
    return (beyond - before) * (1.0 - smoothstep(SNOW_BASE_STEP_FROM, SNOW_BASE_STEP_TO, kink));
}

// The base's slope at agent xy (rise per metre in x and y, over a metre across it). `known` false where a
// point of it has no land (the slope is then huge: the seed pass takes it for too steep). `objects`: T takes in what
// stands on the land (PlusSnowOnObjects); then, where the base steps along an axis (a roof's edge, a thick wall's foot:
// the seeds' step test and the distance field deal with those) that axis's slope is 0, and an even slope of any
// steepness keeps its own (a 69 degree cliff is too steep, not a step). Without it T is the land alone, whose kinks are
// the land's own (a cliff's top and foot): the plain difference across, as the snow on the land always had it.
vec2 snowBaseSlope(vec2 p, bool objects, out bool known)
{
    float c = snowBaseAt(p);
    float e = snowBaseAt(p + vec2(0.5, 0.0));
    float w = snowBaseAt(p - vec2(0.5, 0.0));
    float n = snowBaseAt(p + vec2(0.0, 0.5));
    float s = snowBaseAt(p - vec2(0.0, 0.5));
    known = min(min(min(e, w), min(n, s)), c) >= SNOW_NO_TERRAIN_BELOW;
    if (!known || !objects)
    {
        return vec2(e - w, n - s);
    }
    return vec2(snowBaseAxisSlope(w, c, e), snowBaseAxisSlope(s, c, n));
}
)GLSL";

    // Seeds: xy the hard texels' own texel coordinates, zw the land's; (-1, -1) where the texel is not one.
    const char* const SEED_HEAD = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowSeed
{
    vec4 snow_box;              // the snow map's box, and the base T's
    vec4 rain_box;              // the cover memory's box
    vec4 info;                  // x: the water's height (agent z), y: 1 with a cover memory, z: how far over the land a surface is
                                // still the land (m), w: tan of the steepest slope that holds snow
    vec4 limits;                // x: the largest step between neighbouring texels (m), y: how far over the water snow lies (m)
    vec2 depth_to_ndc;
    vec2 base_info;             // x: 1 when the base T takes in what stands on the land (PlusSnowOnObjects), 0: the land alone
} u;

layout(set = 0, binding = 1) uniform sampler2D snow_depth;
layout(set = 0, binding = 2) uniform sampler2D base_map;
layout(set = 0, binding = 3) uniform sampler2D cover;
#define SNOW_BASE_BOX u.snow_box

layout(location = 0) out vec4 frag_seed;
)GLSL";

    const char* const SEED_BODY = R"GLSL(
const float STATIC_COVER = 0.7;             // the cover memory's both bits (0.75)

// A texel's kind (research/403 section 4.3). HARD: no snow, and the snow beside it ends at the angle of repose
// (water, slopes too steep, the static cover, the edge the land alone drops off, no surface or base). SOFT: something
// narrower than the base T carries stands on it (a post, a rail, a thin wall, a rock's spike: the opening took it
// off T): no snow on it, but the snow beside it lies against it at its full height (the ring pass lets it into the
// texel a little). LAND: the base (the land, a roof, a floor), which carries snow.
const int KIND_LAND = 0;
const int KIND_SOFT = 1;
const int KIND_HARD = 2;

int texelKind(ivec2 p)
{
    float stored = texelFetch(snow_depth, p, 0).r;
    if (stored >= NO_SURFACE)
    {
        return KIND_HARD;                       // no surface at all
    }
    float z = depthToZ(stored, u.snow_box, u.depth_to_ndc);
    vec2 xy = texelToAgent(vec2(p), u.snow_box);
    float land = snowBaseAt(xy);
    if (land < SNOW_NO_TERRAIN_BELOW)
    {
        return KIND_HARD;                       // no base under it
    }
    if (land < u.info.x + u.limits.y)
    {
        return KIND_HARD;                       // under the water (a pier's top, over it, is the base)
    }
    // Too steep for snow to lie on (the base's slope per metre); the ring pass thins it on the slopes below this.
    bool known;
    if (length(snowBaseSlope(xy, u.base_info.x > 0.5, known)) > u.info.w)
    {
        return KIND_HARD;
    }
    // Something stood over it, as the cover memory remembers (trees, glass roofs): no snow under it, as before.
    if (u.info.y > 0.5)
    {
        ivec2 c = ivec2(floor(agentToTexel(xy, u.rain_box) + 0.5));
        if (insideMap(c) && texelFetch(cover, c, 0).r > STATIC_COVER)
        {
            return KIND_HARD;
        }
    }
    if (z > land + u.info.z)
    {
        return KIND_SOFT;                       // the top is over the base: what stands on it, the opening took off
    }
    // A step down to a neighbouring texel (an edge the base drops off), by the base T on both sides (the snow map's
    // own texels: a gap the closing filled, between a deck's boards, a roof's seams, is no edge): with the land alone
    // (a cliff of it) a hard texel, the snow by it ending at the angle of repose as it always did. Where T takes in
    // what stands on the land (base_info.x: PlusSnowOnObjects) none: the snow on a roof, a table, a wall's top lies to
    // its edge at its full height (research/431; the mesh ends it a cell short of the face, EDGE_SINK under the edge:
    // topEdge). A step up is the foot of a wall: no hard texel of its own either way, and the distance field leaves a
    // hard texel at a face's top out for it (hardMetres): the snow at the foot of a thick wall, box or rock lies up to
    // it at its full height, as against a thin wall the opening took off, which stays soft.
    if (u.base_info.x < 0.5)
    {
        const ivec2 NEIGHBOURS[4] = ivec2[4](ivec2(1, 0), ivec2(-1, 0), ivec2(0, 1), ivec2(0, -1));
        for (int n = 0; n < 4; ++n)
        {
            ivec2 q = p + NEIGHBOURS[n];
            if (insideMap(q))
            {
                float other = texelFetch(base_map, q, 0).r;
                if (other >= SNOW_NO_TERRAIN_BELOW && other < land - u.limits.x)
                {
                    return KIND_HARD;
                }
            }
        }
    }
    return KIND_LAND;
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    int kind = texelKind(p);
    vec2 own = vec2(p);
    vec2 none = vec2(-1.0);
    frag_seed = vec4(kind == KIND_HARD ? own : none, kind == KIND_LAND ? own : none);
}
)GLSL";

    // Flood: one step of jump flooding, of both pairs at once (xy the hard texels, zw the land). Each texel takes,
    // for each pair, the nearest seed among its own and the eight a step away.
    const char* const FLOOD_SHADER = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowFlood
{
    ivec4 step_size;            // x: the step (texels)
} u;

layout(set = 0, binding = 1) uniform sampler2D source;

layout(location = 0) out vec4 frag_seed;

// The squared distance (texels) from p to a seed; very far where there is none.
float seedDistance(vec2 seed, vec2 p)
{
    return seed.x >= 0.0 ? dot(seed - p, seed - p) : 1.0e30;
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec2 here = vec2(p);
    ivec2 size = textureSize(source, 0);
    vec4 best = texelFetch(source, p, 0);
    vec2 best_distance = vec2(seedDistance(best.xy, here), seedDistance(best.zw, here));
    for (int j = -1; j <= 1; ++j)
    {
        for (int i = -1; i <= 1; ++i)
        {
            ivec2 q = p + ivec2(i, j) * u.step_size.x;
            if ((i == 0 && j == 0) || q.x < 0 || q.y < 0 || q.x >= size.x || q.y >= size.y)
            {
                continue;
            }
            vec4 seed = texelFetch(source, q, 0);
            vec2 d = vec2(seedDistance(seed.xy, here), seedDistance(seed.zw, here));
            if (d.x < best_distance.x)
            {
                best_distance.x = d.x;
                best.xy = seed.xy;
            }
            if (d.y < best_distance.y)
            {
                best_distance.y = d.y;
                best.zw = seed.zw;
            }
        }
    }
    frag_seed = best;
}
)GLSL";

    // Distance: from a texel to the seeds it holds, in metres, at most the far value: x to the nearest hard
    // texel, y to the nearest land, but only in a soft texel (what stands on the land): 0 on the land and in a
    // hard texel, so that the ring pass marks only what stands on the land as inside (the snow by the water or
    // the static cover ends at the angle of repose, not as a wall).
    const char* const DISTANCE_SHADER = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowDistance
{
    vec4 params;                // x: a texel's size (m), y: the far value (m), z: the step (m) a hard texel stands over its neighbour toward a
                                // texel to be a face's top, no edge of that texel, w: 1 when the base T takes in what stands on the land
                                // (PlusSnowOnObjects), 0: the land alone
    vec4 water;                 // x: the water's height plus WATER_MARGIN (agent z; very low: no water): a texel whose base lies under it is water
} u;

layout(set = 0, binding = 1) uniform sampler2D seeds;
layout(set = 0, binding = 2) uniform sampler2D base_map;    // the base T: the snow map's texels, as the seeds'

layout(location = 0) out vec4 frag_distance;

const float NO_BASE_BELOW = -5000.0;    // LLRHI::SNOW_NO_TERRAIN's: a base under this is none
// A hard texel on a surface this far (m) under the texel asked about ends no snow on it: the ground, the plants and the stones
// under a roof's gap (slats, a pergola, a balcony, an eave) are no edge of the roof's snow. Water is not one of these, however deep
// (the base of a water texel is the bed under it, so it is told by lying under the water's surface, u.water.x): it still ends the
// snow beside it at the angle of repose, a pier's and a quay's alike. The flood holds only the nearest seed, so a hard texel farther
// off at the roof's own level is not seen then (as for a face's top, below).
const float HARD_LOWER_DROP = 1.5;

float metres(vec2 seed, vec2 p)
{
    return seed.x < 0.0 ? u.params.y : min(length(seed - p) * u.params.x, u.params.y);
}

// The distance to the nearest hard texel, leaving it out where it is the top edge of a face toward this texel: its
// neighbour toward this texel more than the step under it (a thick wall's, a box's, a rock's, a roof's over the ground,
// on either side of it on a slope too, however high the ground there rises: the snow at their foot lies up to them at
// its full height, as it does against the soft ones; where T takes in what stands on the land, the edge a top drops
// off is no hard texel of its own (the seeds, research/431), so such a top's edge is hard for another reason: water,
// too steep, the static cover). A hard texel the slope alone lifts over this one (the static cover up a hill, a slope
// too steep) is no face: the snow below it still ends at the angle of repose from it. Only where T takes in what
// stands on the land (params.w):
// the land alone has no such faces (the snow by its cliffs ends at the angle of repose, as it always did). The flood
// holds only the nearest seed: a hard texel of the other kind farther off, behind the one left out, is not seen (the
// snow lies to the foot of the wall with no repose slope to the water behind it).
float hardMetres(vec2 seed, ivec2 p)
{
    if (seed.x >= 0.0 && u.params.w > 0.5)
    {
        ivec2 last = textureSize(base_map, 0) - 1;
        ivec2 at = clamp(ivec2(seed), ivec2(0), last);
        vec2 d = vec2(p) - seed;
        ivec2 toward = clamp(at + ivec2(floor(d / max(max(abs(d.x), abs(d.y)), 1.0) + 0.5)), ivec2(0), last);
        float own = texelFetch(base_map, p, 0).r;
        float there = texelFetch(base_map, at, 0).r;
        float below = texelFetch(base_map, toward, 0).r;
        if (own > NO_BASE_BELOW && there > below + u.params.z)
        {
            return u.params.y;
        }
        if (own > NO_BASE_BELOW && there > NO_BASE_BELOW && there >= u.water.x && there < own - HARD_LOWER_DROP)
        {
            return u.params.y;
        }
    }
    return metres(seed, vec2(p));
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 seed = texelFetch(seeds, p, 0);
    bool hard = all(equal(seed.xy, vec2(p)));
    frag_distance = vec4(hardMetres(seed.xy, p), hard ? 0.0 : metres(seed.zw, vec2(p)), 0.0, 0.0);
}
)GLSL";

    // Bake: the cross-fade as it stands, into one field in the current box.
    const char* const BAKE_HEAD = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowBake
{
    vec4 info;                  // x: seconds since the current field was made, y: 1 with a previous, z: rise (s), w: fall (s)
    ivec4 shift;                // xy: where this texel is in the previous field, from this texel
} u;

layout(set = 0, binding = 1) uniform sampler2D previous;
layout(set = 0, binding = 2) uniform sampler2D current;

layout(location = 0) out vec4 frag_distance;
)GLSL";

    const char* const BAKE_BODY = R"GLSL(
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec2 now = texelFetch(current, p, 0).rg;
    ivec2 b = p + u.shift.xy;
    if (u.info.y > 0.5 && insideMap(b))
    {
        now = mixFields(texelFetch(previous, b, 0).rg, now, u.info.x, u.info.z, u.info.w);
    }
    frag_distance = vec4(now, 0.0, 0.0);
}
)GLSL";

    // Ring: the rings' vertex heights. The atlas holds the rings' vertices one under the other.
    const char* const RING_HEAD = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowRing
{
    vec4 ring[3];               // xy: the vertex (0, 0)'s agent x, y, z: the cell (m), w: cells across
    vec4 rows;                  // xyz: each ring's first row in the atlas
    vec4 current_box;
    vec4 previous_box;
    ivec4 shift;                // xy: where this texel of the current field is in the previous one, z: 1 with a previous
    vec4 camera;                // xy: the camera's agent x, y; zw: agent -> world xy for the noise
    vec4 params;                // x: the greatest height (m), y: the cover, z: seconds since the field was made, w: 1 when the base T takes in
                                // what stands on the land (PlusSnowOnObjects), 0: the land alone
    vec4 fade;                  // x, y: from where to where the rings fade into the paint (m), z: rise (s), w: fall (s)
    vec4 base_box;              // the base T's box
    vec4 dent_info;             // x: the dents (0 to LLRHI::SNOW_DENTS), y: LLRHI::SNOW_DENT_EDGE_CELL_SHARE, z: LLRHI::SNOW_DENT_CELL_SHARE,
                                // w: 1 with the base
    vec4 dents[32];             // LLRHI::SnowDent: xy one end of the segment, zw the other (agent m)
    vec4 dent_floors[32];       // x: the floor (agent z), y: the radius (m)
    vec4 trail_info;            // x: the footprints that stay (0 to LLRHI::SNOW_TRAIL_MAX), y: the fill (m) added to their floors,
                                // z: the greatest cell (m) of a ring they are drawn in (LLRHI::SNOW_TRAIL_CELL_MAX)
    vec4 trail[96];             // LLRHI::SnowDent as dents[]
    vec4 trail_floors[96];      // as dent_floors[]: x is the floor less the fill
} u;

layout(set = 0, binding = 1) uniform sampler2D current;
layout(set = 0, binding = 2) uniform sampler2D previous;
layout(set = 0, binding = 3) uniform sampler2D base_map;
#define SNOW_BASE_BOX u.base_box

layout(location = 0) out vec4 frag_height;
)GLSL";

    const char* const RING_BODY = R"GLSL(
const float TAN_REPOSE = 0.7002;        // tan 35 degrees: snow lies at no steeper a slope
const float DENT_BELOW = 0.5;           // a dent whose floor lies this far (m) under the base is not made (trailmodel.h BELOW)
const int SEAM_BAND = 4;                // cells of a ring's edge that draw near the coarser ring's heights
// Against what stands on the land (a wall, a rock, a roof's eaves) the snow lies at its full height up to its face,
// taken SNOW_FACE_FROM_LAND from the nearest land texel's centre (half of LLRHI::SNOW_TEXEL: the land texel's edge, where
// the face is to within half a texel). A vertex further than INSIDE_FROM from the land in the field's y (which only
// soft texels hold: the water, the static cover and the slopes too steep keep their angle of repose) is inside, 1.3 cm
// past that edge (between the 0.047 m of a vertex with two of its four texels on the land and the 0.070 m of one
// with one: no rounding sends the vertex at a wall's foot inside). It goes SNOW_INSIDE_SINK_SHARE x (its distance past
// the face / SNOW_FACE_FROM_LAND) x the height x the cover under the land (not the patches, the slope's weight or the
// far fade; more than the most the swell gives the full vertex beside it, 1.15 x), at most SNOW_INSIDE_SINK_MOST_SHARE x the
// height x the cover (a fixed amount would let 1 m of snow past a 9 cm wall). Where T takes in what stands on the land
// (PlusSnowOnObjects) the mesh caps the sink at INSIDE_SINK_CAP (0.15 m: under a floor or a roof a deeper one would show
// as a wedge under its edge): the edge from a full vertex of 0.3 m of snow to it then meets the ground 6 cm (ring 0),
// 13 cm (ring 1) or 25 cm (ring 2) past the vertex (the patches, the slope's weight and the far fade at 1; where the
// snow is thinner it meets the ground sooner, deeper snow further in; by a thin wall it comes through onto the floor
// inside). With the land alone it does not: the face meets the ground within a 0.1 m wall (research/403 section 13,
// the 11th review).
const float INSIDE_FROM = 0.06;
// A ring's snow comes in from none at its least height (height x cover) to all of it at this many times that.
const float RING_IN_SHARE = 1.5;

// The distance field's values at texel (clamped to the map): x to the nearest hard texel, y to the land.
vec2 fetchDistance(sampler2D field, ivec2 texel)
{
    return texelFetch(field, clamp(texel, ivec2(0), ivec2(int(MAP) - 1)), 0).rg;
}

// A field bilinearly at agent xy in its box; UNKNOWN outside the box. `nearest` (0 or 1 each, where the base steps):
// the texel at that offset from the lower left of the four, the one the base reads there (a texel at the foot of a
// wall, far from any hard edge, is not blended into the wall top's edge texel, whose snow ends there).
vec2 sampleField(sampler2D field, vec2 p, vec4 box, ivec2 nearest)
{
    vec2 t = agentToTexel(p, box);
    if (t.x < 0.0 || t.y < 0.0 || t.x > MAP - 1.0 || t.y > MAP - 1.0)
    {
        return vec2(UNKNOWN);
    }
    if (nearest.x >= 0)
    {
        return fetchDistance(field, ivec2(floor(t)) + nearest);
    }
    ivec2 base = ivec2(floor(t));
    vec2 f = t - vec2(base);
    vec2 a = fetchDistance(field, base);
    vec2 b = fetchDistance(field, base + ivec2(1, 0));
    vec2 c = fetchDistance(field, base + ivec2(0, 1));
    vec2 d = fetchDistance(field, base + ivec2(1, 1));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// The distances at agent xy (x to the nearest place where the snow ends at the angle of repose, y to the nearest
// land), the cross-fade from the previous field to the current: where the previous does not reach, the
// current's.
vec2 distanceAt(vec2 p)
{
    ivec2 steps = snowBaseNearestAt(p);
    vec2 now = sampleField(current, p, u.current_box, steps);
    if (now.x < 0.0)
    {
        return vec2(UNKNOWN);
    }
    if (u.shift.z != 0)
    {
        vec2 before = sampleField(previous, p, u.previous_box, steps);
        if (before.x >= 0.0)
        {
            return mixFields(before, now, u.params.z, u.fade.z, u.fade.w);
        }
    }
    return now;
}

// How flat the base lies at agent xy, as the paint weighs a surface by its facing (SNOW_FLAT_LOW to
// SNOW_FLAT_HIGH of N.up): 1 on level ground, thinning on slopes (0.64 at 45 degrees, 0.16 at 60, where the seed
// pass ends the snow). 1 without the base.
float flatShare(vec2 p)
{
    if (u.dent_info.w < 0.5)
    {
        return 1.0;
    }
    bool known;
    vec2 slope = snowBaseSlope(p, u.params.w > 0.5, known);
    return known ? smoothstep(SNOW_FLAT_LOW, SNOW_FLAT_HIGH, inversesqrt(1.0 + dot(slope, slope))) : 1.0;
}

// The horizontal distance from p to the segment a..b (a point where they are the same).
float segmentDistance(vec2 p, vec2 a, vec2 b)
{
    vec2 ab = b - a;
    float t = clamp(dot(p - a, ab) / max(dot(ab, ab), 1e-8), 0.0, 1.0);
    return length(p - (a + t * ab));
}

// Section 4.6: the avatars' dents, each the size of a foot (a sitting avatar's pelvis). The top over the land
// (land + h) comes down to each dent's floor inside its radius and back over its edge; it never rises (h is
// kept between 0 and itself). The edge is short, a share of the ring's cell (a print's sides stand nearly
// upright: the mesh draws them over the cell from a vertex in the dent to one out of it; the share keeps a
// vertex from jumping between the floor and the top as the foot passes); a ring coarser than a dent widens its
// radius to a share of its cell, so that its vertices still find it.
float dented(vec2 p, float h, float cell)
{
    int live = int(u.dent_info.x);
    // The footprints that stay (research/424): the same dents, their floors raised by the fill; none in a ring whose
    // cell is too coarse for a print.
    int count = live + (cell <= u.trail_info.z ? int(u.trail_info.x) : 0);
    float radius_least = u.dent_info.z * cell;
    float edge = u.dent_info.y * cell;
    float land = 0.0;
    bool have_land = false;
    float top = 0.0;
    for (int i = 0; i < count; ++i)
    {
        vec4 segment;
        vec4 floor_radius;
        if (i < live)
        {
            segment = u.dents[i];
            floor_radius = u.dent_floors[i];
        }
        else
        {
            segment = u.trail[i - live];
            floor_radius = u.trail_floors[i - live];
            floor_radius.x += u.trail_info.y;
        }
        float radius = max(floor_radius.y, radius_least);
        float dist = segmentDistance(p, segment.xy, segment.zw);
        if (dist >= radius + edge)
        {
            continue;
        }
        if (!have_land)
        {
            land = snowBaseAt(p);
            if (land < SNOW_NO_TERRAIN_BELOW)
            {
                return h;
            }
            have_land = true;
            top = land + h;
        }
        if (floor_radius.x < land - DENT_BELOW)
        {
            continue;       // the floor is far under the base: an avatar inside a house, under a roof; the roof's snow stays whole
        }
        float undisturbed = land + h;
        top = min(top, mix(min(floor_radius.x, undisturbed), undisturbed, smoothstep(radius, radius + edge, dist)));
    }
    return have_land ? clamp(top - land, 0.0, h) : h;
}

// Section 4.1: the height at agent xy for a ring of cells `cell` m. height x cover x the swell x the thin cover's
// patches x how flat the land lies x the far fade x the ring's share (smoothstep(1, RING_IN_SHARE, height x cover /
// the ring's least height): none of this ring while the snow is no deeper than its least height); at most the
// repose slope from the nearest hard place; less the dents. 0: none; UNKNOWN: the maps do not reach it; SNOW_TOP_INSIDE less the sink: inside what stands on
// the land.
float snowHeightAt(vec2 p, float cell)
{
    vec2 d = distanceAt(p);
    if (d.x < 0.0)
    {
        return UNKNOWN;
    }
    float cover = u.params.y;
    // A ring comes in from the ground as the snow gets deeper than its least height (height x cover from 1 to
    // RING_IN_SHARE times it): no snow in it at or under that (the outer ring's thin layer would come and go in
    // patches at a low PlusSnowHeight), and none of it at once when the depth goes past it (the finer ring's band at
    // the seam comes down to it through ringMeshHeight, the seam's vertices into the ground by edgeZ).
    float ring_share = smoothstep(1.0, RING_IN_SHARE, u.params.x * cover / (SNOW_MESH_MIN_SHARE * cell));
    if (ring_share <= 0.0)
    {
        return 0.0;
    }
    if (d.y > INSIDE_FROM)
    {
        // Sunk by the height and the cover alone (not the swell, the patches, the slope's weight or the far fade,
        // which the full vertex beside it may hold more of: the face would then meet the ground past the wall).
        float most = u.params.x * cover;
        return SNOW_TOP_INSIDE - min(most * SNOW_INSIDE_SINK_SHARE * (d.y - SNOW_FACE_FROM_LAND) / SNOW_FACE_FROM_LAND,
                                     most * SNOW_INSIDE_SINK_MOST_SHARE);
    }
    vec2 world = p + u.camera.zw;
    float patches = snowPatches(world, cover);
    float far_fade = 1.0 - smoothstep(u.fade.x, u.fade.y, length(p - u.camera.xy));
    float full = u.params.x * cover * swellAt(world) * patches * far_fade * ring_share;
    if (full <= 0.0)
    {
        return 0.0;     // no snow here (nor beside it: a cell is drawn only where a corner holds some)
    }
    full *= flatShare(p);
    float h = min(full, d.x * TAN_REPOSE);
    return u.dent_info.x + u.trail_info.x > 0.5 && h > 0.0 ? dented(p, h, cell) : h;
}

// What ring r's mesh holds at agent xy: its four vertices around it, mixed.
float ringMeshHeight(int r, vec2 p)
{
    vec2 g = (p - u.ring[r].xy) / u.ring[r].z;
    vec2 i = floor(g);
    vec2 f = g - i;
    float cell = u.ring[r].z;
    float a = snowHeightAt(u.ring[r].xy + i * cell, cell);
    float b = snowHeightAt(u.ring[r].xy + (i + vec2(1.0, 0.0)) * cell, cell);
    float c = snowHeightAt(u.ring[r].xy + (i + vec2(0.0, 1.0)) * cell, cell);
    float d = snowHeightAt(u.ring[r].xy + (i + vec2(1.0, 1.0)) * cell, cell);
    if (snowTopUnknown(a) || snowTopUnknown(b) || snowTopUnknown(c) || snowTopUnknown(d))
    {
        return UNKNOWN;     // (a corner inside what stands on the land holds none: 0 below)
    }
    return mix(mix(max(a, 0.0), max(b, 0.0), f.x), mix(max(c, 0.0), max(d, 0.0), f.x), f.y);
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    int r = p.y >= int(u.rows.z) ? 2 : (p.y >= int(u.rows.y) ? 1 : 0);
    int row = p.y - int(u.rows[r]);
    int cells = int(u.ring[r].w);
    if (p.x > cells || row > cells)
    {
        frag_height = vec4(UNKNOWN, 0.0, 0.0, 0.0);        // outside the ring's grid
        return;
    }
    vec2 pos = u.ring[r].xy + vec2(p.x, row) * u.ring[r].z;
    float h = snowHeightAt(pos, u.ring[r].z);
    // A ring's outer band meets the coarser ring's mesh, so that no crack opens at the seam: the band inside
    // its inner box (snowInnerBox: where the coarser ring's cells begin), the coarser one's heights on the box's
    // sides and outside them.
    if (r < 2 && h >= 0.0)
    {
        ivec4 box = snowInnerBox(u.ring, r);
        int edge = max(min(min(p.x - box.x, box.z - p.x), min(row - box.y, box.w - row)), 0);
        if (edge < SEAM_BAND)
        {
            float coarse = ringMeshHeight(r + 1, pos);
            if (coarse >= 0.0)
            {
                h = mix(coarse, h, smoothstep(0.0, float(SEAM_BAND), float(edge)));
            }
        }
    }
    frag_height = vec4(h, 0.0, 0.0, 0.0);
}
)GLSL";

    // View: a texture of the chain in the screen's top left corner, to look at.
    const char* const VIEW_SHADER = R"GLSL(#version 450
layout(std140, set = 0, binding = 0) uniform SnowView
{
    vec4 params;                // x: what it is (LLRHI::SnowViewKind), y: the value at full colour (m), z: the corner's side (px)
    vec4 target;                // xy: the target's size (px)
    vec2 depth_to_ndc;
    vec2 unused;
} u;

layout(set = 0, binding = 1) uniform sampler2D shown;

layout(location = 0) out vec4 frag_color;

const float SHOWN = 0.9;

void main()
{
    vec2 px = gl_FragCoord.xy;
    float side = u.params.z;
    float top = u.target.y - side;
    if (px.x >= side || px.y < top)
    {
        discard;
    }
    vec2 local = vec2(px.x, px.y - top) / side;                  // 0..1, y up
    ivec2 extent = textureSize(shown, 0);
    ivec2 t = clamp(ivec2(local * vec2(extent)), ivec2(0), extent - 1);
    vec4 v = texelFetch(shown, t, 0);
    vec3 colour = vec3(0.0);
    int kind = int(u.params.x + 0.5);
    if (kind == 0)
    {
        // The depth map: metres under the box's top, a band every `scale` m; red where it holds no surface.
        float below = (v.r * u.depth_to_ndc.x + u.depth_to_ndc.y + 1.0) * 0.5 * 200.0;
        colour = v.r >= 0.99999 ? vec3(0.4, 0.0, 0.0) : vec3(fract(below / u.params.y));
    }
    else if (kind == 1)
    {
        // The flood's result: a hard texel (its own hard seed) white; the land (its own land seed) black, dark grey
        // with a hard seed in reach; a soft one (neither: what stands on the land) blue.
        bool hard = all(equal(v.xy, vec2(t)));
        bool land = all(equal(v.zw, vec2(t)));
        colour = hard ? vec3(1.0) : (land ? (v.x < 0.0 ? vec3(0.0) : vec3(0.3)) : vec3(0.1, 0.3, 1.0));
    }
    else if (kind == 2)
    {
        colour = vec3(clamp(v.r / u.params.y, 0.0, 1.0));        // the distance to the nearest hard texel
    }
    else if (kind == 6)
    {
        colour = vec3(clamp(v.g / u.params.y, 0.0, 1.0));        // the distance to the nearest land
    }
    else if (kind == 3)
    {
        // The cover memory: red covered twice (static), yellow now only, green before only.
        colour = v.r > 0.7 ? vec3(1.0, 0.0, 0.0) : (v.r > 0.45 ? vec3(1.0, 1.0, 0.0) : (v.r > 0.2 ? vec3(0.0, 1.0, 0.0) : vec3(0.0)));
    }
    else if (kind == 5)
    {
        // The base T's heights (global z): a band every `scale` m; magenta where the texel holds none.
        colour = v.r < -5000.0 ? vec3(1.0, 0.0, 1.0) : vec3(fract(v.r / u.params.y));
    }
    else
    {
        // The heights; unknown magenta, inside what stands on the land blue (-1.5: TOP_GLSL's SNOW_TOP_INSIDE_FROM).
        colour = v.r <= -1.5 ? vec3(0.1, 0.3, 1.0) : (v.r < 0.0 ? vec3(1.0, 0.0, 1.0) : vec3(clamp(v.r / u.params.y, 0.0, 1.0)));
    }
    frag_color = vec4(colour * SHOWN, SHOWN);                    // premultiplied, laid over the picture
}
)GLSL";

    // The mesh's vertex stage (the shared block and the fragment stage are LLVKSnow::MESH_*_GLSL, llvksnowglsl.cpp).
    const char* const MESH_VERTEX_HEAD = R"GLSL(#version 450
layout(set = 0, binding = 1) uniform sampler2D atlas;
layout(set = 0, binding = 2) uniform sampler2D base_map;
#define SNOW_BASE_BOX u.base_box

layout(location = 0) out vec3 vary_eye;         // the eye-space position
layout(location = 1) out vec2 vary_world;       // world xy (the noise's)
layout(location = 2) out vec3 vary_normal;      // the top's normal, world axes (z up)
layout(location = 3) out float vary_height;     // the vertex's height over the land (m), for the tint diagnostic
)GLSL";

    const char* const MESH_VERTEX_BODY = R"GLSL(
const int RING_CELLS[3] = int[3](170, 170, 139);    // LLRHI::SNOW_RING_CELLS
const ivec2 CORNERS[6] = ivec2[6](ivec2(0, 0), ivec2(1, 0), ivec2(1, 1), ivec2(0, 0), ivec2(1, 1), ivec2(0, 1));
// The four edges from a vertex (-x, +x, -y, +y: cellCornerZ).
const ivec2 EDGES[4] = ivec2[4](ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1));
const float EDGE_SINK = 0.02;                       // LLRHI::SNOW_MESH_EDGE_SINK
// The most (m) a vertex goes under the base for the snow's face to meet the ground (inside what stands on the base,
// past a step's face), where T takes in what stands on the land (insideSink): under a floor or a roof a deeper one
// would show as a wedge under its edge.
const float INSIDE_SINK_CAP = 0.15;                 // LLRHI::SNOW_MESH_INSIDE_SINK_CAP
// The top's slope leaves out a neighbour whose base differs by more than this many cells' widths (tan 70 degrees:
// the top beyond a roof's edge is the ground's, not this surface's slope: topNear). The steps themselves are the base
// T's (SNOW_BASE_STEP_BLEND: vertexFalls), the same in every ring.
const float CELL_STEP = 2.75;
// Outside the clip volume: a cell whose six corners are all here makes no triangle (nothing rasterized).
const vec4 NOWHERE = vec4(2.0, 2.0, 2.0, 1.0);
// The vertices: six for each cell of the three rings in order (CELL_VERTICES), then the seams' skirts (skirtVertex),
// six for each edge of a cell on a side of an inner box: skirt j 0 ring 0's cells inside its box, 1 ring 1's outside
// it, 2 ring 1's inside its own box, 3 ring 2's outside that; SKIRT_EDGES[j] edges a side (at most the box's span in
// the ring's cells), the four sides one after another (x low, x high, y low, y high).
const int CELL_VERTICES = 462726;                   // 6 * (170 * 170 + 170 * 170 + 139 * 139): MESH_CELL_VERTICES
const int SKIRT_EDGES[4] = int[4](170, 85, 170, 85);
const int SKIRT_POINTS[6] = int[6](0, 1, 2, 0, 2, 3);  // a skirt's two triangles of its four points (skirtPoint)

vec2 vertexAt(int r, ivec2 v)
{
    return u.ring[r].xy + vec2(v) * u.ring[r].z;
}

// Whether ring r's cell c is drawn: inside the part of the ring that is its own (within `own`, its inner box,
// and not within `finer`, the finer ring's), every corner known and on the base, one of them over the base
// (edgeZ: more than half the least height). A cell left out for lack of snow has all its corners at or under the
// base, so the edge it shares with a drawn one is too (no crack). A step cell is drawn (cellCornerZ). `bases`: the
// base at its corners (corner k at c + (k & 1, k >> 1)), read once for the cell.
bool cellDrawn(int r, ivec2 c, float min_height, ivec4 own, ivec4 finer, out float bases[4])
{
    bases = float[4](SNOW_NO_TERRAIN, SNOW_NO_TERRAIN, SNOW_NO_TERRAIN, SNOW_NO_TERRAIN);
    if (any(lessThan(c, own.xy)) || any(greaterThan(c + 1, own.zw)))
    {
        return false;           // the coarser ring's
    }
    if (all(greaterThanEqual(c, finer.xy)) && all(lessThanEqual(c + 1, finer.zw)))
    {
        return false;           // the finer ring's
    }
    // The atlas first (most cells hold no snow: the land is not read for them).
    float highest = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        float h = snowRingVertex(atlas, r, c + ivec2(k & 1, k >> 1));
        if (snowTopUnknown(h))
        {
            return false;       // the maps do not reach it
        }
        highest = max(highest, h);      // a corner inside what stands on the land holds none
    }
    if (highest <= 0.5 * min_height)
    {
        return false;
    }
    for (int k = 0; k < 4; ++k)
    {
        bases[k] = snowBaseAt(vertexAt(r, c + ivec2(k & 1, k >> 1)));
        if (bases[k] < SNOW_NO_TERRAIN_BELOW)
        {
            return false;       // no base
        }
    }
    return true;
}

// The top (base plus snow) at ring r's vertex v, a neighbour of a vertex whose base is `land`: false where it is
// not known, or where the base steps between them (CELL_STEP: the top beyond a roof's edge is the ground's, not this
// surface's slope).
bool topNear(int r, ivec2 v, float land, out float top)
{
    float h = snowRingVertex(atlas, r, v);
    float base = snowBaseAt(vertexAt(r, v));
    top = base + h;
    return h >= 0.0 && base >= SNOW_NO_TERRAIN_BELOW && abs(base - land) <= CELL_STEP * u.ring[r].z;
}

// The top's slope along an axis (a step of the lattice) at ring r's vertex v, whose top is `top` over the base
// `land`: from the neighbours either side, or one side's where the other is unknown, across a step or off the ring
// (none: 0).
float topSlope(int r, ivec2 v, ivec2 axis, int cells, float land, float top)
{
    ivec2 lo = max(v - axis, ivec2(0));
    ivec2 hi = min(v + axis, ivec2(cells));
    float d_lo = float(dot(v - lo, axis));
    float d_hi = float(dot(hi - v, axis));
    float t_lo = top;
    float t_hi = top;
    bool has_lo = d_lo > 0.0 && topNear(r, lo, land, t_lo);
    bool has_hi = d_hi > 0.0 && topNear(r, hi, land, t_hi);
    if (has_lo && has_hi)
    {
        return (t_hi - t_lo) / ((d_lo + d_hi) * u.ring[r].z);
    }
    if (has_hi)
    {
        return (t_hi - top) / (d_hi * u.ring[r].z);
    }
    return has_lo ? (top - t_lo) / (d_lo * u.ring[r].z) : 0.0;
}

// A vertex holding less snow than the ring's least height (0 <= h < min_height): from the least height over the
// land (at min_height, where the top takes over) down to as far under it (at none), in proportion. Where the snow
// thins out (to the water by its repose, on a slope, at a patch's edge, the far fade, a dent's floor) its face
// meets the ground where h is half the least height, at twice the snow's own slope, instead of ending in a step
// as thick as the least height (the side of a thin slab: 9.4 cm on the outer ring).
float edgeZ(float land, float h, float min_height)
{
    return land + 2.0 * h - min_height;
}

// How far under its base a vertex inside what stands on the land goes for a sink `sink` (EDGE_SINK or more): at most
// INSIDE_SINK_CAP where T takes in what stands on the land (params.w: PlusSnowOnObjects); with the land alone all of it
// (a cap would let the snow by a thin wall through it onto the floor inside: the 11th review).
float insideSink(float sink)
{
    return u.params.w > 0.5 ? min(sink, INSIDE_SINK_CAP) : sink;
}

// Ring r's vertex v's z over its base `land`: the top, or edgeZ where it holds less snow than min_height, or as far
// under the land as the ring pass said where it lies inside what stands on the land (the snow's face meets the
// ground by it). A v off the ring's lattice (a neighbour vertexFalls and cellCornerZ ask of a vertex on its edge)
// holds the snow of the nearest vertex on it: the atlas holds no more of the ring (past it, another ring's rows or
// none, and a read off the image is not defined).
float vertexZ(int r, ivec2 v, float land, float min_height)
{
    float h = snowRingVertex(atlas, r, clamp(v, ivec2(0), ivec2(RING_CELLS[r])));
    if (snowTopInside(h))
    {
        return land - insideSink(max(SNOW_TOP_INSIDE - h, EDGE_SINK));
    }
    return h >= min_height ? land + h : edgeZ(land, max(h, 0.0), min_height);
}


)GLSL"
        // (a second piece: MSVC takes at most 16380 bytes in one string literal)
        R"GLSL(
// The steps of the base (research/403 section 13; the handoff, the 7th review's table). Where the base T steps (two
// texels in a row more than SNOW_BASE_STEP_BLEND apart: a roof's, a wall's, a box's edge; a slope does not, under 62
// degrees, whatever the ring's cell), the snow beside the face lies to it and goes into the ground by it, and the snow
// up there ends at its edge (EDGE_SINK under the base, no deeper: under a roof at least that thick no band shows; under
// a thinner prim or a mesh roof of no thickness up to EDGE_SINK of it does), so no sheet floats over the edge on either
// side. It is decided for each vertex and the lines to its neighbours from T alone, so every cell and every ring sees a
// face the same way: two cells that share an edge give its ends the same z wherever the edge crosses a face.
//
// Whether ring r's vertex v (its base `land`) falls past a step on the way to its neighbour v + d (an edge or a
// diagonal of the lattice; its base `there`, lower than v's): the base read along the line as the shaders read it (at
// v, at the middle of each row of texels the line crosses, on a texels' boundary the lower side, and at the neighbour)
// drops more than SNOW_BASE_STEP_BLEND from one reading to the next (a slope does not, under 62 degrees along a
// diagonal, 69 along an edge, whatever the ring's cell) to more than that under v's base, before the line goes up past
// a face. A drop to a foot that low is v's own face, wherever on the way to it the top it stands on rises (a top along
// a slope up to its edge). One to a foot within a step of v's base is the far face of something standing beyond v (a
// low box on a slope: its face up the slope under SNOW_BASE_STEP_BLEND, the ground past it lower than v by the slope
// alone), and what lies beyond a face up from v is that face's (a box or a wall by v on a slope): v's snow goes on to
// them. On a slope steep enough that the ground past such a thing is a step under v (the line over
// SNOW_BASE_STEP_BLEND by the slope alone) its far face still counts: the handoff, the 9th review. `at`: where along
// the line the first such drop is (0 to 1: the texels' boundary between the two).
bool lineFalls(int r, ivec2 v, ivec2 d, float land, float there, out float at)
{
    vec2 from = vertexAt(r, v);
    vec2 to = vertexAt(r, v + d);
    int rows = 1 << r;                          // a ring r cell is 2^r texels of the base
    float before = land;
    at = -1.0;
    for (int i = 0; i <= rows && at < 0.0; ++i)
    {
        float here = i < rows ? snowBaseTexelAt(mix(from, to, (float(i) + 0.5) / float(rows))) : there;
        if (here - before > SNOW_BASE_STEP_BLEND)
        {
            break;                              // up a face
        }
        if (before - here > SNOW_BASE_STEP_BLEND && here < land - SNOW_BASE_STEP_BLEND)
        {
            at = float(i) / float(rows);        // (the last reading's: a face through the neighbour)
        }
        before = here;
    }
    return at >= 0.0;
}

// Where ring r's vertex v (its base `land`, falling to the neighbours `falls` holds) ends its snow: EDGE_SINK under its
// base, or under the lowest base along an edge from it that it does not fall along (the texel of each row of texels,
// the lower side), if that is lower (a dip by the top's edge, under a step's height: the top's edge both ends of such an
// edge hold, as neighbouring cells may, then stays under the base all along it).
float topEdge(int r, ivec2 v, float land, int falls)
{
    vec2 from = vertexAt(r, v);
    int rows = 1 << r;
    float lowest = land;
    for (int e = 0; e < 4; ++e)
    {
        ivec2 d = EDGES[e];
        if ((falls & (1 << (4 + d.x + 3 * d.y))) != 0)
        {
            continue;
        }
        vec2 to = vertexAt(r, v + d);
        for (int i = 0; i < rows; ++i)
        {
            float texel = snowBaseTexelAt(mix(from, to, (float(i) + 0.5) / float(rows)));
            lowest = texel < SNOW_NO_TERRAIN_BELOW ? lowest : min(lowest, texel);
        }
    }
    return lowest - EDGE_SINK;
}

// Which of ring r's vertex v's eight neighbours it falls to past a step (its base `land`): a neighbour lower than it,
// the base dropping past a face on the way (lineFalls); bit 4 + d.x + 3 d.y for the neighbour v + d. None where the
// step is buried: the snow on the lowest of those neighbours (its vertexZ, min_height the ring's least height) reaches
// up to EDGE_SINK under v's base (no face shows to end the snow at: the snow goes on over it). Where it falls, `sunk` is
// its z in a cell past the face: under that lowest neighbour's base (no higher than any it falls to, a step below a
// step) by the snow it holds and v's distance past the face (`face`, the least along the lines to them:
// SNOW_INSIDE_SINK_SHARE, at most SNOW_INSIDE_SINK_MOST_SHARE x that snow, EDGE_SINK or more: insideSink), so the snow
// beside the face meets the ground by it; and no higher than EDGE_SINK under the lowest base along its four edges
// (topEdge over them all: a cell that sinks v and one that ends its snow at the top's edge, across an edge to a vertex
// that falls too, then both lie under the base along it: cellCornerZ). The same for every cell around v.
int vertexFalls(int r, ivec2 v, float land, float min_height, out float sunk, out float face)
{
    int falls = 0;
    float base_low = land;
    float z_low = land;
    face = 1.0e30;
    for (int j = 0; j < 9; ++j)
    {
        ivec2 d = ivec2(j % 3 - 1, j / 3 - 1);
        float there = snowBaseAt(vertexAt(r, v + d));
        float at;
        if (j == 4 || there < SNOW_NO_TERRAIN_BELOW || there >= land || !lineFalls(r, v, d, land, there, at))
        {
            continue;
        }
        falls |= 1 << j;
        if (there < base_low)
        {
            base_low = there;
            z_low = vertexZ(r, v + d, there, min_height);
        }
        face = min(face, at * length(vec2(d)) * u.ring[r].z);
    }
    sunk = land;
    if (falls != 0)
    {
        if (z_low >= land - EDGE_SINK)
        {
            return 0;                           // buried
        }
        float snow = max(z_low - base_low, 0.0);
        float sink = min(SNOW_INSIDE_SINK_SHARE * snow * face / SNOW_FACE_FROM_LAND, SNOW_INSIDE_SINK_MOST_SHARE * snow);
        sunk = min(base_low - insideSink(max(sink, EDGE_SINK)), topEdge(r, v, land, 0));
    }
    return falls;
}

// The z of corner k of ring r's cell c, whose corners' bases are `bases`. Where its vertex v falls past a step
// (vertexFalls), each of the four edges from v is one it falls along, one to a plain vertex (one that neither falls
// itself nor is fallen to: its snow goes on to v), or one to a vertex that falls itself. v sinks (`sunk`) in the cells
// around it that hold an edge it falls along or the corner across the cell from it that it falls to, and in a cell
// that shares an edge to a plain vertex with one that sinks it (the two must give v the same z, the plain vertex's
// snow being over the base); in the others its snow ends there (topEdge). A cell whose far corner v falls to has the
// ground past the face in it, and its triangles reach from v to that corner, whichever diagonal cuts them (CORNERS):
// with v at the top's edge they would stand over that ground as a fin (the 9th and 10th reviews). Across an edge to
// a vertex that falls too, two cells may give v apart: then both ends of it lie EDGE_SINK under the lowest base along
// it (the top's edge under the edges it does not fall along, sunk under all four: vertexFalls), so what lies between
// the two cells lies under the base. Every cell around v works this out alike, so any two give v the same z across an
// edge where it shows. Where v does not fall, its vertexZ.
float cellCornerZ(int r, ivec2 c, int k, float bases[4], float min_height)
{
    ivec2 v = c + ivec2(k & 1, k >> 1);
    float land = bases[k];
    float sunk;
    float face;
    int falls = vertexFalls(r, v, land, min_height, sunk, face);
    if (falls == 0)
    {
        return vertexZ(r, v, land, min_height);
    }
    int kind[4];                                // the edges: 1 fallen along, 2 to a plain vertex, 0 to one that falls
    for (int e = 0; e < 4; ++e)
    {
        ivec2 d = EDGES[e];
        kind[e] = 0;
        if ((falls & (1 << (4 + d.x + 3 * d.y))) != 0)
        {
            kind[e] = 1;
        }
        else
        {
            float there = snowBaseAt(vertexAt(r, v + d));
            float there_sunk;
            float there_face;
            if (there < SNOW_NO_TERRAIN_BELOW || vertexFalls(r, v + d, there, min_height, there_sunk, there_face) == 0)
            {
                kind[e] = 2;
            }
        }
    }
    // The cells around v, q: bit 0 the +x side, bit 1 the +y side; cell q holds the edges q & 1 and 2 + (q >> 1),
    // and shares the first with q ^ 2, the second with q ^ 1.
    bool sinks[4];
    for (int q = 0; q < 4; ++q)
    {
        sinks[q] = kind[q & 1] == 1 || kind[2 + (q >> 1)] == 1;
    }
    sinks[0] = sinks[0] || (falls & 1) != 0;            // to v + (-1, -1): the cell on the -x, -y side, v its corner 3
    sinks[1] = sinks[1] || (falls & 4) != 0;            // to v + (1, -1): the +x, -y side's, v its corner 2
    sinks[2] = sinks[2] || (falls & 64) != 0;           // to v + (-1, 1): the -x, +y side's, v its corner 1
    sinks[3] = sinks[3] || (falls & 256) != 0;          // to v + (1, 1): the +x, +y side's, v its corner 0
    for (int pass = 0; pass < 3; ++pass)
    {
        for (int q = 0; q < 4; ++q)
        {
            sinks[q] = sinks[q] || (kind[q & 1] == 2 && sinks[q ^ 2]) || (kind[2 + (q >> 1)] == 2 && sinks[q ^ 1]);
        }
    }
    int q = ((k & 1) ^ 1) | (((k >> 1) ^ 1) << 1);   // this cell: v is its corner k
    return sinks[q] ? sunk : topEdge(r, v, land, falls);
}

)GLSL"
        // (a third piece, as the second)
        R"GLSL(
// Ring r's own part (within its inner box, the outer ring all of it; not within the finer ring's box, none for the
// finest: an empty box).
void ringParts(int r, out ivec4 own, out ivec4 finer)
{
    int n = RING_CELLS[r];
    own = r < 2 ? snowInnerBox(u.ring, r) : ivec4(0, 0, n, n);
    finer = r > 0 ? snowInnerBoxOuter(u.ring, r - 1) : ivec4(1, 1, 0, 0);
}

// The top's normal at ring r's vertex v over the base `land`, from the neighbouring vertices' tops (one-sided on the
// ring's edge).
vec3 topNormal(int r, ivec2 v, float land)
{
    int n = RING_CELLS[r];
    float top = land + max(snowRingVertex(atlas, r, v), 0.0);
    vec2 slope = vec2(topSlope(r, v, ivec2(1, 0), n, land, top), topSlope(r, v, ivec2(0, 1), n, land, top));
    return normalize(vec3(-slope, 1.0));
}

// The vertex at agent xy `p` and `z`, over the base `land` (the tint's height), with the top's normal `normal`.
void emitVertex(vec2 p, float z, float land, vec3 normal)
{
    vec4 agent = vec4(p, z, 1.0);
    vary_height = z - land;
    gl_Position = u.view_proj * agent;
    vary_eye = (u.view * agent).xyz;
    vary_world = p + u.params.xy;
    vary_normal = normal;
}

// The seams' skirts. The rings meet on the sides of a ring's inner box (r 0, 1): the finer ring's cells inside it, the
// coarser one's outside, each drawn as its own cells say (cellCornerZ), so their edges there differ (every ring
// takes a step by T's jump, but where its own lattice's vertices lie: a vertex past a face or not, a fall only to a
// diagonal's corner, a step its snow buries; a thin snow one draws and the other does not, the finer vertex halfway
// along a coarse edge). Each ring's cell with an edge on a side hangs a skirt from that edge down to a foot EDGE_SINK
// under the base along it (skirtLine; where the edge goes under the foot, the part of the edge over it): between them
// the two close the seam from the base up to the higher edge, whatever either ring does there, and neither stands over
// its own ring's snow nor hangs under the base along its edge by more than the foot's line needs (on a roof the foot
// follows its pitch, so none hangs under an eave).
//
// Skirt j's edge t on a side (0 x low, 1 x high, 2 y low, 3 y high) of its box (j even: ring j / 2's inner box, its
// cells inside it; odd: the finer ring's box, ring (j + 1) / 2's cells outside it): its ring r, cell c, the cell's two
// corners on the side (ka before kb along it) and where they are (`from`, `to`), and the side's horizontal away from
// the cell (`out_dir`); false past the box's span.
bool skirtEdge(int j, int side, int t, out int r, out ivec2 c, out int ka, out int kb, out vec2 from, out vec2 to,
               out vec2 out_dir)
{
    bool inside = (j & 1) == 0;
    r = (j + 1) / 2;
    ivec4 box = inside ? snowInnerBox(u.ring, r) : snowInnerBoxOuter(u.ring, r - 1);
    bool on_x = side < 2;                       // the side runs along y, at x = box.x or box.z
    bool high = (side & 1) == 1;
    ivec2 along = on_x ? ivec2(0, 1) : ivec2(1, 0);
    ivec2 across = ivec2(1, 1) - along;
    bool before = inside == high;               // the cell lies on the side's lower side across
    ivec2 first = high ? (on_x ? box.zy : box.xw) : box.xy;
    c = first + along * t - (before ? across : ivec2(0));
    int k_across = before ? 1 : 0;
    ka = on_x ? k_across : 2 * k_across;
    kb = ka + (on_x ? 2 : 1);
    from = vertexAt(r, c + ivec2(ka & 1, ka >> 1));
    to = vertexAt(r, c + ivec2(kb & 1, kb >> 1));
    out_dir = vec2(before ? across : -across);
    return t < (on_x ? box.w - box.y : box.z - box.x);
}

// Ring r's cell c's skirt under its edge from corner ka (at `from`) to kb (at `to`), where the cell is drawn: the
// edge's z at its ends (cellCornerZ: as the cell draws them), their bases, and the skirt's foot at its ends (low_a,
// low_b). The base is read along the edge (snowBaseAt) at its ends, at the texels' corners between them and at the
// middle of each row of texels, there the least of it and just before and just after it (where one four texels step
// and the next do not, the base changes there); between two readings it is even or a straight line. Where no two
// readings in a row step (SNOW_BASE_STEP_BLEND) the foot is the straight line between the ends' bases, lowered by the
// most the base falls under it and EDGE_SINK (on a pitched roof, a slope, it runs EDGE_SINK under the base); where they
// do, it is level, EDGE_SINK under the lowest reading. Either lies EDGE_SINK or more under the base all along the edge.
// False where the cell is not drawn or a texel by the edge holds no base.
bool skirtLine(int r, ivec2 c, int ka, int kb, vec2 from, vec2 to, out float za, out float zb, out float low_a,
               out float low_b, out float base_a, out float base_b)
{
    ivec4 own;
    ivec4 finer;
    ringParts(r, own, finer);
    float min_height = SNOW_MESH_MIN_SHARE * u.ring[r].z;
    float bases[4];
    za = 0.0;
    zb = 0.0;
    low_a = SNOW_NO_TERRAIN;
    low_b = SNOW_NO_TERRAIN;
    base_a = SNOW_NO_TERRAIN;
    base_b = SNOW_NO_TERRAIN;
    if (!cellDrawn(r, c, min_height, own, finer, bases))
    {
        return false;
    }
    za = cellCornerZ(r, c, ka, bases, min_height);
    zb = cellCornerZ(r, c, kb, bases, min_height);
    base_a = bases[ka];
    base_b = bases[kb];
    int readings = 2 << r;                      // a ring r cell is 2^r texels of the base: a row's middle, a corner, ...
    float lowest = min(base_a, base_b);
    float under = 0.0;                          // the most a reading lies under the line between the ends' bases
    bool steps = false;
    float before = base_a;
    vec2 near = (to - from) * (0.01 / float(1 << r));      // a hundredth of a texel along the edge
    for (int i = 1; i <= readings; ++i)
    {
        float t = float(i) / float(readings);
        vec2 p = mix(from, to, t);
        float here = i == readings ? base_b : snowBaseAt(p);
        if ((i & 1) == 1 && i < readings)
        {
            here = min(here, min(snowBaseAt(p - near), snowBaseAt(p + near)));
        }
        lowest = min(lowest, here);
        under = max(under, mix(base_a, base_b, t) - here);
        steps = steps || abs(here - before) > SNOW_BASE_STEP_BLEND;
        before = here;
    }
    low_a = (steps ? lowest : base_a - under) - EDGE_SINK;
    low_b = (steps ? lowest : base_b - under) - EDGE_SINK;
    return lowest >= SNOW_NO_TERRAIN_BELOW;
}

// Point p of the skirt under an edge from `from` to `to` whose ends' z are za, zb, its foot's low_a, low_b: 0 and 1 its
// foot at its start and end, 2 and 3 its top (on the edge) at its end and start, over the part of the edge over the
// foot (from where the two cross, if an end is under it); `at` how far along the edge (0 to 1). False where none of the
// edge is over the foot.
bool skirtPoint(vec2 from, vec2 to, float za, float zb, float low_a, float low_b, int p, out vec3 point, out float at)
{
    float a = 0.0;
    float b = 1.0;
    float da = za - low_a;
    float db = zb - low_b;
    point = vec3(from, low_a);
    at = 0.0;
    if (da < 0.0 && db < 0.0)
    {
        return false;
    }
    if (da < 0.0)
    {
        a = da / (da - db);
    }
    else if (db < 0.0)
    {
        b = da / (da - db);
    }
    at = p == 0 || p == 3 ? a : b;
    float foot = mix(low_a, low_b, at);
    point = vec3(mix(from, to, at), p < 2 ? foot : max(mix(za, zb, at), foot));
    return true;
}

// Skirt vertex `index` (counted from the first after the cells'): its skirt j, side, edge t and point (SKIRT_POINTS).
void skirtIndex(int index, out int j, out int side, out int t, out int point)
{
    int edge = index / 6;
    point = SKIRT_POINTS[index - edge * 6];
    j = 0;
    while (j < 3 && edge >= 4 * SKIRT_EDGES[j])
    {
        edge -= 4 * SKIRT_EDGES[j];
        ++j;
    }
    side = edge / SKIRT_EDGES[j];
    t = edge - side * SKIRT_EDGES[j];
}

// A skirt's vertex. Its top has the top's normal where it is a corner of the cell (the cell's own there, so a small
// skirt shades as the top beside it), its foot (and where the edge crosses `low`) the side's horizontal out of the cell.
void skirtVertex(int index)
{
    int j;
    int side;
    int t;
    int point;
    skirtIndex(index, j, side, t, point);
    if ((j + 1) / 2 < int(u.ray.y + 0.5))
    {
        gl_Position = NOWHERE;      // the skirt's ring is drawn by rays (llvksnowray): none on its seam
        return;
    }
    int r;
    ivec2 c;
    int ka;
    int kb;
    vec2 from;
    vec2 to;
    vec2 out_dir;
    float za;
    float zb;
    float low_a;
    float low_b;
    float base_a;
    float base_b;
    vec3 pos;
    float at;
    if (!skirtEdge(j, side, t, r, c, ka, kb, from, to, out_dir) ||
        !skirtLine(r, c, ka, kb, from, to, za, zb, low_a, low_b, base_a, base_b) ||
        !skirtPoint(from, to, za, zb, low_a, low_b, point, pos, at))
    {
        gl_Position = NOWHERE;
        return;
    }
    vec3 normal = vec3(out_dir, 0.0);
    if (point >= 2 && (at == 0.0 || at == 1.0))
    {
        int k = at == 0.0 ? ka : kb;
        normal = topNormal(r, c + ivec2(k & 1, k >> 1), at == 0.0 ? base_a : base_b);
    }
    emitVertex(pos.xy, pos.z, mix(base_a, base_b, at), normal);
}


void main()
{
    vary_eye = vec3(0.0);
    vary_world = vec2(0.0);
    vary_normal = vec3(0.0, 0.0, 1.0);
    vary_height = 0.0;
    if (gl_VertexIndex >= CELL_VERTICES)
    {
        skirtVertex(gl_VertexIndex - CELL_VERTICES);
        return;
    }
    int cell = gl_VertexIndex / 6;
    int corner = gl_VertexIndex - cell * 6;
    int r = 0;
    while (r < 2 && cell >= RING_CELLS[r] * RING_CELLS[r])
    {
        cell -= RING_CELLS[r] * RING_CELLS[r];
        ++r;
    }
    int n = RING_CELLS[r];
    ivec2 c = ivec2(cell % n, cell / n);
    float min_height = SNOW_MESH_MIN_SHARE * u.ring[r].z;
    if (r < int(u.ray.y + 0.5))
    {
        gl_Position = NOWHERE;     // the ring is drawn by rays (llvksnowray; ray.y is 0 where the mesh draws them all)
        return;
    }
    ivec4 own;
    ivec4 finer;
    ringParts(r, own, finer);
    float bases[4];
    if (!cellDrawn(r, c, min_height, own, finer, bases))
    {
        gl_Position = NOWHERE;
        return;
    }
    int k = CORNERS[corner].x + 2 * CORNERS[corner].y;
    ivec2 v = c + CORNERS[corner];
    // A corner with less than the least height goes down toward the ground (edgeZ: over it above half the least
    // height, under it below that), so the cell's edge meets the land without a step; on a seam the skirts close what
    // lies between this ring's edge and the other's.
    float land = bases[k];
    emitVertex(vertexAt(r, v), cellCornerZ(r, c, k, bases, min_height), land, topNormal(r, v, land));
}
)GLSL";

    // ------------------------------------------------------------------
    // Uniform blocks, as std140 lays them out.

    struct CoverUniforms
    {
        F32 rain_box[4];
        F32 snow_box[4];
        F32 info[4];
        S32 shift[4];
        F32 depth_to_ndc[2];
        F32 unused[2];
    };
    static_assert(sizeof(CoverUniforms) == 80, "CoverUniforms must match the std140 block SnowCover");

    struct SeedUniforms
    {
        F32 snow_box[4];
        F32 rain_box[4];
        F32 info[4];
        F32 limits[4];
        F32 depth_to_ndc[2];
        F32 base_info[2];
    };
    static_assert(sizeof(SeedUniforms) == 80, "SeedUniforms must match the std140 block SnowSeed");

    struct FloodUniforms
    {
        S32 step_size[4];
    };
    static_assert(sizeof(FloodUniforms) == 16, "FloodUniforms must match the std140 block SnowFlood");

    struct DistanceUniforms
    {
        F32 params[4];
        F32 water[4];
    };
    static_assert(sizeof(DistanceUniforms) == 32, "DistanceUniforms must match the std140 block SnowDistance");

    struct BaseUniforms
    {
        F32 snow_box[4];
        F32 info[4];
        S32 shift[4];
        F32 mix_info[4];
        F32 depth_to_ndc[2];
        F32 prep_info[2];
    };
    static_assert(sizeof(BaseUniforms) == 80 && LLRHI::SNOW_BASE_OPS == 5 && LLRHI::SNOW_BASE_PREP == 0 && LLRHI::SNOW_BASE_MORPH == 1 &&
                  LLRHI::SNOW_BASE_BAKE == 2 && LLRHI::SNOW_BASE_MIX == 3 && LLRHI::SNOW_BASE_RESTORE == 4, "BaseUniforms must match the std140 block SnowBase (BASE_BODY's ops)");
    static_assert(LLRHI::SNOW_MAP_RESOLUTION == 1024 && LLRHI::SNOW_TERRAIN_POINTS == 97, "TOP_GLSL's SNOW_BASE_MAP, TERRAIN_GLSL's last cell");

    struct BakeUniforms
    {
        F32 info[4];
        S32 shift[4];
    };
    static_assert(sizeof(BakeUniforms) == 32, "BakeUniforms must match the std140 block SnowBake");

    struct RingUniforms
    {
        F32 ring[LLRHI::SNOW_RINGS][4];
        F32 rows[4];
        F32 current_box[4];
        F32 previous_box[4];
        S32 shift[4];
        F32 camera[4];
        F32 params[4];
        F32 fade[4];
        F32 base_box[4];
        F32 dent_info[4];
        F32 dents[LLRHI::SNOW_DENTS][4];
        F32 dent_floors[LLRHI::SNOW_DENTS][4];
        F32 trail_info[4];
        F32 trail[LLRHI::SNOW_TRAIL_MAX][4];
        F32 trail_floors[LLRHI::SNOW_TRAIL_MAX][4];
    };
    static_assert(offsetof(RingUniforms, trail_info) == 1216 && offsetof(RingUniforms, trail) == 1232 &&
                  offsetof(RingUniforms, trail_floors) == 1232 + 16 * 96,
                  "RingUniforms' trail fields must lie where the std140 block SnowRing has them");
    static_assert(sizeof(RingUniforms) == 1216 + 16 + 2 * 16 * 96 && LLRHI::SNOW_RINGS == 3 && LLRHI::SNOW_DENTS == 32 &&
                  LLRHI::SNOW_TRAIL_MAX == 96,
                  "RingUniforms must match the std140 block SnowRing");
    static_assert(LLRHI::SNOW_RING_ROW[1] == 171 && LLRHI::SNOW_RING_ROW[2] == 342 && LLRHI::SNOW_TERRAIN_POINTS == 97 &&
                  LLRHI::SNOW_NO_TERRAIN == -10000.f && LLRHI::SNOW_HEIGHT_UNKNOWN == -1.f && LLRHI::SNOW_MESH_MIN_SHARE == 0.25f &&
                  LLRHI::SNOW_HEIGHT_INSIDE == -2.f && LLRHI::SNOW_TEXEL == 0.09375f && LLRHI::SNOW_BASE_STEP_LIMIT == 0.25f,
                  "LLVKSnow::TOP_GLSL's constants (SNOW_FACE_FROM_LAND: half SNOW_TEXEL; SNOW_BASE_STEP_BLEND)");
    static_assert(LLRHI::SNOW_BASE_RESTORE_REACH == 2 && LLRHI::SNOW_BASE_RESTORE_LEVEL == 0.04f && LLRHI::SNOW_BASE_RESTORE_PLANE == 0.02f && LLRHI::SNOW_BASE_OPEN_RADIUS == 2,
                  "BASE_BODY's RESTORE_REACH, RESTORE_LEVEL and RESTORE_PLANE");

    struct ViewUniforms
    {
        F32 params[4];
        F32 target[4];
        F32 depth_to_ndc[2];
        F32 unused[2];
    };
    static_assert(sizeof(ViewUniforms) == 48, "ViewUniforms must match the std140 block SnowView");
    static_assert(LLRHI::SNOW_VIEW_MAP == 0 && LLRHI::SNOW_VIEW_SEEDS == 1 && LLRHI::SNOW_VIEW_DISTANCE == 2 &&
                  LLRHI::SNOW_VIEW_COVER == 3 && LLRHI::SNOW_VIEW_ATLAS == 4 && LLRHI::SNOW_VIEW_BASE == 5 &&
                  LLRHI::SNOW_VIEW_LAND_DISTANCE == 6 && LLRHI::SNOW_VIEW_COUNT == 7, "VIEW_SHADER's kinds");

    struct MeshUniforms
    {
        F32 view[16];
        F32 view_proj[16];
        F32 ring[LLRHI::SNOW_RINGS][4];
        F32 base_box[4];
        F32 params[4];
        F32 ray[4];
    };
    static_assert(sizeof(MeshUniforms) == 224, "MeshUniforms must match the std140 block SnowMesh");
    static_assert(LLRHI::SNOW_RING_CELLS[0] == 170 && LLRHI::SNOW_RING_CELLS[1] == 170 && LLRHI::SNOW_RING_CELLS[2] == 139 &&
                  LLRHI::SNOW_MESH_EDGE_SINK == 0.02f && LLRHI::SNOW_MESH_INSIDE_SINK_CAP == 0.15f, "MESH_VERTEX_BODY's constants");
    // Six vertices for each cell of the three rings, then six for each edge of the seams' skirts: on each of the four
    // sides of ring 0's and ring 1's inner box, the ring's own cells inside it (at most its cells across) and the next
    // ring's outside it (half that). MESH_VERTEX_BODY's CELL_VERTICES and SKIRT_EDGES.
    constexpr U32 MESH_CELL_VERTICES = 6 * (LLRHI::SNOW_RING_CELLS[0] * LLRHI::SNOW_RING_CELLS[0] + LLRHI::SNOW_RING_CELLS[1] * LLRHI::SNOW_RING_CELLS[1] +
                                            LLRHI::SNOW_RING_CELLS[2] * LLRHI::SNOW_RING_CELLS[2]);
    constexpr U32 MESH_SKIRT_VERTICES = 6 * 4 * (LLRHI::SNOW_RING_CELLS[0] + LLRHI::SNOW_RING_CELLS[0] / 2 + LLRHI::SNOW_RING_CELLS[1] +
                                                 LLRHI::SNOW_RING_CELLS[1] / 2);
    constexpr U32 MESH_VERTICES = MESH_CELL_VERTICES + MESH_SKIRT_VERTICES;
    static_assert(MESH_CELL_VERTICES == 462726 && MESH_SKIRT_VERTICES == 12240 && LLRHI::SNOW_RING_CELLS[0] / 2 == 85 &&
                  LLRHI::SNOW_RING_CELLS[1] / 2 == 85 && LLRHI::SNOW_RING_CELLS[0] % 2 == 0 && LLRHI::SNOW_RING_CELLS[1] % 2 == 0,
                  "MESH_VERTEX_BODY's CELL_VERTICES and SKIRT_EDGES");
    // The G-buffer's attachments the mesh draws on: base colour, ORM and normal, then the emissive one and the
    // motion vectors when there.
    constexpr U32 MESH_MIN_COLORS = LLVKSnowMesh::MIN_COLORS;
    constexpr U32 MESH_MAX_COLORS = LLVKSnowMesh::MAX_COLORS;

    // What snow lies on and how: section 4.3's seeds.
    // - A surface within LAND_TOLERANCE of the land is the land (a coarser terrain LOD than the 1 m points lies up to
    //   about this far over them on a curved shore; a deck lower than this is buried).
    // - The land carries snow up to 60 degrees (tan 1.7321): the paint's own snow is a dusting there
    //   (SNOW_FLAT_LOW..HIGH), and the ring pass thins the height by the same facing on the slopes below it.
    // - A step down of STEP_LIMIT between neighbouring texels is an edge.
    // - Snow lies right down to the water (WATER_MARGIN 0): the shore falls to 0 by the distance field's repose,
    //   at the first texel under the water, and the mesh's face meets the ground (MESH_VERTEX_BODY's edgeZ) a few
    //   cm before it, at the waterline, not level with the water over a width.
    constexpr F32 LAND_TOLERANCE = 0.1f;                // m
    constexpr F32 TAN_STEEPEST = 1.7321f;
    constexpr F32 STEP_LIMIT = LLRHI::SNOW_BASE_STEP_LIMIT;     // m
    constexpr F32 WATER_MARGIN = 0.f;                   // m
    // The ring's seam: 20 to 26 m (LLRHI::SNOW_FADE_NEAR, SNOW_FADE_FAR) fade into the paint.

    void packBox(F32 (&out)[4], const LLRHI::SnowBox& box)
    {
        out[0] = box.centre[0];
        out[1] = box.centre[1];
        out[2] = box.top;
        out[3] = box.half;
    }

    // ------------------------------------------------------------------
    // The renderer

    class Renderer
    {
    public:
        bool cover(const LLRHI::SnowCoverPass& pass);
        bool base(const LLRHI::SnowBasePass& pass);
        bool seed(const LLRHI::SnowSeedPass& pass);
        bool flood(const LLRHI::SnowFloodPass& pass);
        bool distance(const LLRHI::SnowDistancePass& pass);
        bool bake(const LLRHI::SnowBakePass& pass);
        bool ring(const LLRHI::SnowRingPass& pass);
        bool view(const LLRHI::SnowViewPass& pass);

    private:
        // One pass of the chain: set up at its first use (a pass that could not be is not tried again).
        struct Slot
        {
            LLVKFullscreen::Pass pass;
            bool tried = false;
            bool made = false;
            bool logged = false;
        };

        bool ready(Slot& slot, const char* name, const std::string& source, U32 images, LLVKFullscreen::Blend blend = LLVKFullscreen::Blend::Replace);
        bool log(Slot& slot, const LLVKMirror::Target& target, const char* name);

        Slot mCover, mBase, mSeed, mFlood, mDistance, mBake, mRing, mView;
        // The textures each pass samples, kept so that no frame allocates them anew.
        std::vector<LLVKTracker::GLName> mSampled;
    };

    Renderer sRenderer;

    bool Renderer::ready(Slot& slot, const char* name, const std::string& source, U32 images, LLVKFullscreen::Blend blend)
    {
        if (!slot.tried)
        {
            slot.tried = true;
            slot.made = slot.pass.init(name, source.c_str(), images, blend);
            if (!slot.made)
            {
                LL_WARNS("VKSnow") << "The snow pass '" << name << "' could not be set up; it stays off" << LL_ENDL;
            }
        }
        return slot.made;
    }

    // The first recorded pass of each kind says what it drew on.
    bool Renderer::log(Slot& slot, const LLVKMirror::Target& target, const char* name)
    {
        if (!slot.logged)
        {
            slot.logged = true;
            LL_INFOS("VKSnow") << "Snow: " << name << " on " << target.width << "x" << target.height << ", format " << (U32)target.color_formats[0] << LL_ENDL;
        }
        return true;
    }

    bool Renderer::cover(const LLRHI::SnowCoverPass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = std::string(COVER_HEAD) + COMMON + COVER_BODY;
        if (!pass.rain_depth || !pass.snow_depth || !ready(mCover, "snow cover", source, 3))
        {
            return false;
        }
        mSampled.assign({ pass.rain_depth, pass.snow_depth });
        if (pass.previous)
        {
            mSampled.push_back(pass.previous);
        }
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        CoverUniforms uniforms = {};
        packBox(uniforms.rain_box, pass.rain);
        packBox(uniforms.snow_box, pass.snow);
        uniforms.info[0] = LLRHI::SNOW_COVER_BIAS;
        uniforms.info[1] = pass.previous ? 1.f : 0.f;
        uniforms.shift[0] = pass.previous_shift[0];
        uniforms.shift[1] = pass.previous_shift[1];
        LLVKFullscreen::depthToNDC(uniforms.depth_to_ndc);
        LLVKFullscreen::Image images[3];
        images[0].texture = pass.rain_depth;
        images[1].texture = pass.snow_depth;
        images[2].texture = pass.previous;      // 0: the stand-in (info.y 0: never read)
        const bool drawn = mCover.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 3);
        LLVKTracker::endPass();
        return drawn && log(mCover, target, "cover memory");
    }

    bool Renderer::base(const LLRHI::SnowBasePass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = std::string(BASE_HEAD) + COMMON + LLVKSnow::TOP_GLSL + TERRAIN_GLSL + BASE_BODY;
        const bool needs_land = pass.op == LLRHI::SNOW_BASE_PREP || pass.op == LLRHI::SNOW_BASE_RESTORE;
        const bool one = pass.op == LLRHI::SNOW_BASE_MORPH;
        const bool two = pass.op == LLRHI::SNOW_BASE_BAKE || pass.op == LLRHI::SNOW_BASE_MIX || pass.op == LLRHI::SNOW_BASE_RESTORE;
        if (pass.op >= LLRHI::SNOW_BASE_OPS || (needs_land && (!pass.snow_depth || !pass.terrain)) || ((one || two) && !pass.a) ||
            (two && !pass.b) || !ready(mBase, "snow base", source, 4))
        {
            return false;
        }
        mSampled.clear();
        if (needs_land)
        {
            mSampled.push_back(pass.snow_depth);
            mSampled.push_back(pass.terrain);
        }
        if (one || two)
        {
            mSampled.push_back(pass.a);
        }
        if (two)
        {
            mSampled.push_back(pass.b);
        }
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        BaseUniforms uniforms = {};
        packBox(uniforms.snow_box, pass.snow);
        uniforms.info[0] = (F32)pass.op;
        uniforms.info[1] = (F32)llclamp(pass.radius, 0, 8);
        uniforms.info[2] = pass.maximum ? 1.f : 0.f;
        uniforms.prep_info[0] = pass.objects ? 1.f : 0.f;
        if (pass.op == LLRHI::SNOW_BASE_MORPH)
        {
            uniforms.shift[0] = llclamp(pass.dir[0], -1, 1);
            uniforms.shift[1] = llclamp(pass.dir[1], -1, 1);
        }
        else
        {
            uniforms.shift[0] = pass.previous_shift[0];
            uniforms.shift[1] = pass.previous_shift[1];
        }
        uniforms.mix_info[0] = std::isfinite(pass.seconds) ? llmax(pass.seconds, 0.f) : 0.f;
        uniforms.mix_info[1] = LLRHI::SNOW_FADE_UP;
        uniforms.mix_info[2] = LLRHI::SNOW_FADE_DOWN;
        LLVKFullscreen::depthToNDC(uniforms.depth_to_ndc);
        LLVKFullscreen::Image images[4];
        images[0].texture = needs_land ? pass.snow_depth : 0;       // 0: the stand-in (this op never reads it)
        images[1].texture = needs_land ? pass.terrain : 0;
        images[2].texture = (one || two) ? pass.a : 0;
        images[3].texture = two ? pass.b : 0;
        const bool drawn = mBase.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 4);
        LLVKTracker::endPass();
        return drawn && log(mBase, target, "base");
    }

    bool Renderer::seed(const LLRHI::SnowSeedPass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = std::string(SEED_HEAD) + COMMON + LLVKSnow::TOP_GLSL + BASE_GLSL + SEED_BODY;
        if (!pass.snow_depth || !pass.base || !ready(mSeed, "snow seeds", source, 3))
        {
            return false;
        }
        mSampled.assign({ pass.snow_depth, pass.base });
        if (pass.cover)
        {
            mSampled.push_back(pass.cover);
        }
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        SeedUniforms uniforms = {};
        packBox(uniforms.snow_box, pass.snow);
        packBox(uniforms.rain_box, pass.rain);
        uniforms.info[0] = std::isfinite(pass.water_height) ? pass.water_height : -1.0e6f;
        uniforms.info[1] = pass.cover ? 1.f : 0.f;
        uniforms.info[2] = LAND_TOLERANCE;
        uniforms.info[3] = TAN_STEEPEST;
        uniforms.limits[0] = STEP_LIMIT;
        uniforms.limits[1] = WATER_MARGIN;
        uniforms.base_info[0] = pass.objects ? 1.f : 0.f;
        LLVKFullscreen::depthToNDC(uniforms.depth_to_ndc);
        LLVKFullscreen::Image images[3];
        images[0].texture = pass.snow_depth;
        images[1].texture = pass.base;
        images[2].texture = pass.cover;         // 0: the stand-in (info.y 0: never read)
        const bool drawn = mSeed.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 3);
        LLVKTracker::endPass();
        return drawn && log(mSeed, target, "seeds");
    }

    bool Renderer::flood(const LLRHI::SnowFloodPass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = FLOOD_SHADER;
        if (!pass.source || pass.step == 0 || !ready(mFlood, "snow flood", source, 1))
        {
            return false;
        }
        mSampled.assign(1, pass.source);
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        FloodUniforms uniforms = {};
        uniforms.step_size[0] = (S32)pass.step;
        LLVKFullscreen::Image images[1];
        images[0].texture = pass.source;
        const bool drawn = mFlood.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 1);
        LLVKTracker::endPass();
        return drawn && log(mFlood, target, "flood");
    }

    bool Renderer::distance(const LLRHI::SnowDistancePass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = DISTANCE_SHADER;
        if (!pass.seeds || !pass.base || !ready(mDistance, "snow distance", source, 2))
        {
            return false;
        }
        mSampled.assign({ pass.seeds, pass.base });
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        DistanceUniforms uniforms = {};
        uniforms.params[0] = LLRHI::SNOW_TEXEL;
        uniforms.params[1] = LLRHI::SNOW_DISTANCE_FAR;
        uniforms.params[2] = LLRHI::SNOW_BASE_STEP_LIMIT;
        uniforms.params[3] = pass.objects ? 1.f : 0.f;
        uniforms.water[0] = std::isfinite(pass.water_height) ? pass.water_height + WATER_MARGIN : -1.0e6f;
        LLVKFullscreen::Image images[2];
        images[0].texture = pass.seeds;
        images[1].texture = pass.base;
        const bool drawn = mDistance.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 2);
        LLVKTracker::endPass();
        return drawn && log(mDistance, target, "distance field");
    }

    bool Renderer::bake(const LLRHI::SnowBakePass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = std::string(BAKE_HEAD) + COMMON + BAKE_BODY;
        if (!pass.current || !ready(mBake, "snow bake", source, 2))
        {
            return false;
        }
        mSampled.assign(1, pass.current);
        if (pass.previous)
        {
            mSampled.push_back(pass.previous);
        }
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        BakeUniforms uniforms = {};
        uniforms.info[0] = std::isfinite(pass.seconds) ? llmax(pass.seconds, 0.f) : 0.f;
        uniforms.info[1] = pass.previous ? 1.f : 0.f;
        uniforms.info[2] = LLRHI::SNOW_FADE_UP;
        uniforms.info[3] = LLRHI::SNOW_FADE_DOWN;
        uniforms.shift[0] = pass.previous_shift[0];
        uniforms.shift[1] = pass.previous_shift[1];
        LLVKFullscreen::Image images[2];
        images[0].texture = pass.previous;      // 0: the stand-in (info.y 0: never read)
        images[1].texture = pass.current;
        const bool drawn = mBake.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 2);
        LLVKTracker::endPass();
        return drawn && log(mBake, target, "bake");
    }

    // Research/403 section 4.6: dents (the avatars' or the footprints that stay) into the uniform block's arrays (at
    // most `most`; one with a value that is not a number is left out): the segment, the floor, the radius. Returns how
    // many. None without the land (dents null).
    U32 packDents(const LLRHI::SnowDent* dents, U32 count, U32 most, F32 (*segments)[4], F32 (*floors)[4])
    {
        U32 packed = 0;
        for (U32 i = 0; dents && i < llmin(count, most); ++i)
        {
            const LLRHI::SnowDent& dent = dents[i];
            if (LLRHI::snowDentFinite(dent) && dent.radius > 0.f)
            {
                segments[packed][0] = dent.a[0];
                segments[packed][1] = dent.a[1];
                segments[packed][2] = dent.b[0];
                segments[packed][3] = dent.b[1];
                floors[packed][0] = dent.floor_z;
                floors[packed][1] = dent.radius;
                ++packed;
            }
        }
        return packed;
    }

    bool Renderer::ring(const LLRHI::SnowRingPass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = std::string(RING_HEAD) + LLVKWetLook::SNOW_NOISE_GLSL + LLVKWetLook::SNOW_LOOK_GLSL + COMMON +
                                          LLVKSnow::TOP_GLSL + BASE_GLSL + LLVKSnow::SHAPE_GLSL + RING_BODY;
        if (!pass.current || !ready(mRing, "snow rings", source, 3))
        {
            return false;
        }
        mSampled.assign(1, pass.current);
        if (pass.previous)
        {
            mSampled.push_back(pass.previous);
        }
        if (pass.base)
        {
            mSampled.push_back(pass.base);
        }
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        RingUniforms uniforms = {};
        for (U32 r = 0; r < LLRHI::SNOW_RINGS; ++r)
        {
            uniforms.ring[r][0] = pass.rings[r].origin[0];
            uniforms.ring[r][1] = pass.rings[r].origin[1];
            uniforms.ring[r][2] = pass.rings[r].cell;
            uniforms.ring[r][3] = (F32)LLRHI::SNOW_RING_CELLS[r];
            uniforms.rows[r] = (F32)LLRHI::SNOW_RING_ROW[r];
        }
        packBox(uniforms.current_box, pass.current_box);
        packBox(uniforms.previous_box, pass.previous_box);
        uniforms.shift[0] = pass.previous_shift[0];
        uniforms.shift[1] = pass.previous_shift[1];
        uniforms.shift[2] = pass.previous ? 1 : 0;
        uniforms.camera[0] = pass.camera[0];
        uniforms.camera[1] = pass.camera[1];
        uniforms.camera[2] = pass.world_offset[0];
        uniforms.camera[3] = pass.world_offset[1];
        uniforms.params[0] = std::isfinite(pass.height) ? llclamp(pass.height, 0.f, 1.f) : 0.f;
        uniforms.params[1] = std::isfinite(pass.cover) ? llclamp(pass.cover, 0.f, 1.f) : 0.f;
        uniforms.params[2] = std::isfinite(pass.seconds) ? llmax(pass.seconds, 0.f) : 0.f;
        uniforms.params[3] = pass.objects ? 1.f : 0.f;
        uniforms.fade[0] = LLRHI::SNOW_FADE_NEAR;
        uniforms.fade[1] = LLRHI::SNOW_FADE_FAR;
        uniforms.fade[2] = LLRHI::SNOW_FADE_UP;
        uniforms.fade[3] = LLRHI::SNOW_FADE_DOWN;
        // The dents need the base (they are heights over it): none without it.
        packBox(uniforms.base_box, pass.base_box);
        const U32 dents = packDents(pass.base ? pass.dents : nullptr, pass.dent_count, LLRHI::SNOW_DENTS, uniforms.dents, uniforms.dent_floors);
        const U32 trail = packDents(pass.base ? pass.trail : nullptr, pass.trail_count, LLRHI::SNOW_TRAIL_MAX, uniforms.trail,
                                    uniforms.trail_floors);
        uniforms.trail_info[0] = (F32)trail;
        uniforms.trail_info[1] = std::isfinite(pass.trail_fill) ? llmax(pass.trail_fill, 0.f) : 0.f;
        uniforms.trail_info[2] = LLRHI::SNOW_TRAIL_CELL_MAX;
        uniforms.dent_info[0] = (F32)dents;
        uniforms.dent_info[1] = LLRHI::SNOW_DENT_EDGE_CELL_SHARE;
        uniforms.dent_info[2] = LLRHI::SNOW_DENT_CELL_SHARE;
        uniforms.dent_info[3] = pass.base ? 1.f : 0.f;        // the base's slope thins the snow (flatShare)
        LLVKFullscreen::Image images[3];
        images[0].texture = pass.current;
        images[1].texture = pass.previous;      // 0: the stand-in (shift.z 0: never read)
        images[2].texture = pass.base;          // 0: the stand-in (no dents, dent_info.w 0: never read)
        const bool drawn = mRing.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 3);
        LLVKTracker::endPass();
        // The textures the snow's mesh samples later, in the layout it samples them in.
        mSampled.clear();
        for (const U32 name : pass.readable)
        {
            if (name)
            {
                mSampled.push_back(name);
            }
        }
        bool prepared = true;       // nothing asked: nothing to do
        if (drawn && !mSampled.empty())
        {
            prepared = LLVKTracker::prepareSampled(mSampled);
            if (prepared)
            {
                LLVKTracker::endPass();
            }
        }
        return drawn && prepared && log(mRing, target, "rings");
    }

    bool Renderer::view(const LLRHI::SnowViewPass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        static const std::string source = VIEW_SHADER;
        if (!pass.texture || pass.corner_size == 0 || pass.kind >= LLRHI::SNOW_VIEW_COUNT ||
            !ready(mView, "snow view", source, 1, LLVKFullscreen::Blend::PremultipliedOver))
        {
            return false;
        }
        mSampled.assign(1, pass.texture);
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        ViewUniforms uniforms = {};
        uniforms.params[0] = (F32)pass.kind;
        uniforms.params[1] = std::isfinite(pass.scale) && pass.scale > 0.f ? pass.scale : 1.f;
        uniforms.params[2] = (F32)llmin(pass.corner_size, llmin(target.width, target.height));
        uniforms.target[0] = (F32)llmax(target.width, 1u);
        uniforms.target[1] = (F32)llmax(target.height, 1u);
        LLVKFullscreen::depthToNDC(uniforms.depth_to_ndc);
        LLVKFullscreen::Image images[1];
        images[0].texture = pass.texture;
        // The snow map's depth is a depth texture of another target (not bound now): sampled as any texture.
        const bool drawn = mView.pass.draw(cmd, target, &uniforms, sizeof(uniforms), images, 1);
        LLVKTracker::endPass();
        return drawn;
    }

    // ------------------------------------------------------------------
    // The mesh (section 4.5): not a fullscreen pass, so a pipeline of its own: the vertex stage reads the
    // atlas and the land; the depth, stencil, cull and viewport state are dynamic and come from the GL state
    // LLVKTracker::beginPass records (llvknative's packets keep the same list); the colour writes and the
    // polygon fill are fixed. One pipeline per G-buffer format (3 to 5 attachments, the depth's format and
    // stencil), made at its first use and kept.
    class MeshPass
    {
    public:
        bool draw(const LLRHI::SnowMeshPass& pass);

        // research/159 3.1 (--bake-shaders): the shaders made ahead of their first use (the pipelines are made
        // per G-buffer format at the first draw).
        bool bake() { return ready(); }

    private:
        bool ready();
        VkPipeline pipeline(const LLVKMirror::Target& target);
        VkDescriptorSet uniformSet(const MeshUniforms& uniforms);

        bool mTried = false;
        bool mReady = false;
        bool mLogged = false;
        VkShaderModule mVertex = VK_NULL_HANDLE;
        VkShaderModule mFragment[MESH_MAX_COLORS - MESH_MIN_COLORS + 1] = {};     // by the attachments: 3, 4, 5
        VkDescriptorSetLayout mSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout mLayout = VK_NULL_HANDLE;
        std::map<LLVKSnowMesh::Key, VkPipeline> mPipelines;   // null where making it failed (not retried)
        std::vector<LLVKTracker::GLName> mSampled;
    };

    MeshPass sMesh;

    bool MeshPass::ready()
    {
        if (mTried)
        {
            return mReady;
        }
        mTried = true;
        const std::string vertex = std::string(MESH_VERTEX_HEAD) + LLVKSnow::MESH_BLOCK_GLSL + LLVKSnow::TOP_GLSL + BASE_GLSL + MESH_VERTEX_BODY;
        LLVKShader::Program vertex_program;
        if (!LLVKShader::build({ { LLVKShader::Stage::Vertex, vertex } }, vertex_program))
        {
            LL_WARNS("VKSnow") << "The snow mesh's vertex shader failed: " << vertex_program.log << LL_ENDL;
            return false;
        }
        mVertex = vertex_program.modules[0];
        for (U32 colors = MESH_MIN_COLORS; colors <= MESH_MAX_COLORS; ++colors)
        {
            const std::string fragment = std::string("#version 450\n#define COLOR_COUNT ") + std::to_string(colors) + "\n" + LLVKSnow::MESH_BLOCK_GLSL +
                                         LLVKSnow::MESH_FRAGMENT_HEAD_GLSL + LLVKWetLook::SNOW_NOISE_GLSL + LLVKWetLook::SNOW_LOOK_GLSL + LLVKSnow::MESH_FRAGMENT_BODY_GLSL;
            LLVKShader::Program fragment_program;
            if (!LLVKShader::build({ { LLVKShader::Stage::Fragment, fragment } }, fragment_program))
            {
                LL_WARNS("VKSnow") << "The snow mesh's fragment shader (" << colors << " attachments) failed: " << fragment_program.log << LL_ENDL;
                return false;
            }
            mFragment[colors - MESH_MIN_COLORS] = fragment_program.modules[0];
        }
        // The block at its shifted binding (LLVKShader::build), both stages; the atlas and the land, the vertex stage.
        VkDescriptorSetLayoutBinding bindings[3] = {};
        bindings[0] = { LLVKShader::UNIFORM_BLOCK_BINDING_SHIFT, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
        bindings[1] = { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr };
        bindings[2] = { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr };
        VkDevice device = LLVKDevice::instance().getDevice();
        VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        set_info.bindingCount = 3;
        set_info.pBindings = bindings;
        if (vkCreateDescriptorSetLayout(device, &set_info, nullptr, &mSetLayout) != VK_SUCCESS)
        {
            return false;
        }
        VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &mSetLayout;
        mReady = vkCreatePipelineLayout(device, &layout_info, nullptr, &mLayout) == VK_SUCCESS;
        return mReady;
    }

    VkPipeline MeshPass::pipeline(const LLVKMirror::Target& target)
    {
        const LLVKSnowMesh::Key key = LLVKSnowMesh::Key::of(target);
        auto it = mPipelines.find(key);
        if (it != mPipelines.end())
        {
            return it->second;
        }
        const VkPipelineVertexInputStateCreateInfo vertex = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };   // none
        VkPipeline result = LLVKSnowMesh::makePipeline(key, target.color_count, mVertex, mFragment[target.color_count - MESH_MIN_COLORS], mLayout,
                                                       vertex, "mesh");
        mPipelines[key] = result;
        return result;
    }

    // The uniforms in the frame's ring, with the atlas and the land (as LLVKFullscreen::Pass's set).
    VkDescriptorSet MeshPass::uniformSet(const MeshUniforms& uniforms)
    {
        VkDescriptorImageInfo images[2];
        for (U32 i = 0; i < 2; ++i)
        {
            const LLVKTracker::Sampled sampled = LLVKTracker::sampledTexture(mSampled[i]);
            images[i] = { sampled.sampler, sampled.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        }
        return LLVKSnowMesh::uniformSet(mSetLayout, &uniforms, sizeof(uniforms), images, 2);
    }

    // LLRHI_SNOW_MESH_TINT=1 (read once): the mesh's albedo by height over the land, red to yellow (a diagnostic).
    bool meshTint()
    {
        static const bool tint = []()
        {
            U64 value = 0;
            LLRHI::envNumber("LLRHI_SNOW_MESH_TINT", 0, 1, value);
            return value == 1;
        }();
        return tint;
    }

    bool MeshPass::draw(const LLRHI::SnowMeshPass& pass)
    {
        std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock());
        const LLRHI::SnowTop& top = pass.top;
        if (!top.atlas || !top.base || !ready())
        {
            return false;
        }
        // Both were made readable by this frame's ring pass (SnowRingPass::readable): no barrier inside the
        // G-buffer's rendering, which then goes on in the same scope.
        mSampled.assign({ top.atlas, top.base });
        LLVKMirror::Target target;
        VkCommandBuffer cmd = LLVKTracker::beginPass(mSampled, target);
        if (!cmd)
        {
            return false;
        }
        bool drawn = false;         // the mesh (what record_mesh answers: the wet look takes the snow's top from the mesh's pixels)
        // A G-buffer with its stencil, its depth written (not sampled).
        if (target.color_count >= MESH_MIN_COLORS && target.color_count <= MESH_MAX_COLORS && target.stencil &&
            target.depth_format != VK_FORMAT_UNDEFINED && !target.depth_read_only)
        {
            MeshUniforms uniforms = {};
            memcpy(uniforms.view, pass.view, sizeof(uniforms.view));
            memcpy(uniforms.view_proj, pass.view_proj, sizeof(uniforms.view_proj));
            for (U32 r = 0; r < LLRHI::SNOW_RINGS; ++r)
            {
                uniforms.ring[r][0] = top.rings[r].origin[0];
                uniforms.ring[r][1] = top.rings[r].origin[1];
                uniforms.ring[r][2] = top.rings[r].cell;
                uniforms.ring[r][3] = (F32)LLRHI::SNOW_RING_CELLS[r];
            }
            packBox(uniforms.base_box, top.base_box);
            uniforms.params[0] = pass.world_offset[0];
            uniforms.params[1] = pass.world_offset[1];
            uniforms.params[2] = meshTint() ? 1.f : 0.f;
            uniforms.params[3] = pass.objects ? 1.f : 0.f;
            // The rings by rays: the mesh leaves them out (ray.y of them, the finest first), only where the rays can draw them.
            U32 ray_tile = LLVKSnowRay::usable(target, pass.volume) ? LLVKSnowRay::tile(pass.volume) : 0;
            U32 ray_rings = ray_tile > 0 ? LLVKSnowRay::rings() : 0;
            uniforms.ray[0] = (F32)ray_tile;
            uniforms.ray[1] = (F32)ray_rings;
            // The rays' own set is had first: where it cannot be, the mesh draws every ring (ray.x and ray.y 0) as it would without them.
            if (ray_tile > 0 && !LLVKSnowRay::prepare(target, &uniforms, sizeof(uniforms), top.atlas, top.base))
            {
                static bool logged = false;
                if (!logged)
                {
                    logged = true;
                    LL_WARNS("VKSnow") << "Snow: the rays' descriptor set could not be had: the mesh draws the rings" << LL_ENDL;
                }
                ray_tile = 0;
                ray_rings = 0;
                uniforms.ray[0] = 0.f;
                uniforms.ray[1] = 0.f;
            }
            // Where the rays draw every ring all of the mesh's vertices are nowhere: no set and no draw (the pipeline is had all the
            // same, so that the setting's turning off, or the rays' failing, does not stop a frame to build it).
            const bool mesh_has_cells = ray_rings < LLRHI::SNOW_RINGS;
            VkPipeline pipeline = this->pipeline(target);
            VkDescriptorSet set = (pipeline && mesh_has_cells) ? uniformSet(uniforms) : VK_NULL_HANDLE;
            if (set)
            {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mLayout, 0, 1, &set, 0, nullptr);
                vkCmdDraw(cmd, MESH_VERTICES, 1, 0, 0);
                drawn = true;
            }
            // The rings by rays in boxes (research/430), after the mesh: the same block, atlas and land.
            if (ray_tile > 0 && LLVKSnowRay::record(cmd, ray_tile, ray_rings))
            {
                drawn = true;
            }
            // The far shell, in the same pass (research/421): the same block, no textures. Its own result: the mesh's `drawn`
            // says that the mesh's pixels (the wet look's snow top) are in the G-buffer.
            LLVKSnowShell::draw(cmd, target, pass, &uniforms, sizeof(uniforms));
        }
        LLVKTracker::endPass();
        if (drawn && !mLogged)
        {
            mLogged = true;
            LL_INFOS("VKSnow") << "Snow: mesh on " << target.width << "x" << target.height << ", " << target.color_count
                               << " attachments, depth format " << (U32)target.depth_format << LL_ENDL;
        }
        return drawn;
    }

    bool record_cover(const LLRHI::SnowCoverPass& pass) { return sRenderer.cover(pass); }
    bool record_base(const LLRHI::SnowBasePass& pass) { return sRenderer.base(pass); }
    bool record_seed(const LLRHI::SnowSeedPass& pass) { return sRenderer.seed(pass); }
    bool record_flood(const LLRHI::SnowFloodPass& pass) { return sRenderer.flood(pass); }
    bool record_distance(const LLRHI::SnowDistancePass& pass) { return sRenderer.distance(pass); }
    bool record_bake(const LLRHI::SnowBakePass& pass) { return sRenderer.bake(pass); }
    bool record_ring(const LLRHI::SnowRingPass& pass) { return sRenderer.ring(pass); }
    bool record_view(const LLRHI::SnowViewPass& pass) { return sRenderer.view(pass); }
    bool record_mesh(const LLRHI::SnowMeshPass& pass) { return sMesh.draw(pass); }
}

const char* LLVKSnow::baseGlsl()
{
    return BASE_GLSL;
}

void LLVKSnow::install()
{
    if (LLRHI::sSnowHeightEnv == 0.f)
    {
        LL_INFOS("VKSnow") << "Snow off (LLRHI_SNOW_HEIGHT=0)" << LL_ENDL;
        return;
    }
    LLRHI::sSnowCover = &record_cover;
    LLRHI::sSnowBase = &record_base;
    LLRHI::sSnowSeed = &record_seed;
    LLRHI::sSnowFlood = &record_flood;
    LLRHI::sSnowDistance = &record_distance;
    LLRHI::sSnowBake = &record_bake;
    LLRHI::sSnowRing = &record_ring;
    LLRHI::sSnowView = &record_view;
    LLRHI::sSnowMesh = &record_mesh;
    LLVKShader::addBakeStep("snow mesh", []() { std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock()); return sMesh.bake(); });  // research/159 3.1
    LLVKShader::addBakeStep("snow ray", []() { std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock()); return LLVKSnowRay::bake(); });
    LLVKShader::addBakeStep("snow shell", []() { std::lock_guard<LLVKTrackerMutex> lock(LLVKTracker::lock()); return LLVKSnowShell::bake(); });
}
