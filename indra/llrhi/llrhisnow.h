/**
 * @file llrhisnow.h
 * @brief Snow with a real height (research/403, stage 1): what the viewer
 *        hands the backend. Fullscreen passes that make the snow's height
 *        field, and the snow's mesh drawn from it into the G-buffer.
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

#ifndef LL_LLRHISNOW_H
#define LL_LLRHISNOW_H

#include "stdtypes.h"

#include <cmath>

// Research/403 sections 4.2 to 4.4. The viewer (plus/snow) keeps the render
// targets and says when each pass runs; each pass below is one fullscreen
// pass drawn into the framebuffer the viewer has bound (every texture is a
// GL name; the bound target is never one of the textures it samples).
//
// The maps are boxes, SNOW_MAP_SPAN metres square, seen from straight above
// (orthographic: the depth maps plus/rain draws through the shadow caster
// path). A SnowBox says where one is, in agent coordinates; a texel (i, j) of
// its SNOW_MAP_RESOLUTION square covers x = centre.x + ((i + 0.5) /
// SNOW_MAP_RESOLUTION * 2 - 1) * half, y alike (GL's rows: j up, as
// texelFetch reads them). A depth texel d holds the surface at agent z =
// top - (d * to_ndc[0] + to_ndc[1] + 1) / 2 * range (LLVKFullscreen::
// depthToNDC); 1 (a cleared texel) holds none.
//
// The chain, each run when the maps change (not every frame):
//   Cover:    the rain map against the snow map -> the cover memory (R8, the
//             rain map's box): where something stood over the snow map's
//             surface this time and the time before ("static cover": trees,
//             glass roofs).
//   Base:     the snow map and the terrain -> the base T (R32F, the snow map's
//             box): the height the snow lies on. With PlusSnowOnObjects the top
//             of what is wide enough to carry it (the land, a roof, a floor):
//             the map's surface closed (gaps up to 2 texels, 0.19 m, filled)
//             then opened (what is up to 4 texels, 0.375 m, wide is taken off:
//             posts, rails, thin walls; from 5 texels, 0.47 m, it stays), then
//             the corners and ends of what stays that the opening's square cut
//             are given back (RESTORE; what is low and narrow over a flat floor,
//             a kerb or a stone, stays off; on a pitched roof or a steep slope
//             it may carry snow), never under the terrain (research/403 section 4.3, stage 2). Without it
//             the land alone as it is (no closing or opening). The previous and
//             the current T cross-fade into the T everything after reads (Base
//             bake and mix).
//   Seed:     the snow map, the base T and the cover memory -> each texel's
//             kind: one where the snow ends at the angle of repose (the static
//             cover, water, slopes too steep, a step down of the land alone
//             (with PlusSnowOnObjects a top's edge carries snow to it, research/431),
//             no surface or land: "hard"), one where something stands on or over the land (a wall,
//             a roof, a rock: snow lies against it, "soft"), or the land that
//             carries snow -> RGBA16F: xy the texel's own coordinates when
//             hard, zw when land (-1: not one).
//   Flood:    jump flooding, one pass per step (16, 8, 4, 2, 1 texels), of
//             both pairs at once.
//   Distance: the flood's result -> x the distance to the nearest hard texel
//             (with PlusSnowOnObjects, not one at the top of a face toward this
//             texel: its neighbour toward this texel more than
//             SNOW_BASE_STEP_LIMIT under it on the base T, however high this
//             texel lies; the top edge of a wall, a box, a rock is where the
//             snow up there ends, the snow at its foot lies up to it at its full
//             height, research/403 section 13. The land alone: every one),
//             y to the nearest land texel in a soft texel (0 on the land and in
//             a hard texel), in metres (RG16F, at most SNOW_DISTANCE_FAR).
//   Bake:     the field now (two fields, "previous" and "current", cross-fading
//             over time) -> one field in the current box.
// and every frame:
//   Ring:     the three rings' heights (SNOW_RING_* below), less the avatars' dents -> the ring atlas.
//   Mesh:     the rings' cells over the land, into the main view's G-buffer (SnowMeshPass), after the sky's depth clear, as the first opaque thing.
// SnowView draws a texture into a corner of the screen to look at.
namespace LLRHI
{
    // The maps.
    constexpr U32 SNOW_MAP_RESOLUTION = 1024;
    constexpr F32 SNOW_MAP_SPAN = 96.f;                                         // m
    constexpr F32 SNOW_TEXEL = SNOW_MAP_SPAN / (F32)SNOW_MAP_RESOLUTION;        // m: 9.4 cm
    // The terrain's heights, one every metre over the map's box (a point (i, j) is at the box's corner plus
    // (i, j) metres; the box is whole metres across and its centre lies on whole metres).
    constexpr U32 SNOW_TERRAIN_POINTS = 97;
    // What the terrain texture, and the base T, hold where there is no land (no base).
    constexpr F32 SNOW_NO_TERRAIN = -10000.f;
    // The base T with PlusSnowOnObjects (research/403 section 4.3; the land alone is not closed or opened): the snow
    // map's surface closed with a square of this radius in texels (a
    // gap up to twice that, 2 texels = 0.19 m, is filled; 3 texels stay), then opened with SNOW_BASE_OPEN_RADIUS
    // (what is up to twice that, 4 texels = 0.375 m, wide, a post, a rail, a thin wall, is taken off; from 5 texels,
    // 0.47 m, a roof, a floor, a block stays), and then the corners and ends of what stays are given back (SNOW_BASE_RESTORE_REACH).
    // A step this high (m) between neighbouring texels of the base is an edge (a drop; the seeds' hard texels with the land
    // alone: with PlusSnowOnObjects a top's edge carries snow to it, research/431), and a hard
    // texel this far over its neighbour toward another texel is a face's top, not an edge that texel's snow ends at,
    // however high that texel lies (the distance field, with PlusSnowOnObjects).
    constexpr F32 SNOW_BASE_STEP_LIMIT = 0.25f;
    constexpr S32 SNOW_BASE_CLOSE_RADIUS = 1;
    constexpr S32 SNOW_BASE_OPEN_RADIUS = 2;
    // What the opening took off is given back where an intact texel (the opened T there is the closed one; for a surface over the
    // land by more than SNOW_BASE_STEP_LIMIT also under it by what the opening shifts a pitched surface, up to 2 * OPEN_RADIUS
    // texels of its gradient) within this many texels (a square's reach), not more than SNOW_BASE_STEP_LIMIT from the closed T's
    // height here, has the surface go on from it as a plane: the closed T round it (3 by 3) lies on a plane (within
    // SNOW_BASE_RESTORE_PLANE), and that plane carried to this texel is at the closed T here (within SNOW_BASE_RESTORE_LEVEL). The
    // opening's square, of side 2 * OPEN_RADIUS + 1, cuts a roof's corner not along its axes, and a pitched roof's eave, by up to
    // OPEN_RADIUS texels each way (0.19 m: research/433), and its ridge (the planes of its two slopes carried to it). On a flat
    // surface what stands over it (a kerb, a stone, a rail, a log, a gutter on a floor: the plane carried to it is under it by its
    // height) stays off, and so does a post by a wall (the wall's plane is far from the post's top). On a pitched roof or a steep
    // slope it may not: a thin board on a pitched roof, a thing over the land by more than a step on a slope (the shift allowance),
    // and a low thing on a slope from about 30 degrees (the opening's own bumps) get snow, at most their height (accepted: it looks
    // natural). What is lower than the plane by up to the level is given back with it.
    constexpr S32 SNOW_BASE_RESTORE_REACH = 2;
    constexpr F32 SNOW_BASE_RESTORE_LEVEL = 0.04f;
    constexpr F32 SNOW_BASE_RESTORE_PLANE = 0.02f;
    // The distance field's largest value (m); a texel without a seed in reach holds it. Over 1 m / tan(35 deg).
    constexpr F32 SNOW_DISTANCE_FAR = 3.f;
    // The shadow caster path's depth range under the box's top (m).
    constexpr F32 SNOW_MAP_RANGE = 200.f;
    // The rain map's cover test: a surface over the snow map's by this much (m) covers it.
    constexpr F32 SNOW_COVER_BIAS = 0.3f;
    // The jump flooding's steps, in texels.
    constexpr U32 SNOW_FLOOD_STEPS[5] = { 16, 8, 4, 2, 1 };
    // A distance field cross-fades from its previous to its current over this many seconds: where the snow
    // goes down (a nearer seed), SNOW_FADE_DOWN, where it comes up, SNOW_FADE_UP.
    constexpr F32 SNOW_FADE_DOWN = 0.5f;
    constexpr F32 SNOW_FADE_UP = 1.f;

    // The rings around the camera: ring r has cells of SNOW_TEXEL * 2^r metres, SNOW_RING_CELLS[r] of them across
    // (SNOW_RING_CELLS[r] + 1 vertices), centred on the camera; the atlas is SNOW_ATLAS_WIDTH wide with the rings'
    // vertices stacked in rows from SNOW_RING_ROW[r]. A vertex holds the snow's height in metres (R16F), 0 where
    // there is none, SNOW_HEIGHT_UNKNOWN where the maps do not reach it, and at or under SNOW_HEIGHT_INSIDE where it
    // lies inside what stands on the land (a wall): SNOW_HEIGHT_INSIDE minus how far (m) the mesh puts it under the
    // land, so that the snow's face beside it goes into the ground at the wall's face (no snow past the wall's
    // thickness, nor taken for buried by the wet look: below 0 is no top).
    constexpr U32 SNOW_RINGS = 3;
    constexpr U32 SNOW_RING_CELLS[SNOW_RINGS] = { 170, 170, 139 };
    constexpr U32 SNOW_RING_ROW[SNOW_RINGS] = { 0, 171, 342 };
    constexpr U32 SNOW_ATLAS_WIDTH = 171;
    constexpr U32 SNOW_ATLAS_HEIGHT = 482;
    constexpr F32 SNOW_HEIGHT_UNKNOWN = -1.f;
    constexpr F32 SNOW_HEIGHT_INSIDE = -2.f;
    // The rings fade into the paint between these horizontal distances from the camera (m).
    constexpr F32 SNOW_FADE_NEAR = 20.f;
    constexpr F32 SNOW_FADE_FAR = 26.f;

    // Where a map is (agent coordinates).
    struct SnowBox
    {
        F32 centre[2] = {};         // m: its centre's x, y
        F32 top = 0.f;              // m: z of its top
        F32 half = 0.f;             // m: half its span
    };

    // The rain map against the snow map. rain_depth and snow_depth are depth textures; previous is the last cover
    // memory (0: none: nothing was covered before). The target: the cover memory, R8, in the rain map's box.
    struct SnowCoverPass
    {
        U32 rain_depth = 0;
        U32 snow_depth = 0;
        U32 previous = 0;
        SnowBox rain;
        SnowBox snow;
        S32 previous_shift[2] = {}; // texels: this texel's place in the previous memory is this + previous_shift
    };

    // The base T, one pass of its chain (SnowBaseOp). The target: R32F, the snow map's size, each texel the agent z
    // of the base at its centre (a region's z is the agent's: the agent frame lies on a region's origin),
    // SNOW_NO_TERRAIN where there is none. `snow`, the snow map's box, is the target's.
    //   PREP:  snow_depth (the snow map) and terrain (R32F SNOW_TERRAIN_POINTS square, z in metres, the land mesh's
    //          triangles) -> the higher of the map's surface and the land; the land where the map holds none; none
    //          where there is no land. Without `objects` (PlusSnowOnObjects off) the land alone: T is the land as
    //          it is (the chain runs no MORPH then), and the snow lies on no roof or floor (research/429 section 5.4, M2).
    //   MORPH: `a` (the last pass's) -> the lowest (erosion) or highest (dilation, `maximum`) of the 2 radius + 1
    //          texels along `dir` ((1, 0) or (0, 1): a square is two of these).
    //   RESTORE: `a` the opened T and `b` the closed one it was made from (the last pass; snow_depth and terrain bound,
    //          not under the terrain) -> the opened T, and where it took something off (b over a) that has an intact texel
    //          within SNOW_BASE_RESTORE_REACH texels (not more than SNOW_BASE_STEP_LIMIT from it in height) round which the closed
    //          T is a plane (SNOW_BASE_RESTORE_PLANE) that carried here is at the closed T here (SNOW_BASE_RESTORE_LEVEL), the
    //          closed one back: the corners and ends of a roof the square of the opening cut (research/433), not what stands
    //          low and narrow over the floor or a slope (a kerb, a stone, a rail, a log: the plane is under it by its height).
    //   BAKE:  `a`, the T the last frame showed (in the box previous_shift texels off this one's), and `b`, this
    //          chain's T -> the shown T as it stood, in this box (`b` where `a` does not reach or holds none).
    //   MIX:   `a` the baked one, `b` this chain's -> the shown T `seconds` after the chain: the baked one fading
    //          into `b` over SNOW_FADE_UP seconds where it rises, SNOW_FADE_DOWN where it falls (`b` where either
    //          holds none).
    enum SnowBaseOp : U32
    {
        SNOW_BASE_PREP = 0,
        SNOW_BASE_MORPH = 1,
        SNOW_BASE_BAKE = 2,
        SNOW_BASE_MIX = 3,
        SNOW_BASE_RESTORE = 4,
        SNOW_BASE_OPS
    };

    struct SnowBasePass
    {
        SnowBaseOp op = SNOW_BASE_PREP;
        U32 snow_depth = 0;         // PREP, RESTORE
        U32 terrain = 0;            // likewise
        bool objects = false;       // PREP: the snow map's surface taken in (what stands on the land), else the land alone
        U32 a = 0;                  // MORPH, BAKE, MIX, RESTORE
        U32 b = 0;                  // BAKE, MIX, RESTORE
        SnowBox snow;
        S32 dir[2] = {};            // MORPH
        S32 radius = 0;             // MORPH: texels
        bool maximum = false;       // MORPH: dilation, else erosion
        S32 previous_shift[2] = {}; // BAKE
        F32 seconds = 0.f;          // MIX
    };

    // The seeds. snow_depth: the snow map; base: the base T (SnowBasePass's target: each texel the agent z the snow
    // lies on, SNOW_NO_TERRAIN where there is none); cover: the cover memory (0: none). The target: RGBA16F, the snow
    // map's size.
    struct SnowSeedPass
    {
        U32 snow_depth = 0;
        U32 base = 0;
        U32 cover = 0;
        SnowBox snow;               // also the base's box
        SnowBox rain;               // the cover memory's
        F32 water_height = -1.0e6f; // agent z of the water; nothing at or under it carries snow (very low: no water)
        bool objects = false;       // the base T takes in what stands on the land (PlusSnowOnObjects): its steps are no slope;
                                    // else T is the land alone, whose slope is the plain one
    };

    struct SnowFloodPass
    {
        U32 source = 0;             // the seeds, or the last pass's
        U32 step = 1;               // texels
    };

    // base: the base T of the same chain (with objects, a hard texel at the top of a face toward a texel, its
    // neighbour toward that texel more than SNOW_BASE_STEP_LIMIT under it, is no edge that texel's snow ends at,
    // however high the texel lies; with the land alone, every one is).
    struct SnowDistancePass
    {
        U32 seeds = 0;
        U32 base = 0;
        F32 water_height = -1.0e6f; // as SnowSeedPass's: a hard texel that is water ends snow however far under the texel it lies
        bool objects = false;       // as SnowSeedPass's
    };

    // The cross-fade baked: one field in the current box from the previous (0: none) and the current. The target:
    // RG16F, the current field's size.
    struct SnowBakePass
    {
        U32 previous = 0;
        U32 current = 0;
        S32 previous_shift[2] = {}; // as SnowCoverPass
        F32 seconds = 0.f;          // since the current field was made
    };

    // The rings' vertices. The target: the atlas (R16F, SNOW_ATLAS_WIDTH x SNOW_ATLAS_HEIGHT). The height of a vertex
    // at agent (x, y) is shape x cover x height x how flat the land lies x the distance from the camera's fade, at
    // most tan(35 deg) times the distance to the nearest hard texel, brought down by the dents (with the terrain):
    // the snow lies at its full height up to what stands on the land (a drift against the wall), and a vertex further
    // than 0.06 m from the nearest land texel's centre inside it (about 1.3 cm past the land texel's edge, where its
    // face is taken to be) is SNOW_HEIGHT_INSIDE's. The hard texels (the water, the static cover, slopes too steep)
    // are never inside: the snow by them ends at the angle of repose. A ring's vertices on the sides of its inner box
    // and outside it (LLVKSnow::TOP_GLSL's snowInnerBox) take the coarser ring's heights, blended in over the band
    // inside.
    // Section 4.6: a dent, the size of a foot (or a leg of an avatar sitting on the ground, or the pelvis of one on
    // a chair). The snow's top comes down to floor_z within radius of the segment from a to b (heel to toe, hip to
    // toe; a point where they are the same) and goes back to where it was over the next SNOW_DENT_EDGE_CELL_SHARE of
    // the ring's cell (3.3, 6.6 and 13.1 cm; it never rises: a floor over the top leaves it): a foot's print has
    // nearly upright sides, as steep as the ring's lattice can draw them (the mesh joins a
    // vertex in the dent to one out of it over a cell: 9.4, 18.8 or 37.5 cm), and the edge only keeps a vertex from
    // jumping between the floor and the top as the foot moves past it. A ring whose cells are coarser than the dent
    // widens it to SNOW_DENT_CELL_SHARE of a cell, so that a vertex still falls in it wherever the foot is (a disc of
    // more than 0.71 of a cell holds a vertex; legs are not buried further off). At most SNOW_DENT_AVATARS avatars,
    // the nearest, with at most SNOW_DENTS_PER_AVATAR dents each (two feet, two legs).
    constexpr U32 SNOW_DENT_AVATARS = 16;
    constexpr U32 SNOW_DENTS_PER_AVATAR = 2;
    constexpr U32 SNOW_DENTS = SNOW_DENT_AVATARS * SNOW_DENTS_PER_AVATAR;
    constexpr F32 SNOW_DENT_EDGE_CELL_SHARE = 0.35f;
    constexpr F32 SNOW_DENT_CELL_SHARE = 0.75f;
    struct SnowDent
    {
        F32 a[2] = {};              // m: agent x, y of the segment's one end
        F32 b[2] = {};              // m: and of its other
        F32 floor_z = 0.f;          // m: agent z
        F32 radius = 0.f;           // m
    };
    // Whether all of a dent's numbers are numbers (the ring pass leaves one that is not out).
    inline bool snowDentFinite(const SnowDent& d)
    {
        return std::isfinite(d.a[0]) && std::isfinite(d.a[1]) && std::isfinite(d.b[0]) && std::isfinite(d.b[1]) &&
               std::isfinite(d.floor_z) && std::isfinite(d.radius);
    }

    // Research/424 stage 1: the footprints that stay (plus/snow/snowtrail), each a SnowDent whose floor_z is the
    // floor with the pass's trail_fill taken off: the floor now is floor_z + trail_fill (the snow that falls into
    // a print raises it; it is under the top and gone when the floor reaches it). Only for the rings whose cell is
    // at most SNOW_TRAIL_CELL_MAX (not the 37.5 cm ring: a print would be a blob there). At most SNOW_TRAIL_MAX.
    constexpr U32 SNOW_TRAIL_MAX = 96;
    constexpr F32 SNOW_TRAIL_CELL_MAX = 0.2f;

    struct SnowRingPass
    {
        U32 current = 0;            // the distance fields (RG16F)
        U32 previous = 0;           // 0: none
        SnowBox current_box;
        SnowBox previous_box;
        S32 previous_shift[2] = {};
        F32 seconds = 0.f;          // since the current field was made (the cross-fade)
        struct Ring
        {
            F32 origin[2] = {};     // m: agent x, y of the ring's vertex (0, 0)
            F32 cell = 0.f;         // m
        } rings[SNOW_RINGS];
        F32 camera[2] = {};         // m: agent x, y
        F32 world_offset[2] = {};   // m: agent -> world xy for the noise, wrapped at 4096
        F32 height = 0.f;           // m: PlusSnowHeight
        F32 cover = 0.f;            // 0..1: the snow's cover
        // The base under the rings (the shown T, SnowBasePass's target, in base_box) for the dents, which are heights
        // over it, and for how flat it lies. 0: none (then no dents are made).
        U32 base = 0;
        SnowBox base_box;
        bool objects = false;       // the shown T takes in what stands on the land (as SnowSeedPass's: how flat it lies)
        SnowDent dents[SNOW_DENTS];
        U32 dent_count = 0;
        SnowDent trail[SNOW_TRAIL_MAX];     // the footprints that stay, agent coordinates (with the base, as the dents)
        U32 trail_count = 0;
        F32 trail_fill = 0.f;       // m: what has filled the prints since each was made, added to its floor_z
        // After the pass these are moved to the layout a later pass samples them in (the snow's mesh reads
        // them inside the G-buffer's pass, where no layout change can be recorded). 0: none.
        U32 readable[2] = {};       // the atlas (the target), the base
    };

    // Section 4.5: the snow's mesh in the main view's G-buffer. Bit STENCIL_SNOW of the main view's stencil
    // (beside llrhiskinsss.h's 0x01..0x08) is left set where the nearest opaque surface is the snow's mesh:
    // the mesh (drawn after the sky's depth clear, LLDrawPoolWLSky::endDeferredPass, before the other opaque
    // pools) writes it, and every later draw of the G-buffer pass that passes the depth test writes its own
    // mark (without it) over it (plus/skinsss keeps the bit in the bits every draw writes while it marks).
    constexpr U32 STENCIL_SNOW = 0x10;
    // A ring's least height: this share of the ring's cell size (2.3, 4.7 and 9.4 cm). A vertex with at least that
    // much snow is the top (no z-fighting with the ground over a wide thin layer); one with less goes into the ground
    // in proportion, from the least height over the land to as far under it at none, so that where the snow thins
    // out (by the water, on a slope, at a patch's edge, a dent's floor) its face meets the ground with no step of
    // the least height's thickness. A cell carries mesh where one of its corners is over the land (holds more than
    // half the least height). The least height also lets a ring in: a ring holds no snow while PlusSnowHeight x the
    // cover is at most its least height, and comes in from the ground (a smoothstep on its heights) up to 1.5 times
    // it, so that a low height leaves out the coarser rings rather than a thin layer coming and going in patches.
    // SNOW_MESH_EDGE_SINK: how far under the land at least a vertex inside what stands on the land goes; SNOW_MESH_INSIDE_SINK_CAP:
    // how far under the base at most, with SnowMeshPass::objects (under a floor or a roof a deeper one would show as a wedge
    // under its edge); with the land alone, no cap (a cap would let the snow by a thin wall through it onto the floor inside).
    constexpr F32 SNOW_MESH_MIN_SHARE = 0.25f;
    constexpr F32 SNOW_MESH_EDGE_SINK = 0.02f;
    constexpr F32 SNOW_MESH_INSIDE_SINK_CAP = 0.15f;

    // Where the snow's top is this frame: the base (the shown T) plus the ring atlas's heights. The mesh is
    // drawn from it, and the wet look takes a pixel under it for snow (the camera in the snow). atlas 0: none.
    struct SnowTop
    {
        U32 atlas = 0;              // R16F, SnowRingPass's target
        U32 base = 0;               // R32F, the snow map's size: the shown T
        SnowBox base_box;
        SnowRingPass::Ring rings[SNOW_RINGS];
    };

    // A run of one land patch's triangles (LLDrawPoolTerrain's face: the indices of a patch in its vertex buffer, as
    // the shadow's packets name them), for the far shell. The vertex buffer holds positions and normals as
    // LLVector4 arrays (offsets in bytes); `model` is the region's render matrix (column-major 4x4, local -> agent),
    // valid for the call.
    constexpr U32 SNOW_SHELL_MAX_PACKETS = 2048;
    struct SnowShellPacket
    {
        U32 vertex_buffer = 0;      // GL buffer names
        U32 index_buffer = 0;
        U32 index_type = 0;         // GL_UNSIGNED_SHORT / GL_UNSIGNED_INT
        U32 first_index = 0;
        U32 index_count = 0;
        U32 position_offset = 0;
        U32 normal_offset = 0;
        U32 vertex_count = 0;       // what the buffers hold
        U32 index_total = 0;
        const F32* model = nullptr;
        F32 water = SNOW_NO_TERRAIN;    // the patch's region's water height (m, the patch's own z)
    };

    // The mesh pass, recorded into the bound G-buffer (3 to 5 colour attachments: base colour, ORM, normal,
    // the emissive one, the motion vectors) with its depth and stencil. The depth test, the stencil test and
    // its reference, the cull mode and the viewport are the GL state's (llvknative's packets take them alike):
    // the viewer sets LEQUAL with depth writes, no culling and the mark STENCIL_SNOW before it calls.
    // Matrices: GL's, column-major.
    struct SnowMeshPass
    {
        SnowTop top;
        F32 view[16] = {};          // agent -> eye
        F32 view_proj[16] = {};     // agent -> clip (the frame's projection, its jitter too)
        F32 world_offset[2] = {};   // m: agent -> world xy for the noise (SnowRingPass's)
        bool objects = false;       // the shown T takes in what stands on the land (PlusSnowOnObjects): the sink inside it capped
        bool volume = false;        // PlusSnowVolume (on by default; the viewer sets it): the rings are drawn as columns by rays (research/430), not as the mesh's cells
        // The far shell (research/421), drawn after the mesh in the same pass: the land's patches as the main view
        // draws them, with the snow's height added where the shell stands (shell_near to shell_far m from the camera).
        // shell_count 0: none.
        const SnowShellPacket* shell = nullptr;
        U32 shell_count = 0;
        F32 shell_near = 0.f;       // m (horizontal, from the camera): the shell comes in beyond this
        F32 shell_far = 0.f;        // m: ... and is gone by this
        F32 height = 0.f;           // m: the snow's greatest height
        F32 cover = 0.f;            // 0..1
        F32 camera[2] = {};         // agent x, y
    };

    // A texture of the snow's chain drawn over a corner of the screen (premultiplied over the picture): to look at.
    enum SnowViewKind : U32
    {
        SNOW_VIEW_MAP = 0,          // a depth map: height under the box's top, as a ramp
        SNOW_VIEW_SEEDS = 1,        // the flood's result, RGBA16F: a hard texel white, the land black (grey with a hard one in reach),
                                    // a soft one (what stands on the land) blue
        SNOW_VIEW_DISTANCE = 2,     // the distance field, RG16F: to the nearest hard texel
        SNOW_VIEW_COVER = 3,        // the cover memory, R8
        SNOW_VIEW_ATLAS = 4,        // the ring atlas
        SNOW_VIEW_BASE = 5,         // the base T (R32F, global z): a band every `scale` m, magenta where it holds none
        SNOW_VIEW_LAND_DISTANCE = 6, // the distance field, RG16F: to the nearest land (0 on it and the hard texels, rising into what stands on the land)
        SNOW_VIEW_COUNT
    };

    struct SnowViewPass
    {
        U32 texture = 0;
        SnowViewKind kind = SNOW_VIEW_MAP;
        U32 corner_size = 0;        // px: the square's side
        F32 scale = 1.f;            // the value that is full colour (m)
    };

    // LLRHI_SNOW_HEIGHT: the snow's height in metres, 0 to 1 (a larger value is 1); -1 while it is not set; 0 turns
    // the snow's passes off (they are not installed). Stage 1: the only thing that switches the snow on.
    extern F32 sSnowHeightEnv;
    // The variable was set to something that is not a number: it was not read (plus/snow logs it once).
    extern bool sSnowHeightEnvRefused;

    // Set by the Vulkan backend (unless LLRHI_SNOW_HEIGHT=0). Each records its pass into the bound draw
    // framebuffer; false when it could not (nothing recorded).
    extern bool (*sSnowCover)(const SnowCoverPass& pass);
    extern bool (*sSnowBase)(const SnowBasePass& pass);
    extern bool (*sSnowSeed)(const SnowSeedPass& pass);
    extern bool (*sSnowFlood)(const SnowFloodPass& pass);
    extern bool (*sSnowDistance)(const SnowDistancePass& pass);
    extern bool (*sSnowBake)(const SnowBakePass& pass);
    extern bool (*sSnowRing)(const SnowRingPass& pass);
    extern bool (*sSnowView)(const SnowViewPass& pass);
    // Into the bound G-buffer (SnowMeshPass); false when nothing was recorded.
    extern bool (*sSnowMesh)(const SnowMeshPass& pass);
}

#endif // LL_LLRHISNOW_H
