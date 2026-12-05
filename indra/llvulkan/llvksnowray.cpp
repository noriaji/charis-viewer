/**
 * @file llvksnowray.cpp
 * @brief The snow's volume drawn by rays through boxes (research/430): the rings as columns of the base's pixels (on by default).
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

#include "llvksnowray.h"

#include "llrhi.h"
#include "llrhisnow.h"
#include "llvkdevice.h"
#include "llvkshader.h"
#include "llvksnow.h"
#include "llvksnowmesh.h"
#include "llvkwetlook.h"

#include "vk_mem_alloc.h"
#include "llvkdispatch.h"     // after VMA: it declares members with Vulkan function names

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

// The volume (research/430 section 2): what a point being in the snow is, and where a ray first comes into it. Apart from
// how it is drawn, and from where the corners' heights come from: the includer defines, in front of this text,
//   vec4  snowVolCorners(ivec2 px)               the top's z at the pixel's four corners: x0y0, x1y0, x0y1, x1y1
//   float snowVolLow(ivec2 px, vec4 corners)     the column's bottom z
//   vec4  snowVolInset(ivec2 px)                 how far the column's sides are drawn in from the pixel's: -x, +x, -y, +y (m)
// (a pixel with no column: the bottom above every corner). A pixel px (whole numbers, the grid's) covers
// [px, px + 1] * cell m in x and y, half open (a point on the boundary belongs to the pixel of larger index); its column
// only [px + inset.x, px + 1 - inset.y] in x and [px + inset.z, px + 1 - inset.w] in y (research/433: a side facing a drop
// of the base is drawn in by half a pixel, where the edge of the base lies somewhere in the pixel). Positions
// are in the frame of the pixel `frame` (x, y: metres from its lower corner; z: agent z). The top over a pixel is two
// triangles split along its (0, 0) to (1, 1) diagonal. A ray (o + t d, t >= 0, d a unit vector) enters a column from
// above or from the side; one that comes up into it from under its bottom is not counted, nor is one that comes
// into it from a neighbour's column it was already in (the neighbour's own point of entry).
const char* const LLVKSnowRay::VOLUME_GLSL = R"GLSL(
// The top over a pixel at f (0 to 1 each way) from its corners' z.
float snowVolTop(vec4 c, vec2 f)
{
    return f.x >= f.y ? c.x + (c.y - c.x) * f.x + (c.w - c.y) * f.y
                      : c.x + (c.w - c.z) * f.x + (c.z - c.x) * f.y;
}

// The top's slope (rise per metre in x and y) over the triangle f lies in.
vec2 snowVolSlope(vec4 c, vec2 f, float cell)
{
    return (f.x >= f.y ? vec2(c.y - c.x, c.w - c.y) : vec2(c.w - c.z, c.z - c.x)) / cell;
}

// The position's place in pixel px, 0 to 1 each way (clamped: a point on the boundary).
vec2 snowVolPlace(ivec2 px, ivec2 frame, vec2 p, float cell)
{
    return clamp((p - vec2(px - frame) * cell) / cell, 0.0, 1.0);
}

// Whether the point p (the frame's, z agent's) is in the column of px (the boundary's too: the closed column).
bool snowVolContains(ivec2 px, ivec2 frame, vec3 p, float cell)
{
    vec4 c = snowVolCorners(px);
    if (p.z < snowVolLow(px, c) || p.z > snowVolTop(c, snowVolPlace(px, frame, p.xy, cell)))
    {
        return false;
    }
    vec2 rel = p.xy - vec2(px - frame) * cell;
    vec4 in_by = snowVolInset(px);
    return rel.x >= in_by.x - 1.0e-4 && rel.x <= cell - in_by.y + 1.0e-4 && rel.y >= in_by.z - 1.0e-4 && rel.y <= cell - in_by.w + 1.0e-4;
}

// One axis of the column's box: the ray's range [ta, tb] cut to lo..hi (open at hi: `half_open`). False where the ray
// is out of the box for good. `enter` the t where the ray comes in through this axis's faces.
bool snowVolSlab(float o, float d, float lo, float hi, bool half_open, inout float ta, inout float tb, out float enter)
{
    enter = -1e30;
    if (abs(d) < 1e-9)
    {
        return o >= lo && (half_open ? o < hi : o <= hi);
    }
    float t0 = (lo - o) / d;
    float t1 = (hi - o) / d;
    if (t0 > t1)
    {
        float swap = t0;
        t0 = t1;
        t1 = swap;
    }
    enter = t0;
    ta = max(ta, t0);
    tb = min(tb, t1);
    return true;
}

// The first place the ray enters the column of px from above or from the side (t_hit, and the top's or the side's
// normal n, z up). `frame`: the pixel whose lower corner the xy of o is from; o, d in metres, d a unit vector.
bool snowVolPixelHit(ivec2 px, ivec2 frame, vec3 o, vec3 d, float cell, out float t_hit, out vec3 n)
{
    t_hit = 0.0;
    n = vec3(0.0, 0.0, 1.0);
    vec4 c = snowVolCorners(px);
    float low = snowVolLow(px, c);
    float high = max(max(c.x, c.y), max(c.z, c.w));
    vec2 lo2 = vec2(px - frame) * cell;         // the pixel's square: the top's place is of it
    vec2 hi2 = lo2 + vec2(cell);
    vec2 box_lo = lo2;                          // the column's: drawn in on the sides facing a drop of the base
    vec2 box_hi = hi2;
    float ta = 0.0;
    float tb = 1e30;
    float tx;
    float ty;
    float tz;
    // The pixel's whole square first (the cheap miss); a ray that comes into it reads the base round the pixel for the inset and
    // is cut to the column's own.
    for (int pass = 0; pass < 2; ++pass)
    {
        ta = 0.0;
        tb = 1e30;
        if (!snowVolSlab(o.x, d.x, box_lo.x, box_hi.x, true, ta, tb, tx) ||
            !snowVolSlab(o.y, d.y, box_lo.y, box_hi.y, true, ta, tb, ty) ||
            !snowVolSlab(o.z, d.z, low, high, false, ta, tb, tz) ||
            tb <= ta)
        {
            return false;
        }
        if (pass == 1)
        {
            break;
        }
        vec4 in_by = snowVolInset(px);
        if (in_by == vec4(0.0))
        {
            break;
        }
        box_lo += vec2(in_by.x, in_by.z);
        box_hi -= vec2(in_by.y, in_by.w);
    }
    // How the ray comes in: through the side in x or y (or both at a corner: from the diagonal neighbour), over the top,
    // or from under the bottom.
    bool side_x = tx >= ta && tx > -1e29 && tx >= ty && tx >= tz;
    bool side_y = ty >= ta && ty > -1e29 && ty >= tx && ty >= tz;
    bool from_below = !side_x && !side_y && tz >= ta && d.z > 0.0;
    bool from_start = ta <= 0.0;                  // the ray's own start: no entry
    float t0 = ta;
    vec3 p0 = o + d * t0;
    vec2 f0 = snowVolPlace(px, frame, p0.xy, cell);
    float below0 = p0.z - snowVolTop(c, f0);
    bool inside = false;
    if (below0 <= 0.0)
    {
        // In the column at the start of its range: the entry's point is a hit unless it came up from under, or from a
        // neighbour that holds the point already (or the ray begins here).
        bool counted = !from_below && !from_start;
        if (counted && (side_x || side_y))
        {
            ivec2 from = px;
            if (side_x)
            {
                from.x += d.x > 0.0 ? -1 : 1;
            }
            if (side_y)
            {
                from.y += d.y > 0.0 ? -1 : 1;
            }
            counted = !snowVolContains(from, frame, p0, cell);
        }
        if (counted)
        {
            t_hit = t0;
            if (side_x && !side_y)
            {
                n = vec3(d.x > 0.0 ? -1.0 : 1.0, 0.0, 0.0);
            }
            else if (side_y && !side_x)
            {
                n = vec3(0.0, d.y > 0.0 ? -1.0 : 1.0, 0.0);
            }
            else if (side_x && side_y)
            {
                n = normalize(vec3(d.x > 0.0 ? -1.0 : 1.0, d.y > 0.0 ? -1.0 : 1.0, 0.0));
            }
            else
            {
                n = normalize(vec3(-snowVolSlope(c, f0, cell), 1.0));
            }
            return true;
        }
        inside = true;
    }
    // The two triangles' break: where the ray's place crosses the diagonal (f.x = f.y).
    float tc = tb;
    float dd = d.x - d.y;
    if (abs(dd) > 1e-9)
    {
        tc = ((o.y - lo2.y) - (o.x - lo2.x)) / dd;
    }
    for (int s = 0; s < 2; ++s)
    {
        float t1 = s == 0 ? (tc > t0 && tc < tb ? tc : tb) : tb;
        if (s == 1 && t1 <= t0)
        {
            break;
        }
        vec3 p1 = o + d * t1;
        vec3 pm = o + d * (0.5 * (t0 + t1));
        vec2 fm = snowVolPlace(px, frame, pm.xy, cell);
        bool upper = fm.x >= fm.y;      // the triangle this stretch lies in
        vec2 g0 = snowVolPlace(px, frame, o.xy + d.xy * t0, cell);
        vec2 g1 = snowVolPlace(px, frame, p1.xy, cell);
        float a0 = upper ? c.x + (c.y - c.x) * g0.x + (c.w - c.y) * g0.y : c.x + (c.w - c.z) * g0.x + (c.z - c.x) * g0.y;
        float a1 = upper ? c.x + (c.y - c.x) * g1.x + (c.w - c.y) * g1.y : c.x + (c.w - c.z) * g1.x + (c.z - c.x) * g1.y;
        float b0 = (o.z + d.z * t0) - a0;
        float b1 = p1.z - a1;
        if (inside)
        {
            inside = b1 <= 0.0;
        }
        else if (b1 <= 0.0)
        {
            // Comes down through the top inside this stretch (b0 > 0: the ray was over it).
            float t = t0 + (t1 - t0) * b0 / (b0 - b1);
            t_hit = t;
            n = normalize(vec3(-(upper ? vec2(c.y - c.x, c.w - c.y) : vec2(c.w - c.z, c.z - c.x)) / cell, 1.0));
            return true;
        }
        t0 = t1;
    }
    return false;
}

// The first entry over the n by n pixels from `first` (the frame is `first`): the ray walks the pixels' grid (a 2-D DDA) from where
// it comes into the tile's square and stops at the first pixel it enters a column of: the pixels come in the order of the ray's
// t, and a column's entry is not before its pixel's, so that is the nearest. At most 2n - 1 pixels.
bool snowVolTileHit(ivec2 first, int n, vec3 o, vec3 d, float cell, out float t_hit, out vec3 normal)
{
    t_hit = 1e30;
    normal = vec3(0.0, 0.0, 1.0);
    float extent = float(n) * cell;
    float ta = 0.0;
    float tb = 1e30;
    float tx;
    float ty;
    if (!snowVolSlab(o.x, d.x, 0.0, extent, false, ta, tb, tx) || !snowVolSlab(o.y, d.y, 0.0, extent, false, ta, tb, ty) || tb < ta)
    {
        return false;
    }
    vec2 start = (o + d * ta).xy;
    ivec2 at = clamp(ivec2(floor(start / cell)), ivec2(0), ivec2(n - 1));
    ivec2 step = ivec2(d.x > 0.0 ? 1 : -1, d.y > 0.0 ? 1 : -1);
    float next_x = float(at.x + (d.x > 0.0 ? 1 : 0)) * cell;
    float next_y = float(at.y + (d.y > 0.0 ? 1 : 0)) * cell;
    float max_x = abs(d.x) < 1e-9 ? 1e30 : (next_x - o.x) / d.x;
    float max_y = abs(d.y) < 1e-9 ? 1e30 : (next_y - o.y) / d.y;
    float delta_x = abs(d.x) < 1e-9 ? 1e30 : cell / abs(d.x);
    float delta_y = abs(d.y) < 1e-9 ? 1e30 : cell / abs(d.y);
    for (int s = 0; s < 2 * n - 1; ++s)
    {
        float t;
        vec3 nn;
        if (snowVolPixelHit(first + at, first, o, d, cell, t, nn))
        {
            t_hit = t;
            normal = nn;
            return true;
        }
        if (max_x < max_y)
        {
            at.x += step.x;
            max_x += delta_x;
        }
        else
        {
            at.y += step.y;
            max_y += delta_y;
        }
        if (any(lessThan(at, ivec2(0))) || any(greaterThanEqual(at, ivec2(n))))
        {
            break;
        }
    }
    return false;
}
)GLSL";

// The constants the volume and the ray stages use.
const char* const LLVKSnowRay::VOLUME_CONSTS_GLSL = R"GLSL(
const float VOL_NO_TOP = -1.0e4;        // a pixel with no column: its corners' z
const float VOL_NO_LOW = 1.0e4;         // and its bottom (above every corner: no room in it)
const float VOL_LOW_MARGIN = 0.01;      // the column's bottom under its lowest corner and the land (m)
const float VOL_BOX_TOP_PAD = 0.001;    // the box's top over the highest corner (m): the surface is inside what is rasterized
const float VOL_EDGE_INSET = 0.5;       // a side facing a drop of the base is drawn in by this much of a pixel (research/433)
)GLSL";

namespace
{
    // ------------------------------------------------------------------
    // The ray pass: a box for each tile of each ring (5 faces, 30 vertices, no vertex buffer: gl_VertexIndex says which).
    // Both stages share the mesh's block (u) and read the ring atlas and the land.

    const char* const RAY_VERTEX_HEAD = R"GLSL(#version 450
layout(set = 0, binding = 1) uniform sampler2D atlas;
layout(set = 0, binding = 2) uniform sampler2D base_map;
#define SNOW_BASE_BOX u.base_box

layout(location = 0) out vec3 ray_pos;                 // the box face's agent position
layout(location = 1) flat out ivec2 ray_tile;          // the box's first pixel (ring 0's cell, from ring 0's origin)
layout(location = 2) flat out int ray_side;            // the box's side in pixels
layout(location = 3) flat out int ray_ring;            // the ring the box is of
layout(location = 4) flat out vec2 ray_z;              // the box's bottom and top (agent z)
layout(location = 5) flat out int ray_face;            // the face: 0 the top, 1 -y, 2 +x, 3 +y, 4 -x
)GLSL";

    // The boxes: ring 0's, then ring 1's, then ring 2's (the rings the rays draw: u.ray.y), each ring in boxes of
    // max(tile >> r, 1) of its cells a side (tile: u.ray.x), so that a box is max(tile, 2^r) pixels across. The box: the cells'
    // xy, z from under the lowest base of its own pixels to over the highest base and the most snow any corner of the box holds.
    // A box with none of its pixels in its ring, with no base, or with no corner holding the least snow is nowhere. The snow's
    // pass has no culling, so both the near and the far faces are rasterized. The far faces of an eye outside the box in x or y (its sides
    // it is not on the outer side of) are left out here; those of an eye in the box's x and y (the top and the sides under or beside it
    // in z) are dropped by the fragment stage (rayFarFace). Wound counter-clockwise from outside, as the mesh's top face.
    const char* const RAY_VERTEX_BODY = R"GLSL(
const int BOX_VERTICES = 30;

void main()
{
    int tile = int(u.ray.x + 0.5);
    int rings = int(u.ray.y + 0.5);
    int box = gl_VertexIndex / BOX_VERTICES;
    int in_box = gl_VertexIndex - box * BOX_VERTICES;
    int face = in_box / 6;
    int corner = in_box - face * 6;
    int r = 0;
    int m = tile;
    int across = (RING_CELLS[0] + m - 1) / m;
    while (r < 2 && box >= across * across)
    {
        box -= across * across;
        ++r;
        m = max(tile >> r, 1);
        across = (RING_CELLS[r] + m - 1) / m;
    }
    ray_pos = vec3(0.0);
    ray_tile = ivec2(0);
    ray_side = 1;
    ray_ring = r;
    ray_z = vec2(0.0);
    ray_face = face;
    if (r >= rings || box >= across * across)
    {
        gl_Position = NOWHERE;
        return;
    }
    ivec2 first = ivec2(box % across, box / across) * m;      // ring r's cell
    int side = m << r;
    ivec2 q0 = ringOffset(r) + first * (1 << r);
    ray_tile = q0;
    ray_side = side;
    float cell = u.ring[0].z;
    float min_height = SNOW_MESH_MIN_SHARE * u.ring[r].z;
    vec2 lo = vertexAt(r, first);
    vec2 hi = vertexAt(r, first + ivec2(m));
    // An eye outside the box in x or y sees only the sides it is on the outer side of (the others are the far faces: this stage
    // leaves them out, rayFarFace keeps them), so the vertices of the others are nowhere before any work: the faces are 1 (-y), 2 (+x),
    // 3 (+y), 4 (-x). An eye inside the box's x and y keeps every face here: the fragment stage decides.
    vec3 eye_at = -(transpose(mat3(u.view)) * u.view[3].xyz);
    if (face > 0 && (eye_at.x < lo.x || eye_at.x > hi.x || eye_at.y < lo.y || eye_at.y > hi.y))
    {
        bool toward = face == 1 ? eye_at.y < lo.y : (face == 2 ? eye_at.x > hi.x : (face == 3 ? eye_at.y > hi.y : eye_at.x < lo.x));
        if (!toward)
        {
            gl_Position = NOWHERE;
            return;
        }
    }
    bool drawn = false;
    float z_low = 1.0e9;
    float z_high = -1.0e9;
    float most = 0.0;
    for (int j = 0; j < side; ++j)
    {
        for (int i = 0; i < side; ++i)
        {
            ivec2 q = q0 + ivec2(i, j);
            if (volRing(q) != r)
            {
                continue;
            }
            float base = snowBaseTexelAt(u.ring[0].xy + (vec2(q) + 0.5) * cell);
            if (base < SNOW_NO_TERRAIN_BELOW)
            {
                continue;
            }
            drawn = true;
            z_low = min(z_low, base);
            z_high = max(z_high, base);
        }
    }
    for (int j = 0; j <= m && drawn; ++j)
    {
        for (int i = 0; i <= m; ++i)
        {
            most = max(most, snowRingVertex(atlas, r, min(first + ivec2(i, j), ivec2(RING_CELLS[r]))));
        }
    }
    if (!drawn || most < min_height)
    {
        gl_Position = NOWHERE;
        return;
    }
    z_high += most;
    z_low -= VOL_LOW_MARGIN;
    z_high += VOL_BOX_TOP_PAD;
    ray_z = vec2(z_low, z_high);
    vec2 q = vec2(CORNERS[corner]);     // along the face's right and up (0 to 1)
    vec3 p;
    if (face == 0)
    {
        p = vec3(mix(lo, hi, q), z_high);               // the top
    }
    else if (face == 1)
    {
        p = vec3(mix(lo.x, hi.x, q.x), lo.y, mix(z_low, z_high, q.y));      // -y
    }
    else if (face == 2)
    {
        p = vec3(hi.x, mix(lo.y, hi.y, q.x), mix(z_low, z_high, q.y));      // +x
    }
    else if (face == 3)
    {
        p = vec3(mix(hi.x, lo.x, q.x), hi.y, mix(z_low, z_high, q.y));      // +y
    }
    else
    {
        p = vec3(lo.x, mix(hi.y, lo.y, q.x), mix(z_low, z_high, q.y));      // -x
    }
    ray_pos = p;
    gl_Position = u.view_proj * vec4(p, 1.0);
}
)GLSL";

    // The fragment stage's inputs (after `#define SNOW_RAY` and the mesh's head, which then declares the varyings as plain
    // globals the ray's main sets) and what it reads.
    const char* const RAY_FRAGMENT_HEAD = R"GLSL(
layout(location = 0) in vec3 ray_pos;
layout(location = 1) flat in ivec2 ray_tile;
layout(location = 2) flat in int ray_side;
layout(location = 3) flat in int ray_ring;
layout(location = 4) flat in vec2 ray_z;
layout(location = 5) flat in int ray_face;
layout(depth_greater) out float gl_FragDepth;
layout(set = 0, binding = 1) uniform sampler2D atlas;
layout(set = 0, binding = 2) uniform sampler2D base_map;
#define SNOW_BASE_BOX u.base_box
)GLSL";

    // What the ray's stages take from the mesh's vertex stage (the rest of it is the mesh's rules for the cells and the
    // skirts: the rays have none): the ring's cells, a quad's corners, a ring's vertex's place, a vertex nowhere.
    const char* const RAY_LIBRARY = R"GLSL(
const int RING_CELLS[3] = int[3](170, 170, 139);    // LLRHI::SNOW_RING_CELLS
const vec4 NOWHERE = vec4(2.0, 2.0, 2.0, 1.0);
const ivec2 CORNERS[6] = ivec2[6](ivec2(0, 0), ivec2(1, 0), ivec2(1, 1), ivec2(0, 0), ivec2(1, 1), ivec2(0, 1));

vec2 vertexAt(int r, ivec2 v)
{
    return u.ring[r].xy + vec2(v) * u.ring[r].z;
}

// Ring r's lattice in the pixels' (ring 0's cells'): where its origin lies, a whole number of them (the rings' origins are
// whole cells of the finer ring apart), and the pixels in a cell of it.
ivec2 ringOffset(int r)
{
    return ivec2(round((u.ring[r].xy - u.ring[0].xy) / u.ring[0].z));
}

// Whether ring r's cell c lies inside its inner box (ring 2: all). Ring r's own cells are these, but the finer ring's (the mesh's
// cellDrawn leaves those out of ring r): volRing asks the finest ring first, so that is how a pixel is the finer ring's.
bool ringCellOwn(int r, ivec2 c)
{
    ivec4 own = r < 2 ? snowInnerBox(u.ring, r) : ivec4(0, 0, RING_CELLS[2], RING_CELLS[2]);
    return !(any(lessThan(c, own.xy)) || any(greaterThan(c + 1, own.zw)));
}

// The cell of ring r that holds pixel q.
ivec2 pixelCell(int r, ivec2 q)
{
    return ivec2(floor(vec2(q - ringOffset(r)) / float(1 << r)));
}

// The ring pixel q (ring 0's cell, from ring 0's origin) is of: the finest whose own cells hold it; -1 for none.
int volRing(ivec2 q)
{
    for (int r = 0; r < 3; ++r)
    {
        if (ringCellOwn(r, pixelCell(r, q)))
        {
            return r;
        }
    }
    return -1;
}
)GLSL";

    // The pixels as columns (research/430 sections 2.3 and 10, 429 section 3.1): the pixel is the base's texel (ring 0's cell),
    // its base the texel's, its snow the mean of the heights at the four corners of the cell of its own ring that holds it, of
    // those on the same step of the base (a corner past a step, a face of a roof or a box, is the other level's: unknown or
    // inside what stands on the base: none), flat over the pixel, so the snow stands as full over the last pixel of a roof as
    // anywhere in every ring: no rule of cells and vertices that fall. A pixel with less than the least height of its ring's
    // cell (the mesh's SNOW_MESH_MIN_SHARE) has no column. Both stages have it (the vertex stage's box, the fragment stage's
    // corners).
    const char* const RAY_COLUMN = R"GLSL(
// Whether pixel q, of ring r, has a column: its base and its top over it.
bool volColumnIn(int r, ivec2 q, out float base, out float top)
{
    base = SNOW_NO_TERRAIN;
    top = SNOW_NO_TERRAIN;
    float cell = u.ring[0].z;
    float centre = snowBaseTexelAt(u.ring[0].xy + (vec2(q) + 0.5) * cell);
    if (centre < SNOW_NO_TERRAIN_BELOW)
    {
        return false;
    }
    ivec2 c = pixelCell(r, q);
    float sum = 0.0;
    float count = 0.0;
    for (int k = 0; k < 4; ++k)
    {
        ivec2 v = c + ivec2(k & 1, k >> 1);
        float h = snowRingVertex(atlas, r, v);
        if (h >= 0.0 && abs(snowBaseAt(vertexAt(r, v)) - centre) <= SNOW_BASE_STEP_BLEND)
        {
            sum += h;
            count += 1.0;
        }
    }
    if (count == 0.0 || sum < count * SNOW_MESH_MIN_SHARE * u.ring[r].z)
    {
        return false;
    }
    base = centre;
    top = centre + sum / count;
    return true;
}

// Whether pixel q (of whichever ring holds it) has a column.
bool volColumn(ivec2 q, out float base, out float top)
{
    int r = volRing(q);
    if (r < 0)
    {
        base = SNOW_NO_TERRAIN;
        top = SNOW_NO_TERRAIN;
        return false;
    }
    return volColumnIn(r, q, base, top);
}

// The top's normal over pixel q (its base and top as volColumn gave): the slope of the tops of the neighbours on the same
// step (of any ring), a neighbour without one counting as this one (a half slope at an edge).
vec3 volNormal(ivec2 q, float base, float top)
{
    float cell = u.ring[0].z;
    float t[4];
    for (int e = 0; e < 4; ++e)
    {
        ivec2 d = ivec2(e < 2 ? (e == 0 ? -1 : 1) : 0, e >= 2 ? (e == 2 ? -1 : 1) : 0);
        float nb;
        float nt;
        t[e] = volColumn(q + d, nb, nt) && abs(nb - base) <= SNOW_BASE_STEP_BLEND ? nt : top;
    }
    return normalize(vec3(-(t[1] - t[0]) / (2.0 * cell), -(t[3] - t[2]) / (2.0 * cell), 1.0));
}

// The normal a hit at `agent` gets whose face the volume gave the normal n (up over a top, horizontal on a side): over a top and over
// a riser between two columns of the same step (a terrace of the snow's own height: not a wall) the slope of the neighbouring tops;
// a side of a step of the base (a roof's rim) keeps its own.
vec3 volShadeNormal(vec3 agent, vec3 n)
{
    float cell = u.ring[0].z;
    bool wall = n.z < 0.999;
    ivec2 px = ivec2(floor((agent.xy - n.xy * 1.0e-3 - u.ring[0].xy) / cell));
    float base;
    float top;
    if (!volColumn(px, base, top))
    {
        return n;
    }
    bool terrace = !wall;
    if (wall)
    {
        ivec2 outside = px + ivec2(n.x > 0.1 ? 1 : (n.x < -0.1 ? -1 : 0), n.y > 0.1 ? 1 : (n.y < -0.1 ? -1 : 0));
        float other_base;
        float other_top;
        terrace = volColumn(outside, other_base, other_top) && abs(other_base - base) <= SNOW_BASE_STEP_BLEND;
    }
    return terrace ? volNormal(px, base, top) : n;
}
)GLSL";

    // The volume's two inputs for VOLUME_GLSL: the corners all a column's top (flat), its bottom under its base. Comes
    // before VOLUME_GLSL.
    const char* const RAY_FRAGMENT_VOLUME = R"GLSL(
// Whether the fragment on face `face` of the box (0 the top, 1 -y, 2 +x, 3 +y, 4 -x; the box's corners lo and hi) is of a far face: one the
// ray has come into the box through another of already. From where the eye is, with nothing interpolated (a fragment's own position is
// rounded by its magnitude: at 3000 m high a millimetre is not told). An eye in the box: none is (all are far, the ray starts inside:
// all are kept). The top is far for an eye under it. A side is far for an eye whose x and y are inside the box's: for an eye
// outside them the vertex stage has already left out the sides it is not on the outer side of.
bool rayFarFace(vec3 eye, vec3 lo, vec3 hi, int face)
{
    if (all(greaterThan(eye, lo)) && all(lessThan(eye, hi)))
    {
        return false;
    }
    if (face == 0)
    {
        return eye.z < hi.z;
    }
    return eye.x > lo.x && eye.x < hi.x && eye.y > lo.y && eye.y < hi.y;
}

int vol_ring = -1;      // the ring of the box being drawn (its pixels are its hits; a neighbour of another ring has none here)

vec4 snowVolCorners(ivec2 px)
{
    float base;
    float top;
    if (vol_ring >= 0 && volRing(px) != vol_ring)
    {
        return vec4(VOL_NO_TOP);
    }
    return volColumn(px, base, top) ? vec4(top) : vec4(VOL_NO_TOP);
}

float snowVolLow(ivec2 px, vec4 c)
{
    if (c.x <= VOL_NO_TOP)
    {
        return VOL_NO_LOW;
    }
    return snowBaseTexelAt(vertexAt(0, px) + vec2(0.5 * u.ring[0].z)) - VOL_LOW_MARGIN;
}

// How far in from its pixel the column's side facing the neighbour q is drawn: half a pixel where q's base is none, or more than a
// step (SNOW_BASE_STEP_BLEND) under this one's and q's snow does not reach up to this column's bottom (a lower neighbour whose
// snow is thicker than the step leaves no drop to draw in over); nothing otherwise (a step up is a wall's foot, a smaller one a
// slope). The base's edge lies somewhere in a texel of it (it is rasterized at the texel's centre): half a pixel in puts the
// column's side within half a pixel of the edge on either side, never past it (research/433).
float volInsetToward(float own, ivec2 q)
{
    float there = snowBaseTexelAt(u.ring[0].xy + (vec2(q) + 0.5) * u.ring[0].z);
    if (there < SNOW_NO_TERRAIN_BELOW)
    {
        return VOL_EDGE_INSET * u.ring[0].z;
    }
    if (there >= own - SNOW_BASE_STEP_BLEND)
    {
        return 0.0;
    }
    float nb;
    float nt;
    bool snow = volColumn(q, nb, nt);       // of any ring: the neighbour's own box draws it, so the drop is filled whichever ring it is
    return (!snow || nt < own - VOL_LOW_MARGIN) ? VOL_EDGE_INSET * u.ring[0].z : 0.0;
}

vec4 snowVolInset(ivec2 px)
{
    float own = snowBaseTexelAt(u.ring[0].xy + (vec2(px) + 0.5) * u.ring[0].z);
    if (own < SNOW_NO_TERRAIN_BELOW)
    {
        return vec4(0.0);
    }
    return vec4(volInsetToward(own, px + ivec2(-1, 0)), volInsetToward(own, px + ivec2(1, 0)),
                volInsetToward(own, px + ivec2(0, -1)), volInsetToward(own, px + ivec2(0, 1)));
}
)GLSL";

    // The ray's main: the ray from the eye through the box's face point, the volume's first entry over the box's pixels, then
    // the mesh's fragment body (renamed snowMeshMain) lights the hit as it lights a mesh pixel. A far face and a miss are dropped
    // before the body runs (it takes no screen derivative here). Two paths of the volume's are gone with the far faces, both limited
    // to a thin band and accepted (research/430 section 10.7): a ray that comes up into a box of more than one pixel through its open
    // bottom (under the base), and a box cut by the near plane (the camera close over the snow: the snow behind the cut is missing).
    const char* const RAY_FRAGMENT_MAIN = R"GLSL(
void main()
{
    vol_ring = ray_ring;
    vec3 eye_at = -(transpose(mat3(u.view)) * u.view[3].xyz);           // the eye, agent
    vec3 dir = normalize(ray_pos - eye_at);
    float cell = u.ring[0].z;
    vec3 frame = vec3(u.ring[0].xy + vec2(ray_tile) * cell, 0.0);       // the box's lower corner (z: agent's)
    vec3 box_lo = vec3(frame.xy, ray_z.x);
    vec3 box_hi = vec3(frame.xy + vec2(float(ray_side) * cell), ray_z.y);
    // The box's far faces are not drawn: the ray through a fragment of one has come into the box through a near face already, whose
    // fragment does the work (an eye in the box has only far faces, and they are all kept).
    if (rayFarFace(eye_at, box_lo, box_hi, ray_face))
    {
        discard;
    }
    float t;
    vec3 n;
    if (!snowVolTileHit(ray_tile, ray_side, eye_at - frame, dir, cell, t, n))
    {
        discard;        // (the mesh's body below takes no derivative here: a dropped fragment costs the others nothing)
    }
    vec3 agent = eye_at + dir * t;
    vec4 clip = u.view_proj * vec4(agent, 1.0);
    // Never nearer than the box's own face (depth_greater: the early depth test is on, whose rejection of the face's depth holds for the hit).
    gl_FragDepth = max(clip.z / clip.w * 0.5 + 0.5, gl_FragCoord.z);
    vary_eye = (u.view * vec4(agent, 1.0)).xyz;
    vary_world = agent.xy + u.params.xy;
    vary_normal = volShadeNormal(agent, n);
    vary_height = agent.z - snowBaseAt(agent.xy);
    ray_inside = false;
    snowMeshMain();
}
)GLSL";

    constexpr U32 MAX_TILE = 4;
    constexpr U32 BOX_VERTICES = 30;
    static_assert(LLRHI::SNOW_RING_CELLS[0] == 170 && LLRHI::SNOW_RING_CELLS[1] == 170 && LLRHI::SNOW_RING_CELLS[2] == 139 &&
                  LLRHI::SNOW_RINGS == 3, "RAY_LIBRARY's RING_CELLS is the rings' cells");

    // The boxes of the first `rings` rings, in the order RAY_VERTEX_BODY decodes them: ring r in boxes of max(tile >> r, 1)
    // of its cells a side.
    U32 boxCount(U32 tile_size, U32 rings)
    {
        U32 total = 0;
        for (U32 r = 0; r < rings && r < LLRHI::SNOW_RINGS; ++r)
        {
            const U32 per_box = std::max(tile_size >> r, 1u);
            const U32 across = (LLRHI::SNOW_RING_CELLS[r] + per_box - 1) / per_box;
            total += across * across;
        }
        return total;
    }

    class RayPass
    {
    public:
        bool usable(const LLVKMirror::Target& target, bool setting)
        {
            return LLVKSnowRay::tile(setting) > 0 && ready() && pipeline(target) != VK_NULL_HANDLE;
        }
        bool prepare(const LLVKMirror::Target& target, const void* block, size_t block_size, LLVKTracker::GLName atlas,
                     LLVKTracker::GLName terrain);
        bool record(VkCommandBuffer cmd, U32 tile_size, U32 rings);
        bool bake() { return ready(); }

    private:
        bool ready();
        VkPipeline pipeline(const LLVKMirror::Target& target);

        bool mTried = false;
        bool mReady = false;
        bool mLogged = false;
        VkPipeline mPendingPipeline = VK_NULL_HANDLE;       // prepare()'s, record()'s
        VkDescriptorSet mPendingSet = VK_NULL_HANDLE;
        U32 mPendingWidth = 0;
        U32 mPendingHeight = 0;
        VkShaderModule mVertex = VK_NULL_HANDLE;
        VkShaderModule mFragment[LLVKSnowMesh::MAX_COLORS - LLVKSnowMesh::MIN_COLORS + 1] = {};
        VkDescriptorSetLayout mSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout mLayout = VK_NULL_HANDLE;
        std::map<LLVKSnowMesh::Key, VkPipeline> mPipelines;     // null where making it failed (not retried)
    };

    RayPass sRay;

    bool RayPass::ready()
    {
        if (mTried)
        {
            return mReady;
        }
        mTried = true;
        // What the mesh's vertex stage has before its main: the top, the base and the cell/vertex functions.
        const std::string library = std::string(LLVKSnow::TOP_GLSL) + LLVKSnow::baseGlsl() + RAY_LIBRARY + RAY_COLUMN;
        const std::string vertex = std::string(RAY_VERTEX_HEAD) + LLVKSnow::MESH_BLOCK_GLSL + LLVKSnowRay::VOLUME_CONSTS_GLSL + library + RAY_VERTEX_BODY;
        LLVKShader::Program vertex_program;
        if (!LLVKShader::build({ { LLVKShader::Stage::Vertex, vertex } }, vertex_program))
        {
            LL_WARNS("VKSnow") << "The snow ray's vertex shader failed: " << vertex_program.log << LL_ENDL;
            return false;
        }
        mVertex = vertex_program.modules[0];
        for (U32 colors = LLVKSnowMesh::MIN_COLORS; colors <= LLVKSnowMesh::MAX_COLORS; ++colors)
        {
            const std::string fragment = std::string("#version 450\n#define COLOR_COUNT ") + std::to_string(colors) + "\n#define SNOW_RAY\n" +
                                         LLVKSnow::MESH_BLOCK_GLSL + LLVKSnow::MESH_FRAGMENT_HEAD_GLSL + RAY_FRAGMENT_HEAD + LLVKSnowRay::VOLUME_CONSTS_GLSL + library +
                                         LLVKWetLook::SNOW_NOISE_GLSL + LLVKWetLook::SNOW_LOOK_GLSL + RAY_FRAGMENT_VOLUME +
                                         LLVKSnowRay::VOLUME_GLSL + "\n#define main snowMeshMain\n" + LLVKSnow::MESH_FRAGMENT_BODY_GLSL +
                                         "\n#undef main\n" + RAY_FRAGMENT_MAIN;
            LLVKShader::Program fragment_program;
            if (!LLVKShader::build({ { LLVKShader::Stage::Fragment, fragment } }, fragment_program))
            {
                LL_WARNS("VKSnow") << "The snow ray's fragment shader (" << colors << " attachments) failed: " << fragment_program.log << LL_ENDL;
                return false;
            }
            mFragment[colors - LLVKSnowMesh::MIN_COLORS] = fragment_program.modules[0];
        }
        // The block at its shifted binding (LLVKShader::build) and the atlas and land, both stages.
        const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutBinding bindings[3] = {};
        bindings[0] = { LLVKShader::UNIFORM_BLOCK_BINDING_SHIFT, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, both, nullptr };
        bindings[1] = { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, both, nullptr };
        bindings[2] = { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, both, nullptr };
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

    VkPipeline RayPass::pipeline(const LLVKMirror::Target& target)
    {
        const LLVKSnowMesh::Key key = LLVKSnowMesh::Key::of(target);
        auto it = mPipelines.find(key);
        if (it != mPipelines.end())
        {
            return it->second;
        }
        const VkPipelineVertexInputStateCreateInfo vertex = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };   // none
        VkPipeline result = LLVKSnowMesh::makePipeline(key, target.color_count, mVertex, mFragment[target.color_count - LLVKSnowMesh::MIN_COLORS],
                                                       mLayout, vertex, "ray");
        mPipelines[key] = result;
        return result;
    }

    bool RayPass::prepare(const LLVKMirror::Target& target, const void* block, size_t block_size, LLVKTracker::GLName atlas,
                          LLVKTracker::GLName terrain)
    {
        mPendingPipeline = VK_NULL_HANDLE;
        mPendingSet = VK_NULL_HANDLE;
        if (!atlas || !terrain || !ready())
        {
            return false;
        }
        VkPipeline pipeline = this->pipeline(target);
        if (!pipeline)
        {
            return false;
        }
        VkDescriptorImageInfo images[2];
        const LLVKTracker::GLName names[2] = { atlas, terrain };
        for (U32 i = 0; i < 2; ++i)
        {
            const LLVKTracker::Sampled sampled = LLVKTracker::sampledTexture(names[i]);
            images[i] = { sampled.sampler, sampled.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        }
        VkDescriptorSet set = LLVKSnowMesh::uniformSet(mSetLayout, block, block_size, images, 2);
        if (!set)
        {
            return false;
        }
        mPendingPipeline = pipeline;
        mPendingSet = set;
        mPendingWidth = target.width;
        mPendingHeight = target.height;
        return true;
    }

    bool RayPass::record(VkCommandBuffer cmd, U32 tile_size, U32 rings)
    {
        const VkPipeline pipeline = mPendingPipeline;
        VkDescriptorSet set = mPendingSet;
        mPendingPipeline = VK_NULL_HANDLE;
        mPendingSet = VK_NULL_HANDLE;
        if (!pipeline || !set || tile_size < 1 || tile_size > MAX_TILE || rings < 1 || rings > LLRHI::SNOW_RINGS)
        {
            return false;
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mLayout, 0, 1, &set, 0, nullptr);
        const U32 boxes = boxCount(tile_size, rings);
        vkCmdDraw(cmd, boxes * BOX_VERTICES, 1, 0, 0);
        if (!mLogged)
        {
            mLogged = true;
            LL_INFOS("VKSnow") << "Snow: the first " << rings << " ring(s) by rays in boxes of " << tile_size << "x" << tile_size
                               << " pixels or one cell of the ring, whichever is larger (" << boxes << " boxes) on " << mPendingWidth << "x"
                               << mPendingHeight << LL_ENDL;
        }
        return true;
    }
}

U32 LLVKSnowRay::tile(bool setting)
{
    static const int forced = []()
    {
        const char* env = std::getenv("LLRHI_SNOW_RAY");
        if (!env || !*env)
        {
            return -1;      // not set: the setting decides
        }
        if (env[1] == '\0' && env[0] >= '0' && env[0] <= (char)('0' + MAX_TILE))
        {
            return env[0] - '0';
        }
        LL_WARNS("VKSnow") << "LLRHI_SNOW_RAY=" << env << " is not a whole number from 0 to " << MAX_TILE
                           << ": not used, the setting PlusSnowVolume decides" << LL_ENDL;
        return -1;
    }();
    return forced >= 0 ? (U32)forced : (setting ? 1 : 0);
}

U32 LLVKSnowRay::rings()
{
    static const U32 value = []()
    {
        U64 n = LLRHI::SNOW_RINGS;
        LLRHI::envNumber("LLRHI_SNOW_RAY_RINGS", 1, LLRHI::SNOW_RINGS, n);
        return (U32)n;
    }();
    return value;
}

bool LLVKSnowRay::usable(const LLVKMirror::Target& target, bool setting)
{
    return sRay.usable(target, setting);
}

bool LLVKSnowRay::prepare(const LLVKMirror::Target& target, const void* block, size_t block_size, LLVKTracker::GLName atlas,
                          LLVKTracker::GLName terrain)
{
    return sRay.prepare(target, block, block_size, atlas, terrain);
}

bool LLVKSnowRay::record(VkCommandBuffer cmd, U32 tile_size, U32 rings)
{
    return sRay.record(cmd, tile_size, rings);
}

bool LLVKSnowRay::bake()
{
    return sRay.bake();
}
