/**
 * @file physlight.cpp
 * @brief Physical light units (plus/physlight): the switch (PlusPhysicalLight), the exposure compensation
 *        (PlusPhysicalExposureBias) and the speed the exposure follows the light (PlusPhysicalAdaptSpeed).
 *        Main thread only.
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

#include "plus/physlight/physlight.h"

#include "llviewercontrol.h"

namespace plus::physlight
{
    namespace
    {
        Tracker      sTracker;
        bool         sActive = false;
        bool         sKeyed = false;
        Sky          sUp;                 // the lights up in this frame's sky (for the local lights' reference)
        bool         sHaveFrame = false;
        unsigned int sLastFrame = 0;
        int          sNeutralDepth = 0;
    }

    bool enabled()
    {
        static LLCachedControl<bool> on(gSavedSettings, "PlusPhysicalLight", false);
        return on;
    }

    void frame(const FrameInput& input)
    {
        if (!enabled())
        {
            sTracker.reset();
            sActive = false;
            sKeyed = false;
            sHaveFrame = true;
            sLastFrame = input.frameNumber;
            return;
        }
        if (input.neutral)
        {
            // A sky that is not lit this way (the classic sky, a shot taken with no post-processing, a HDRI sky): every factor
            // is 1 while it lasts, but the exposure is kept as it was for a short spell (a shot must not send it back to its
            // start); a long spell forgets it. Counted once per frame.
            if (!sHaveFrame || input.frameNumber != sLastFrame)
            {
                sTracker.neutral(input.dtSeconds);
            }
            sActive = false;
            sKeyed = false;
            sHaveFrame = true;
            sLastFrame = input.frameNumber;
            return;
        }
        if (sHaveFrame && sActive && input.frameNumber == sLastFrame)
        {
            return;
        }
        sHaveFrame = true;
        sLastFrame = input.frameNumber;
        static LLCachedControl<F32> bias(gSavedSettings, "PlusPhysicalExposureBias", 0.f);
        static LLCachedControl<F32> speed(gSavedSettings, "PlusPhysicalAdaptSpeed", (F32)DEFAULT_ADAPT_SPEED);
        sUp = input.up;
        sTracker.update(input.lux, input.up, (double)bias, input.dtSeconds, (double)speed);   // no keys: the classic picture at once
        sActive = true;
        sKeyed = hasKeys(input.lux);
    }

    bool active()
    {
        return sActive && sNeutralDepth == 0;
    }

    double sunFactor()
    {
        return active() ? sTracker.factors.sun : 1.0;
    }

    double moonFactor()
    {
        return active() ? sTracker.factors.moon : 1.0;
    }

    double lightFactor(bool sunUp)
    {
        return sunUp ? sunFactor() : moonFactor();
    }

    double ambientFactor()
    {
        return active() ? sTracker.factors.ambient : 1.0;
    }

    double exposureRatio()
    {
        return active() ? sTracker.ratio : 1.0;
    }

    bool flatExposure()
    {
        return active() && sKeyed;
    }

    bool physicalLight()
    {
        return flatExposure();
    }

    double lightColorScale()
    {
        if (!flatExposure())
        {
            return 1.0;
        }
        static LLCachedControl<F32> candela(gSavedSettings, "PlusPhysicalLightCd", (F32)DEFAULT_LIGHT_CD);
        return lightColorScale((double)candela, sUp);
    }

    NeutralScope::NeutralScope()
    {
        ++sNeutralDepth;
    }

    NeutralScope::~NeutralScope()
    {
        --sNeutralDepth;
    }
}
