/**
 * @file snowfield.h
 * @brief Snow: the render targets of the height field's chain and the
 *        passes that fill them (research/403 sections 4.3 and 4.4).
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

#ifndef PLUS_SNOW_SNOWFIELD_H
#define PLUS_SNOW_SNOWFIELD_H

#include "plus/plus.h"
#include "rain/overhead.h"
#include "llrhisnow.h"
#include "snowterrain.h"

#include "llrendertarget.h"
#include "v3dmath.h"

// Main thread.
namespace plus::snow
{
    // What the ring pass needs of this frame.
    struct RingInput
    {
        LLVector3d camera;          // global
        F32 height = 0.f;           // m: the snow's greatest height (PlusSnowHeight)
        F32 cover = 0.f;            // 0..1
        // The textures the snow's mesh samples later (the atlas and the base), moved to their layout after the
        // pass: only with `readable` (the mesh can be drawn), else the pass records no barrier.
        bool readable = false;
        // The avatars' dents (research/403 section 4.6), agent coordinates; dropped without the base.
        const LLRHI::SnowDent* dents = nullptr;
        U32 dent_count = 0;
        // The footprints that stay (research/424), agent coordinates, floors less trail_fill; dropped without the base.
        const LLRHI::SnowDent* trail = nullptr;
        U32 trail_count = 0;
        F32 trail_fill = 0.f;       // m
    };

    // The targets of the chain (llrhisnow.h) and the passes over them. Made on the first rebuild; freed by
    // release().
    class Field
    {
    public:
        // What the base T is made from besides the maps (rebuild), named so that the two flags are not mixed up.
        struct BaseSource
        {
            bool terrain_redrawn = false;   // the land texture was made again for this chain (T is then made again too, even
                                            // from the snow map it was made from)
            bool objects = false;           // T takes in what stands on the land (PlusSnowOnObjects), else it is the land alone;
                                            // T is made again when this differs from the one T was made with
        };

        // The chain for the snow map `snow` (just drawn, or the rain map has: the cover pass is run when
        // `rain` is another draw than the cover memory's): the cover memory, the base T (from the snow map
        // and `terrain`), the seeds, the distance field, and the cross-fades (of the field, and of T) started. T is
        // kept, with its cross-fade running on its own clock, when the snow map is the one it was made from and
        // the land is not redrawn (`source.terrain_redrawn`).
        // False when a target could not be made or a pass was not recorded: the field before it is kept (and its
        // box and generation).
        bool rebuild(const plus::rain::overhead::View& rain, const plus::rain::overhead::View& snow, const Terrain& terrain, F32 water_height,
                     const BaseSource& source);

        // The rings' pass for this frame (the heights of the vertices, llrhisnow.h SnowRingPass); false when
        // it could not be recorded or there is no field. Rings are laid out from the camera.
        bool drawRings(const RingInput& input);

        // Moves the cross-fade's clock on (not for a frame the world's clocks stand still).
        void advance(F32 seconds);

        // The targets were made and every one of them is still complete (a lost one: release(), then the
        // next rebuild makes them again).
        bool allocated() const { return mAllocated; }
        bool intact() const;
        // The targets must be made (none, or a lost one) and the wait after a failed try is not over.
        bool waiting() const { return (!mAllocated || !intact()) && !mRetry.due(); }

        // A distance field is there (the rings can be drawn).
        bool hasField() const { return mCurrent >= 0; }
        // The base T the rings, the mesh and the wet look read (the cross-fade's now), and where its box is
        // (global, the snow map's it was made from); 0 / unused: none.
        U32 baseTexture() const { return mBaseNow >= 0 ? mBaseShown.getTexture(0) : 0; }
        const LLVector3d& baseCentre() const { return mBaseCentre; }
        // The snow map's draw (View::generation) the current field was made from; 0: none.
        U32 snowGeneration() const { return mSnowGeneration; }
        // Whether the committed T took in what stands on the land (false before the first).
        bool baseObjects() const { return mBaseObjects; }
        // The rain map's draw the cover memory was made from; 0: none.
        U32 rainGeneration() const { return mCoverRainGeneration; }
        // The ring atlas has been drawn at least once.
        bool hasAtlas() const { return mAtlasDrawn; }
        // Where the rings lay in the last draw of the atlas (agent coordinates), and its noise's agent -> world offset.
        const LLRHI::SnowRingPass::Ring* rings() const { return mRings; }
        const F32* worldOffset() const { return mWorldOffset; }

        // For the debug view.
        U32 atlasTexture() const { return mAtlas.getTexture(0); }
        U32 distanceTexture() const { return mCurrent >= 0 ? mDistance[mCurrent].getTexture(0) : 0; }
        U32 seedTexture() const { return mFlooded >= 0 ? mFlood[mFlooded].getTexture(0) : 0; }
        U32 coverTexture() const { return mCoverCurrent >= 0 ? mCover[mCoverCurrent].getTexture(0) : 0; }

        // Frees everything (a later rebuild makes them again).
        void release();

        // How many bytes the targets hold (a log line, and the VRAM figure of the design).
        U64 bytes() const;

    private:
        bool allocate();
        bool allocateTarget(LLRenderTarget& target, U32 width, U32 height, U32 format);
        S32 freeDistanceSlot(S32 not_this, S32 nor_this) const;
        // The base T of a chain into mBase[into] (research/403 section 4.3): the snow map's surface or the land, closed
        // then opened and the corners the opening cut given back (research/433), not under the land; without `objects` the
        // land alone as it is (no closing or opening, nor the scratch). Its scratch is mBasePrev and mBaseKeep; it writes
        // over mBasePrev (the chain's bake writes it
        // anew; a chain that fails after it freezes the cross-fade, rebuild's scratch_used). False: a pass was not
        // recorded (nothing is committed).
        bool buildBase(const plus::rain::overhead::View& snow, const Terrain& terrain, S32 into, bool objects);
        // The T the last frame showed (in its box) kept in this box as the cross-fade's start (mBasePrev), and the
        // shown T at its start. False: a pass was not recorded (the cross-fade then stands still).
        bool bakeBase(const plus::rain::overhead::View& snow, S32 now);
        // The shown T `seconds` into the cross-fade from mBasePrev to `now` (a T in `box`).
        bool mixBase(const LLRenderTarget& now, const LLRHI::SnowBox& box, F32 seconds);

        // The cover memory (R8, the rain map's box), now and the one before.
        LLRenderTarget mCover[2];
        LLVector3d mCoverCentre[2];     // global: each one's box
        S32 mCoverCurrent = -1;
        U32 mCoverRainGeneration = 0;
        // The jump flooding's two (RGBA16F: the hard texels' pair and the land's, the snow map's box); mFlooded:
        // the one the last chain ended in.
        LLRenderTarget mFlood[2];
        S32 mFlooded = -1;
        // The distance fields (RG16F: to the nearest hard texel, to the nearest land in a soft texel): the current,
        // the previous (the cross-fade's start), and one free to bake into. Each with its box.
        LLRenderTarget mDistance[3];
        LLVector3d mDistanceCentre[3];  // global
        S32 mCurrent = -1;
        S32 mPrevious = -1;
        U32 mSnowGeneration = 0;
        bool mBaseObjects = false;          // the committed T took in what stands on the land (PlusSnowOnObjects)
        F64 mSeconds = 0.0;             // since the current field was made (the distance field's cross-fade)
        F64 mBaseSeconds = 0.0;         // since the committed T was made (T's cross-fade: a chain that keeps T leaves it running)
        // The base T (R32F, the snow map's box, each texel the agent z the snow lies on; SNOW_NO_TERRAIN: none; a plain
        // R16 UNORM would be half the size: it needs a texture format the backend's tables do not hold yet): the two
        // slots a chain's T goes into (mBaseNow holds the committed one), the baked start of the cross-fade (also the
        // morphology's scratch while a chain makes the next T: written anew by the chain's bake), and the shown T (the
        // cross-fade now), which every pass after the chain reads. All in the box
        // mBaseCentre (the snow map's the current distance field was made from).
        LLRenderTarget mBase[2];
        LLRenderTarget mBasePrev;
        LLRenderTarget mBaseKeep;       // the closed T, kept while the chain opens it (R32F: scratch of a chain only, nothing in it outlives one)
        LLRenderTarget mBaseShown;
        S32 mBaseNow = -1;
        LLVector3d mBaseCentre;         // global
        bool mBaseSettled = true;       // the cross-fade reached its end (and was shown so)
        bool mBaseFrozen = false;       // a chain failed with mBasePrev half written: the shown T stands, the next chain makes T and its bake anew
        bool mBaseFresh = false;        // the chain just showed its start: this frame's rings need not
        // The rings' heights (R16F).
        LLRenderTarget mAtlas;
        LLRHI::SnowRingPass::Ring mRings[LLRHI::SNOW_RINGS];
        F32 mWorldOffset[2] = {};
        bool mAtlasDrawn = false;
        bool mAllocated = false;
        plus::RetryWait mRetry;
    };
}

#endif // PLUS_SNOW_SNOWFIELD_H
