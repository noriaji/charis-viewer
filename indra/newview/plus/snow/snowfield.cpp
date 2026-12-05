/**
 * @file snowfield.cpp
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

#include "llviewerprecompiledheaders.h"

#include "snowfield.h"

#include "llagent.h"
#include "llrender.h"
#include "llrhi.h"
#include "llrhisnow.h"

#include <cmath>

namespace
{
    constexpr U32 MAP = LLRHI::SNOW_MAP_RESOLUTION;
    constexpr F64 WORLD_PERIOD = 4096.0;       // the noise's period (llvkwetlook.cpp WORLD_PERIOD)

    // The texels between two boxes' centres: the maps' boxes lie on whole texel steps (32 of them), so this
    // is a whole number; rounded, so that the F64 subtraction's tail does not matter.
    S32 texelsBetween(F64 here, F64 there)
    {
        return (S32)std::llround((here - there) / (F64)LLRHI::SNOW_TEXEL);
    }

    LLRHI::SnowBox boxAt(const LLVector3d& top_centre)
    {
        plus::rain::overhead::View view;
        view.top_centre = top_centre;
        return plus::rain::overhead::boxOf(view);
    }

    // One pass into `target`: bound for the pass, then the framebuffer before it is back. Every texel of the
    // target is written (a fullscreen pass that replaces); false when the hook is not there or declined.
    template <typename Pass>
    bool run(LLRenderTarget& target, bool (*hook)(const Pass&), const Pass& pass)
    {
        if (!hook || !target.isComplete())
        {
            return false;
        }
        target.bindTarget();
        const bool recorded = hook(pass);
        target.flush();
        return recorded;
    }

    // x modulo period, in [0, period).
    F32 wrapped(F64 x, F64 period)
    {
        const F64 r = std::fmod(x, period);
        return (F32)(r < 0.0 ? r + period : r);
    }
}

namespace plus::snow
{
    bool Field::allocateTarget(LLRenderTarget& target, U32 width, U32 height, U32 format)
    {
        if (!target.allocate(width, height, format))
        {
            return false;
        }
        // The passes read texels as they are (texelFetch): point sampling, which every float format
        // supports. Then unit 0 is left empty, not holding the new texture in the middle of the frame.
        target.bindTexture(0, 0, LLTexUnit::TFO_POINT);
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        return true;
    }

    bool Field::allocate()
    {
        if (mAllocated)
        {
            if (intact())
            {
                return true;
            }
            // A target has been lost (a device loss): everything goes, and is made again below.
            LL_WARNS("Snow") << "Snow: a height field target was lost; making them again" << LL_ENDL;
            release();
        }
        if (!mRetry.due())
        {
            return false;       // one could not be made a moment ago: not again every frame
        }
        bool made = true;
        for (LLRenderTarget& cover : mCover)
        {
            made = made && allocateTarget(cover, MAP, MAP, GL_R8);
        }
        for (LLRenderTarget& flood : mFlood)
        {
            made = made && allocateTarget(flood, MAP, MAP, GL_RGBA16F);
        }
        for (LLRenderTarget& distance : mDistance)
        {
            made = made && allocateTarget(distance, MAP, MAP, GL_RG16F);
        }
        for (LLRenderTarget& base : mBase)
        {
            made = made && allocateTarget(base, MAP, MAP, GL_R32F);
        }
        made = made && allocateTarget(mBasePrev, MAP, MAP, GL_R32F);
        made = made && allocateTarget(mBaseKeep, MAP, MAP, GL_R32F);
        made = made && allocateTarget(mBaseShown, MAP, MAP, GL_R32F);
        made = made && allocateTarget(mAtlas, LLRHI::SNOW_ATLAS_WIDTH, LLRHI::SNOW_ATLAS_HEIGHT, GL_R16F);
        if (!made)
        {
            release();
            mRetry.failed();
            LL_WARNS_ONCE("Snow") << "Snow: the height field's targets could not be made" << LL_ENDL;
            return false;
        }
        mRetry.succeeded();
        mAllocated = true;
        LL_INFOS("Snow") << "Snow: height field targets " << MAP << "x" << MAP << ", " << (bytes() >> 10) << " KB" << LL_ENDL;
        return true;
    }

    bool Field::intact() const
    {
        if (!mAllocated || !mAtlas.isComplete())
        {
            return false;
        }
        for (const LLRenderTarget& cover : mCover)
        {
            if (!cover.isComplete())
            {
                return false;
            }
        }
        for (const LLRenderTarget& flood : mFlood)
        {
            if (!flood.isComplete())
            {
                return false;
            }
        }
        for (const LLRenderTarget& distance : mDistance)
        {
            if (!distance.isComplete())
            {
                return false;
            }
        }
        for (const LLRenderTarget& base : mBase)
        {
            if (!base.isComplete())
            {
                return false;
            }
        }
        return mBasePrev.isComplete() && mBaseKeep.isComplete() && mBaseShown.isComplete();
    }

    U64 Field::bytes() const
    {
        // R8 1 byte a texel, RGBA16F 8, RG16F 4, R32F 4 (the base T's five), R16F 2.
        const U64 map = (U64)MAP * MAP;
        return 2 * map * 1 + 2 * map * 8 + 3 * map * 4 + 5 * map * 4 + (U64)LLRHI::SNOW_ATLAS_WIDTH * LLRHI::SNOW_ATLAS_HEIGHT * 2;
    }

    S32 Field::freeDistanceSlot(S32 not_this, S32 nor_this) const
    {
        for (S32 i = 0; i < 3; ++i)
        {
            if (i != not_this && i != nor_this)
            {
                return i;
            }
        }
        return 0;       // not reached: two of three are named at most
    }

    bool Field::buildBase(const plus::rain::overhead::View& snow, const Terrain& terrain, S32 into, bool objects)
    {
        const LLRHI::SnowBox box = plus::rain::overhead::boxOf(snow);
        // The snow map's surface or the land, whichever is higher, into the chain's slot (the land alone without
        // `objects`).
        {
            LLRHI::SnowBasePass pass;
            pass.op = LLRHI::SNOW_BASE_PREP;
            pass.snow_depth = snow.depth_texture;
            pass.terrain = terrain.texture();
            pass.objects = objects;
            pass.snow = box;
            if (!run(mBase[into], LLRHI::sSnowBase, pass))
            {
                return false;
            }
        }
        // The land alone: T is it as PREP made it, as the snow on the land always had it (the closing below would raise
        // a valley's bottom, up to 0.16 m in a 60 degree V: the 12th review). mBasePrev, the scratch, is not touched
        // (a chain that fails before its bake leaves the cross-fade running: rebuild's `scratch_used`).
        if (!objects)
        {
            return true;
        }
        // The closing (a dilation, then an erosion: the gaps narrower than its square are filled) and the opening
        // (an erosion, then a dilation: what is narrower than its square, a post, a rail, a thin wall, is taken off),
        // each a pass along x and one along y; then RESTORE: where the opening took off what has an intact texel within
        // two texels round which the closed T is a plane that carried here is at the closed T here (SNOW_BASE_RESTORE_PLANE,
        // SNOW_BASE_RESTORE_LEVEL), the closed T back (the opening's square cuts the corners of a roof not along the axes, up to
        // 0.19 m, flat or pitched: research/433; what stands over a flat surface, a kerb, a stone or a gutter, stays off; on a pitched roof or a steep slope it may carry snow), not under the land. Nine passes between the slot, the scratch
        // (mBasePrev: the cross-fade's start, which the chain's bake writes anew after this, and which a failure from
        // here on leaves to be frozen, rebuild's `scratch_used`) and mBaseKeep (the closed T, which RESTORE reads):
        // the last lands in the slot.
        struct Step
        {
            S32 dir[2];
            S32 radius;
            bool maximum;
            S32 from;       // 0 the slot, 1 the scratch, 2 the kept
            S32 to;
        };
        const Step steps[8] =
        {
            { { 1, 0 }, LLRHI::SNOW_BASE_CLOSE_RADIUS, true, 0, 1 },
            { { 0, 1 }, LLRHI::SNOW_BASE_CLOSE_RADIUS, true, 1, 2 },
            { { 1, 0 }, LLRHI::SNOW_BASE_CLOSE_RADIUS, false, 2, 1 },
            { { 0, 1 }, LLRHI::SNOW_BASE_CLOSE_RADIUS, false, 1, 2 },       // the closed T: in the kept
            { { 1, 0 }, LLRHI::SNOW_BASE_OPEN_RADIUS, false, 2, 0 },
            { { 0, 1 }, LLRHI::SNOW_BASE_OPEN_RADIUS, false, 0, 1 },
            { { 1, 0 }, LLRHI::SNOW_BASE_OPEN_RADIUS, true, 1, 0 },
            { { 0, 1 }, LLRHI::SNOW_BASE_OPEN_RADIUS, true, 0, 1 },         // the opened T: in the scratch
        };
        LLRenderTarget* const targets[3] = { &mBase[into], &mBasePrev, &mBaseKeep };
        for (U32 i = 0; i < 8; ++i)
        {
            LLRHI::SnowBasePass pass;
            pass.op = LLRHI::SNOW_BASE_MORPH;
            pass.a = targets[steps[i].from]->getTexture(0);
            pass.snow = box;
            pass.dir[0] = steps[i].dir[0];
            pass.dir[1] = steps[i].dir[1];
            pass.radius = steps[i].radius;
            pass.maximum = steps[i].maximum;
            if (!run(*targets[steps[i].to], LLRHI::sSnowBase, pass))
            {
                return false;
            }
        }
        LLRHI::SnowBasePass restore;
        restore.op = LLRHI::SNOW_BASE_RESTORE;
        restore.a = mBasePrev.getTexture(0);        // the opened T
        restore.b = mBaseKeep.getTexture(0);        // the closed T
        restore.snow = box;
        restore.snow_depth = snow.depth_texture;
        restore.terrain = terrain.texture();
        return run(mBase[into], LLRHI::sSnowBase, restore);
    }

    bool Field::bakeBase(const plus::rain::overhead::View& snow, S32 now)
    {
        const LLRHI::SnowBox box = plus::rain::overhead::boxOf(snow);
        LLRHI::SnowBasePass bake;
        bake.op = LLRHI::SNOW_BASE_BAKE;
        bake.snow = box;
        bake.b = mBase[now].getTexture(0);
        if (mBaseNow >= 0)
        {
            bake.a = mBaseShown.getTexture(0);
            bake.previous_shift[0] = texelsBetween(snow.top_centre.mdV[VX], mBaseCentre.mdV[VX]);
            bake.previous_shift[1] = texelsBetween(snow.top_centre.mdV[VY], mBaseCentre.mdV[VY]);
        }
        else
        {
            bake.a = bake.b;        // the first: nothing to fade from
        }
        if (!run(mBasePrev, LLRHI::sSnowBase, bake) || !mixBase(mBase[now], box, 0.f))
        {
            mBaseSettled = true;    // mBasePrev may be half written: the old cross-fade stands where it is
            mBaseFrozen = true;
            return false;
        }
        return true;
    }

    bool Field::mixBase(const LLRenderTarget& now, const LLRHI::SnowBox& box, F32 seconds)
    {
        LLRHI::SnowBasePass mix;
        mix.op = LLRHI::SNOW_BASE_MIX;
        mix.snow = box;
        mix.a = mBasePrev.getTexture(0);
        mix.b = now.getTexture(0);
        mix.seconds = seconds;
        return run(mBaseShown, LLRHI::sSnowBase, mix);
    }

    bool Field::rebuild(const plus::rain::overhead::View& rain, const plus::rain::overhead::View& snow, const Terrain& terrain, F32 water_height,
                        const BaseSource& source)
    {
        if (!rain.valid || !snow.valid || !terrain.valid() || !LLRHI::sSnowCover || !LLRHI::sSnowBase || !LLRHI::sSnowSeed ||
            !LLRHI::sSnowFlood || !LLRHI::sSnowDistance || !LLRHI::sSnowBake || !allocate())
        {
            return false;
        }
        // The terrain holds this box (the caller fills it for the snow map just drawn).
        if (std::fabs(terrain.centre().mdV[VX] - snow.top_centre.mdV[VX]) > 0.5 || std::fabs(terrain.centre().mdV[VY] - snow.top_centre.mdV[VY]) > 0.5)
        {
            return false;
        }

        gGL.flush();
        LLRHI::gpuMark("snow");
        // The morphology's scratch is mBasePrev, the cross-fade's start: from the first pass of the base T on, a chain
        // that fails leaves it half written, so the cross-fade (which reads it every frame) stands where it is. The land
        // alone runs no morphology: until its bake (which freezes the fade itself when it fails) mBasePrev is as it was,
        // and the fade runs on.
        bool scratch_used = false;
        const bool done = [&]()
        {
            // 1. The cover memory, when the rain map is another draw than the one it was made from.
            if (mCoverCurrent < 0 || rain.generation != mCoverRainGeneration)
            {
                const S32 into = mCoverCurrent == 0 ? 1 : 0;
                LLRHI::SnowCoverPass pass;
                pass.rain_depth = rain.depth_texture;
                pass.snow_depth = snow.depth_texture;
                pass.rain = plus::rain::overhead::boxOf(rain);
                pass.snow = plus::rain::overhead::boxOf(snow);
                if (mCoverCurrent >= 0)
                {
                    pass.previous = mCover[mCoverCurrent].getTexture(0);
                    pass.previous_shift[0] = texelsBetween(rain.top_centre.mdV[VX], mCoverCentre[mCoverCurrent].mdV[VX]);
                    pass.previous_shift[1] = texelsBetween(rain.top_centre.mdV[VY], mCoverCentre[mCoverCurrent].mdV[VY]);
                }
                if (!run(mCover[into], LLRHI::sSnowCover, pass))
                {
                    return false;
                }
                mCoverCurrent = into;
                mCoverCentre[into] = rain.top_centre;
                mCoverRainGeneration = rain.generation;
            }

            // 2. The base T: into the slot the committed one is not in (the field before it is kept until the commit below).
            // Its inputs are the snow map, the land and whether what stands on it is taken in: with all as the committed
            // one was made from (a chain for the rain map's new draw), it stands (no chain of PREP, 8 morph passes, RESTORE and BAKE, no cross-fade started).
            const bool base_kept = mBaseNow >= 0 && !mBaseFrozen && !source.terrain_redrawn && snow.generation == mSnowGeneration &&
                                   source.objects == mBaseObjects;
            const S32 base_into = base_kept ? mBaseNow : (mBaseNow == 0 ? 1 : 0);
            scratch_used = !base_kept && source.objects;
            if (!base_kept && !buildBase(snow, terrain, base_into, source.objects))
            {
                return false;
            }

            // 3. The seeds, then the jump flooding.
            {
                LLRHI::SnowSeedPass pass;
                pass.snow_depth = snow.depth_texture;
                pass.base = mBase[base_into].getTexture(0);
                pass.cover = mCover[mCoverCurrent].getTexture(0);
                pass.snow = plus::rain::overhead::boxOf(snow);
                pass.rain = boxAt(mCoverCentre[mCoverCurrent]);
                pass.water_height = water_height;
                pass.objects = source.objects;
                if (!run(mFlood[0], LLRHI::sSnowSeed, pass))
                {
                    return false;
                }
            }
            S32 flooded = 0;
            for (const U32 step : LLRHI::SNOW_FLOOD_STEPS)
            {
                LLRHI::SnowFloodPass pass;
                pass.source = mFlood[flooded].getTexture(0);
                pass.step = step;
                if (!run(mFlood[1 - flooded], LLRHI::sSnowFlood, pass))
                {
                    return false;
                }
                flooded = 1 - flooded;
            }

            // 4. Where the new field goes, and the cross-fade as it stands now kept as the previous.
            S32 baked = -1;     // the slot the mixed field was baked into (case 2 below)
            S32 into = 0;
            const bool fading = mCurrent >= 0 && mSeconds < (F64)LLRHI::SNOW_FADE_UP;
            if (mCurrent < 0)
            {
                into = 0;       // the first field: nothing before it
            }
            else if (!fading)
            {
                into = freeDistanceSlot(mCurrent, -1);      // the current one is what it fades from now
            }
            else
            {
                // The field is mid fade: its mixed state now is what the new one fades from.
                baked = freeDistanceSlot(mCurrent, mPrevious);
                LLRHI::SnowBakePass bake;
                bake.current = mDistance[mCurrent].getTexture(0);
                bake.seconds = (F32)mSeconds;
                if (mPrevious >= 0)
                {
                    bake.previous = mDistance[mPrevious].getTexture(0);
                    bake.previous_shift[0] = texelsBetween(mDistanceCentre[mCurrent].mdV[VX], mDistanceCentre[mPrevious].mdV[VX]);
                    bake.previous_shift[1] = texelsBetween(mDistanceCentre[mCurrent].mdV[VY], mDistanceCentre[mPrevious].mdV[VY]);
                }
                if (!run(mDistance[baked], LLRHI::sSnowBake, bake))
                {
                    return false;
                }
                into = freeDistanceSlot(baked, mCurrent);
            }

            // 5. The distance field.
            LLRHI::SnowDistancePass pass;
            pass.seeds = mFlood[flooded].getTexture(0);
            pass.base = mBase[base_into].getTexture(0);
            pass.water_height = water_height;
            pass.objects = source.objects;
            if (!run(mDistance[into], LLRHI::sSnowDistance, pass))
            {
                return false;
            }

            // 6. The T shown so far kept as the start of its cross-fade (and shown, at the start).
            const bool first_base = mBaseNow < 0;
            if (!base_kept && !bakeBase(snow, base_into))
            {
                return false;
            }

            // Committed: the roles change only now (a pass that failed above left them as they were).
            if (mCurrent < 0)
            {
                mPrevious = -1;
            }
            else if (!fading)
            {
                mPrevious = mCurrent;       // its box stays in mDistanceCentre
            }
            else
            {
                mDistanceCentre[baked] = mDistanceCentre[mCurrent];
                mPrevious = baked;
            }
            mCurrent = into;
            mDistanceCentre[into] = snow.top_centre;
            if (!base_kept)
            {
                mBaseNow = base_into;
                mBaseCentre = snow.top_centre;
                mBaseSettled = first_base;      // the first one has nothing to fade from
                mBaseFresh = true;
                mBaseFrozen = false;
                mBaseSeconds = 0.0;             // its own clock: a chain that keeps T does not start the fade over
                mBaseObjects = source.objects;
            }
            mFlooded = flooded;
            mSnowGeneration = snow.generation;
            mSeconds = 0.0;
            return true;
        }();
        LLRHI::gpuMark("shadow");   // the GPU ms line: back to the segment the rain map's draw left it in
        if (!done && scratch_used)
        {
            mBaseSettled = true;    // mBasePrev may be half written: the shown T stays as it is until the next chain's bake
            mBaseFrozen = true;
        }
        return done;
    }

    bool Field::drawRings(const RingInput& input)
    {
        if (!intact() || mCurrent < 0 || mBaseNow < 0 || !LLRHI::sSnowRing || !llfinite((F32)input.camera.mdV[VX]) || !llfinite((F32)input.camera.mdV[VY]))
        {
            return false;
        }
        // The base T's cross-fade, to this frame's time (the chain's frame showed its start). It ends at SNOW_FADE_UP
        // (the slower of its two ways), shown once at its end. A pass that is not recorded leaves the last shown.
        if (!mBaseSettled)
        {
            if (mBaseFresh)
            {
                mBaseFresh = false;
            }
            else if (mixBase(mBase[mBaseNow], boxAt(mBaseCentre), (F32)mBaseSeconds))
            {
                mBaseSettled = mBaseSeconds >= (F64)LLRHI::SNOW_FADE_UP;
            }
        }
        LLRHI::SnowRingPass pass;
        pass.current = mDistance[mCurrent].getTexture(0);
        pass.current_box = boxAt(mDistanceCentre[mCurrent]);
        if (mPrevious >= 0)
        {
            pass.previous = mDistance[mPrevious].getTexture(0);
            pass.previous_box = boxAt(mDistanceCentre[mPrevious]);
            pass.previous_shift[0] = texelsBetween(mDistanceCentre[mCurrent].mdV[VX], mDistanceCentre[mPrevious].mdV[VX]);
            pass.previous_shift[1] = texelsBetween(mDistanceCentre[mCurrent].mdV[VY], mDistanceCentre[mPrevious].mdV[VY]);
        }
        pass.seconds = (F32)mSeconds;
        // Ring r: cells of TEXEL * 2^r, laid on a lattice of its own cell size in global coordinates (so the
        // heights stay put in the world as the camera moves), centred on the camera.
        for (U32 r = 0; r < LLRHI::SNOW_RINGS; ++r)
        {
            const F64 cell = (F64)LLRHI::SNOW_TEXEL * (F64)(1u << r);
            const F64 across = (F64)LLRHI::SNOW_RING_CELLS[r];
            const F64 corner_x = (std::floor(input.camera.mdV[VX] / cell) - std::floor(across * 0.5)) * cell;
            const F64 corner_y = (std::floor(input.camera.mdV[VY] / cell) - std::floor(across * 0.5)) * cell;
            const LLVector3 agent = gAgent.getPosAgentFromGlobal(LLVector3d(corner_x, corner_y, input.camera.mdV[VZ]));
            pass.rings[r].origin[0] = agent.mV[VX];
            pass.rings[r].origin[1] = agent.mV[VY];
            pass.rings[r].cell = (F32)cell;
        }
        const LLVector3 camera = gAgent.getPosAgentFromGlobal(input.camera);
        pass.camera[0] = camera.mV[VX];
        pass.camera[1] = camera.mV[VY];
        // Agent -> world for the noise, kept small (the shader's lattice repeats at the period).
        const LLVector3d frame = gAgent.getPosGlobalFromAgent(LLVector3::zero);
        pass.world_offset[0] = wrapped(frame.mdV[VX], WORLD_PERIOD);
        pass.world_offset[1] = wrapped(frame.mdV[VY], WORLD_PERIOD);
        pass.height = input.height;
        pass.cover = input.cover;
        // The base under the rings (the shown T: the dents and the slope read it, and the mesh and the wet look after).
        pass.base = mBaseShown.getTexture(0);
        pass.base_box = boxAt(mBaseCentre);
        pass.objects = mBaseObjects;
        pass.dent_count = input.dents ? llmin(input.dent_count, LLRHI::SNOW_DENTS) : 0;
        for (U32 i = 0; i < pass.dent_count; ++i)
        {
            pass.dents[i] = input.dents[i];
        }
        pass.trail_count = input.trail ? llmin(input.trail_count, LLRHI::SNOW_TRAIL_MAX) : 0;
        for (U32 i = 0; i < pass.trail_count; ++i)
        {
            pass.trail[i] = input.trail[i];
        }
        pass.trail_fill = input.trail_fill;
        if (input.readable)
        {
            pass.readable[0] = mAtlas.getTexture(0);
            pass.readable[1] = pass.base;
        }
        gGL.flush();
        LLRHI::gpuMark("snow");
        mAtlasDrawn = run(mAtlas, LLRHI::sSnowRing, pass);
        LLRHI::gpuMark("shadow");   // the GPU ms line: back to the segment the rain map's draw left it in
        for (U32 r = 0; r < LLRHI::SNOW_RINGS; ++r)
        {
            mRings[r] = pass.rings[r];
        }
        mWorldOffset[0] = pass.world_offset[0];
        mWorldOffset[1] = pass.world_offset[1];
        return mAtlasDrawn;
    }

    void Field::advance(F32 seconds)
    {
        if (seconds > 0.f && mSeconds < 1.0e6)
        {
            mSeconds += seconds;
        }
        if (seconds > 0.f && mBaseSeconds < 1.0e6)
        {
            mBaseSeconds += seconds;
        }
    }

    void Field::release()
    {
        for (LLRenderTarget& cover : mCover)
        {
            cover.release();
        }
        for (LLRenderTarget& flood : mFlood)
        {
            flood.release();
        }
        for (LLRenderTarget& distance : mDistance)
        {
            distance.release();
        }
        for (LLRenderTarget& base : mBase)
        {
            base.release();
        }
        mBasePrev.release();
        mBaseKeep.release();
        mBaseShown.release();
        mBaseNow = -1;
        mBaseSettled = true;
        mBaseFrozen = false;
        mBaseFresh = false;
        mAtlas.release();
        for (LLRHI::SnowRingPass::Ring& ring : mRings)
        {
            ring = LLRHI::SnowRingPass::Ring();
        }
        mCoverCurrent = -1;
        mCoverRainGeneration = 0;
        mFlooded = -1;
        mCurrent = -1;
        mPrevious = -1;
        mSnowGeneration = 0;
        mBaseObjects = false;
        mSeconds = 0.0;
        mBaseSeconds = 0.0;
        mAtlasDrawn = false;
        mAllocated = false;
    }
}
