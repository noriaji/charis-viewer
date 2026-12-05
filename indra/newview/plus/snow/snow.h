/**
 * @file snow.h
 * @brief Snow with a real height (research/403), stage 1: the height field
 *        the snow's mesh will be drawn from.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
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

#ifndef PLUS_SNOW_H
#define PLUS_SNOW_H

#include "llrhisnow.h"

class LLCamera;
class LLDrawable;
class LLQuaternion;
class LLSpatialBridge;
class LLSpatialGroup;
class LLVector3;

// Stage 1 of research/403: the snow's height field, kept up to date around the camera, and the snow's
// mesh drawn from it in the main view's G-buffer pass (after the sky's depth clear). It runs while PlusSnowHeight is above 0
// (LLRHI_SNOW_HEIGHT=<metres, 0..1> overrides it; 0 turns it off), while snow lies (plus/wetlook's cover
// above 0), and where the passes the wet look and the rain need are there (Vulkan; LLRHI_WET_LOOK,
// LLRHI_RAIN and LLRHI_SKIN_SSS not 0). The mesh needs this frame's skin mark (plus/skinsss: its stencil).
// LLRHI_SNOW_VIEW=1..7 draws one of the chain's textures over the screen's corner, to look at: 1 the
// snow's map, 2 the seeds' kinds (hard white, land black or grey with a hard one in reach, soft blue), 3 the
// distance to the nearest hard texel, 4 the cover memory, 5 the ring atlas (inside what stands on the land blue,
// unknown magenta), 6 the base T's heights (the land, a roof, a floor), 7 the distance to the nearest land (0 on it and
// on the hard texels).
// Main thread.
namespace plus::snow
{
    // The <plus> hook in display() (llviewerdisplay.cpp) after plus::rain::renderOverhead: keeps the
    // state (research/403 section 9), draws the snow's map and runs the chain when they are due, and
    // the rings' pass. Returns at once while it is off, and in a frame of a snapshot's or a reflection
    // probe's. camera: the main view's.
    void update(LLCamera& camera);

    // The <plus> hook in display() after the finished picture is on the screen (before the HUD):
    // LLRHI_SNOW_VIEW. One test while it is not set.
    void renderView();

    // What the snow's mesh draws from this frame. valid: draw it (the state is running or preparing, both maps
    // are the ones the field was made from, the base is there for the same box, they hold the rings' range). The textures are GL names, to be sampled in
    // the draw pass; the rings' layout is llrhisnow.h's.
    struct MeshInputs
    {
        bool valid = false;
        // This frame's ring pass left the atlas and the terrain in the layout the mesh
        // samples them in (it does while the backend has the mesh's pass, LLRHI::sSnowMesh). The mesh draws
        // only when both valid and readable are true.
        bool readable = false;
        U32 atlas = 0;              // R16F: the rings' vertex heights (m; 0 none, SNOW_HEIGHT_UNKNOWN, at or under
                                    // SNOW_HEIGHT_INSIDE inside what stands on the land: no top)
        U32 base = 0;               // R32F: the base T, the heights the snow lies on, over the box below
        LLRHI::SnowBox base_box;    // agent coordinates; the base's corner is centre - half
        F32 ring_origin[LLRHI::SNOW_RINGS][2] = {};     // agent x, y of each ring's vertex (0, 0)
        F32 ring_cell[LLRHI::SNOW_RINGS] = {};          // m
        F32 height = 0.f;           // m: the greatest height (the environment's)
        F32 cover = 0.f;            // 0..1
    };
    MeshInputs meshInputs();

    // The <plus> hooks in LLPipeline::renderGeomDeferred()'s pool loop: before the first pool after the sky pool
    // (LLDrawPoolWLSky::endDeferredPass clears the depth, so earlier the mesh would lose its depth), or after
    // the loop when there is none. The snow's mesh into the main view's G-buffer (research/403 section 4.5), as the first opaque thing, with
    // the depth test (LEQUAL, written), both sides, the mark LLRHI::STENCIL_SNOW. Only for the main view's
    // pass (not a probe face, a mirror, the water's reflection, an impostor, a shadow or the HUD), not in the
    // wireframe view nor with the land's render type off, while the inputs hold (meshInputs: also through the
    // settling) and the pass marks. Two tests while the snow is off.
    // research/421: `inputs` (null: taken here) are what shellWanted found. With the land's patches as the main view draws them (shell, shell_count: from the hook in
    // pipeline.cpp, which gathers them only when shellWanted), the mesh's pass also draws the far shell: the land raised by
    // the snow's height beyond the rings (about 80 m from the camera to the draw distance, at most 600 m).
    void renderMesh(const LLCamera& camera, const MeshInputs* inputs, const LLRHI::SnowShellPacket* shell, U32 shell_count);

    // Whether this call of the hook would draw the far shell (renderMesh's own tests and inputs, snow lying, the shell on:
    // LLRHI_SNOW_FAR=0 turns it off, which safe mode uses, and a draw distance past the shell's near edge), and where it
    // stands: near_m to far_m from the camera (horizontal); a patch further than cull_m (3D) holds no layer thick enough to
    // draw (every vertex of it is under the thinnest layer). On true `inputs` holds the mesh's inputs, which the hook then gives
    // renderMesh (it takes them itself when given none). Cheap while the snow is off.
    bool shellWanted(const LLCamera& camera, F32& near_m, F32& far_m, F32& cull_m, MeshInputs& inputs);

    // Whether the snow's mesh was drawn in this frame's G-buffer pass, and where its top was (for the wet
    // look: it leaves the mesh's pixels, STENCIL_SNOW, alone and takes what lies under the top for snow).
    bool drawnTop(LLRHI::SnowTop& top);

    // The <plus> hooks in LLPipeline where a group of drawables is about to be built (rebuildGeom, by any pass
    // but a probe face's and the snow's own map draw): a prim group with geometry to build (a prim's shape changed
    // or arrived) inside the snow's map counts one more, a static one's or one of a linkset's own spatial bridge as
    // countXform says (research/431). The snow's map is drawn again after one of these (research/403 section
    // 4.2, REBUILD_SECONDS apart at the least). One test while the snow is off.
    void countRebuild(LLSpatialGroup* group);

    // The <plus> hook in LLDrawable::updateXform where a drawable takes its transform, a root's or a child's: where
    // it moved, turned or was scaled (judge::partMoved, with a tolerance; an avatar sitting on a root, the grid of a
    // selection ask every frame without a change, and an avatar itself is no part), a change of its linkset's own
    // bridge (judge::rootBridge; not an attachment's, a HUD's or an animated object's) inside the snow's map: noted
    // for judge::Activity, and an ask for a redraw once an interval unless it is hidden as stepping, a part of it is
    // flexible or it was hidden as moving at the map's last draw and still moves (then not even noted: its root or
    // this part moves; judge::bridgeChangeAsks, research/431 sections 6 to 9): a still train that leaves, one that
    // stops, a lift moved by steps, a door, an edit. One test while the snow is off.
    void countXform(LLDrawable* drawable, const LLVector3& old_position, const LLVector3& new_position,
                    const LLQuaternion& old_rotation, const LLQuaternion& new_rotation, const LLVector3& old_scale,
                    const LLVector3& new_scale);

    // The <plus> hook in LLDrawable::markDead where a root with a spatial bridge goes (derez, kill): a linkset's own
    // bridge inside the snow's map asks once unless it was hidden at the map's last draw (judge::bridgeKillAsks;
    // the bridge's group leaves the region's bridge partition, which countRebuild does not count; hidden as stepping
    // either: judge::bridgeKillAsks). One test while the snow is off.
    void countBridgeKill(LLSpatialBridge* bridge);
}

#endif // PLUS_SNOW_H
