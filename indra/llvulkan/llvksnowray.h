/**
 * @file llvksnowray.h
 * @brief The snow rings as a volume of pixel columns drawn by a ray inside boxes (research/430, stage 1 of research/429:
 *        the snow's shape defined by "is the point in the snow", not by a mesh; on by default, the mesh drawn where it is off).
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

#ifndef LL_LLVKSNOWRAY_H
#define LL_LLVKSNOWRAY_H

#include "llvkmirror.h"
#include "llvktracker.h"

namespace LLVKSnowRay
{
    // The volume's definition (research/430 section 2), apart from how it is drawn: GLSL functions of a column's four
    // corner heights (snowVolTop) and of a ray through the columns (snowVolPixelHit for one pixel, snowVolTileHit for the
    // n by n of a box). The including shader defines, in front of it, VOLUME_CONSTS_GLSL, `vec4 snowVolCorners(ivec2 pixel)`,
    // `float snowVolLow(ivec2 pixel, vec4 corners)` and `vec4 snowVolInset(ivec2 pixel)` (how far in from the pixel's square the
    // column's sides are drawn: -x, +x, -y, +y, in metres; 0 on a side that faces another column or a slope, half a pixel on one
    // that faces a drop of the base which the neighbour's snow does not fill: research/433). The selftest runs these functions on the CPU
    // (tools/selftest/checks/snowray_check.py).
    extern const char* const VOLUME_GLSL;
    // The constants it uses (VOL_*), in front of it.
    extern const char* const VOLUME_CONSTS_GLSL;

    // The side of the boxes the rings are drawn in by rays (research/430 section 10): 0 (the mesh draws them), or 1 to 4. The
    // environment variable LLRHI_SNOW_RAY (read once, 0 to 4) overrides `setting` (PlusSnowVolume): 0 is the mesh (to tell
    // the two apart), 1 to 4 the rays in boxes of that side; unset, `setting` decides: 1 where it is on (the default), 0 where it is
    // not. A ring r is drawn in boxes of max(tile >> r, 1) of its cells a side (max(tile, 2^r) pixels). The mesh's uniform block
    // carries it in ray.x.
    U32 tile(bool setting);

    // How many of the rings (the finest first) the rays draw (1 to 3; LLRHI_SNOW_RAY_RINGS, read once, lowers it: for tests
    // and measuring). The mesh's uniform block carries it in ray.y; the mesh leaves out those rings' cells and their seams'
    // skirts.
    U32 rings();

    // Whether the rings are drawn by rays into `target`: tile(setting) is not 0 and the shaders, the layouts and the pipeline
    // for the target's formats could be made (a first call makes them). The mesh leaves a ring out only when this is true
    // (a ring with neither is never what a failure leaves).
    bool usable(const LLVKMirror::Target& target, bool setting);

    // The two halves of drawing the rings by rays into the mesh's pass. prepare: the pipeline and the descriptor set (a copy of
    // `block`, the mesh's uniform block, LLVKSnow::MESH_BLOCK_GLSL, `block_size` bytes, with ray.x = the tile and ray.y = the rings;
    // `atlas` and `terrain`: the textures the mesh's pass reads, already readable): false where they could not be had (then the mesh
    // draws every ring: it is asked first, before it leaves any out). record: binds them and draws the first `rings` rings after the
    // mesh (the same scope, no barrier or new target); false when nothing was drawn. The cull, depth and stencil states are the
    // mesh's, none set here (the box's far faces are dropped by the vertex stage and the fragment stage).
    bool prepare(const LLVKMirror::Target& target, const void* block, size_t block_size, LLVKTracker::GLName atlas,
                 LLVKTracker::GLName terrain);
    bool record(VkCommandBuffer cmd, U32 tile_size, U32 rings);

    // research/159 3.1 (--bake-shaders): the shaders made ahead of their first use.
    bool bake();
}

#endif // LL_LLVKSNOWRAY_H
