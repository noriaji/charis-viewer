/**
 * @file overhead.h
 * @brief Rain: the overhead depth map around the camera (research/120
 *        section 8), and the snow's map of the static world (research/403).
 *        Used by plus/rain (the wet look asks rain.h) and plus/snow.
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

#ifndef PLUS_RAIN_OVERHEAD_H
#define PLUS_RAIN_OVERHEAD_H

#include "llrhirain.h"
#include "llrhisnow.h"
#include "v2math.h"
#include "v3dmath.h"

#include <glm/mat4x4.hpp>

#include <vector>

class LLCamera;
class LLDrawInfo;
class LLUUID;

// Main thread.
namespace plus::rain::overhead
{
    // Draws the map when it is due: none yet, the camera moved far enough
    // from where it was drawn, or it is a few seconds old. camera: the main
    // view's (agent coordinates).
    void update(LLCamera& camera);

    // Frees the map (nothing reads it).
    void release();

    // The map for a pass whose points to_agent takes to agent coordinates.
    // rain_slope: how far the rain moves sideways per metre it falls (world
    // x, y), for where slanted rain comes from. depth_texture 0: no map.
    LLRHI::RainOverhead lookup(const glm::mat4& to_agent, const LLVector2& rain_slope);

    // A map as plus/snow reads it (the box and the draws; the depth is the same convention as lookup's).
    struct View
    {
        bool valid = false;         // drawn, and its target is there
        U32 depth_texture = 0;
        LLVector3d top_centre;      // global: the box's centre x, y at its top z
        F64 camera_z = 0.0;         // global: the camera's height when it was drawn
        U32 generation = 0;         // counts the draws; 0 until the first
        U32 drawn_frame = U32_MAX;  // gFrameCount when it was drawn
        F64 drawn_at = 0.0;         // s (LLFrameTimer::getElapsedSeconds)
        U32 cull_count = 0;         // what the cull held in the box when it was drawn (groups, drawables, bridges)
        F32 draw_seconds = 0.f;     // CPU s the draw took
        U32 masks_pending = 0;      // the snow's: masked batches left out for a texture not analysed yet (research/431)
        U32 alpha_generation = 0;   // the snow's: LLImageGL::plusAlphaGeneration() just before it was drawn
        U32 mask_stalls = 0;        // the snow's: draws in a row that left as many waiting or more (judge::maskStalls)
    };

    // The rain's map as it is now (no map: valid false).
    View rainView();

    // Has the rain's map drawn at the next update (as if it were REFRESH_SECONDS old): plus/snow settling in
    // wants its cover memory to see two draws soon. A draw the map was to have anyway is not doubled.
    void requestRainRedraw();

    // Where a map's box is now, in agent coordinates (the agent frame moves between regions).
    LLRHI::SnowBox boxOf(const View& view);

    // The snow's map (research/403 section 4.2): the same box, the static opaque world only (no tree, alpha,
    // glass; nothing that moves; a masked surface only where its texture is wholly opaque, research/431). plus/snow
    // says when it is drawn; the main view's state is kept as the rain's draw keeps it. Main thread, not for
    // reflection probes and mirrors (gCubeSnapshot).
    namespace snow
    {
        // Draws it now (the target is made on the first), hiding the linksets `stepping` (their roots' ids:
        // judge::Activity, research/431 section 8) beside those that move now. False when it was not drawn.
        bool draw(LLCamera& camera, const std::vector<LLUUID>& stepping);

        // While it is drawn (the shadow casters' path, main thread): its masked batches go in only where
        // maskOpaque says so, as opaque; the others stay out.
        bool maskPass();

        // A masked batch of the map being drawn: true when every texture it reads is wholly opaque (no alpha under
        // 208 of 255 as the analysis found, or an alpha the renderer reads as one: 24-bit, one channel of luminance
        // or red) and its cutoff takes all of it (judge::maskVerdict, judge::textureAlpha). One with a texture whose
        // data has not come yet is counted (View::masks_pending) and stays out; one whose texture will never be
        // analysed for another reason (a failed fetch, an image its owner keeps from the analysis, a format it
        // cannot read) stays out uncounted.
        bool maskOpaque(const LLDrawInfo& info);

        // A map whose draw left masked batches out for textures not analysed then, not stalled (judge::maskStalls),
        // and an analysis since (of any texture): it may hold more now.
        bool masksWaiting(const View& view);

        // Whether the linkset of this root was hidden as moving now (judge::objectMoves) at the map's last draw
        // (plus/snow: a change of a linkset hidden that still moves asks for no redraw). Not those hidden as
        // stepping: plus/snow keeps those itself (judge::Activity).
        bool hiddenAtDraw(const LLUUID& root);

        // Frees it.
        void release();

        // As it is now.
        View view();
    }
}

#endif // PLUS_RAIN_OVERHEAD_H
