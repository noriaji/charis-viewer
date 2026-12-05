/**
 * @file snowterrain.h
 * @brief Snow: the terrain's heights under the snow map's box (research/403
 *        section 4.2, stage 1's base surface).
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

#ifndef PLUS_SNOW_SNOWTERRAIN_H
#define PLUS_SNOW_SNOWTERRAIN_H

#include "plus/plus.h"

#include "llrendertarget.h"
#include "llrhisnow.h"
#include "v3dmath.h"

#include <vector>

// Main thread.
namespace plus::snow
{
    // The land's heights, one every metre over a box LLRHI::SNOW_MAP_SPAN metres square (97 points a side:
    // LLRHI::SNOW_TERRAIN_POINTS), global z, as an R32F texture the passes read texel by texel
    // (llrhisnow.h). The height between the points is the surface's own, the land mesh's two triangles to
    // a metre square (LLSurface::resolveHeightRegion): the passes interpolate it as that does. Where no
    // region has land, LLRHI::SNOW_NO_TERRAIN. Filled again when its box moves or the land in it changes
    // (the caller polls signature()).
    class Terrain
    {
    public:
        // Made on the first call; the box's centre (global x, y, whole metres: the snow map's box). False
        // when the target could not be made (a wait before the next try, plus::RetryWait).
        bool update(const LLVector3d& centre);

        // The land under the box now: changes when a patch of it arrives or is edited. Polled twice a
        // second at most (a lookup of the patches over the box).
        U32 signature(const LLVector3d& centre) const;

        // The land's LOD (the patches' render strides; 1 and 2 count as one) when the snow's map was drawn over
        // the box at `centre`: kept by noteLod at each draw, one value a point (every 8 m, fixed arrays). The
        // heights stay the same when it changes, but the land drawn into the map does not (a patch the main camera
        // has not looked at keeps the stride it was last seen with: a neighbouring region's patches seen from afar
        // a coarse one).
        void noteLod(const LLVector3d& centre);
        // Whether, among the patches that reach into the square of `reach` m around the camera (global), one that
        // was out of the main view when noteLod kept it (its stride an old one) is now drawn finer, or another region
        // holds a point: the land the map was drawn with was coarser than it is now where the rings read it. A patch
        // in view at the draw (its stride follows its distance) and one drawn coarser are not changes, nor is one
        // coming into or going out of reach.
        // Polled as signature() is. False before the first noteLod.
        bool lodChanged(const LLVector3d& camera, F32 reach) const;
        static constexpr U32 LOD_STEPS = (U32)(LLRHI::SNOW_MAP_SPAN / 8.f) + 1;   // points a side

        // False too when the target has been lost (a device loss): update() makes it again.
        bool valid() const { return mValid && mTarget.isComplete(); }
        // The target must be made and the wait after a failed try is not over.
        bool waiting() const { return !mTarget.isComplete() && !mRetry.due(); }
        U32 texture() const { return mTarget.getTexture(0); }
        // The box the texture holds (global x, y).
        const LLVector3d& centre() const { return mCentre; }

        // Frees the texture.
        void release();

    private:
        LLRenderTarget mTarget;
        bool mValid = false;
        LLVector3d mCentre;
        std::vector<F32> mHeights;      // reused: no allocation per fill
        // noteLod's: the box, and each point's region (its handle, 0: none), stride (0: no patch) and whether its
        // patch was out of the main view.
        LLVector3d mLodCentre;
        U64 mLodRegion[LOD_STEPS * LOD_STEPS] = {};
        U32 mLodStride[LOD_STEPS * LOD_STEPS] = {};
        bool mLodHidden[LOD_STEPS * LOD_STEPS] = {};
        bool mLodNoted = false;
        plus::RetryWait mRetry;
    };
}

#endif // PLUS_SNOW_SNOWTERRAIN_H
