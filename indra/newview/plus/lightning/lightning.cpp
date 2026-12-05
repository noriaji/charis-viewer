/**
 * @file lightning.cpp
 * @brief Lightning while it rains: the scheduler's driver and the flash's uniforms (research/401).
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

#include "llviewerprecompiledheaders.h"

#include "lightning.h"

#include "plus.h"
#include "plus/freeze/freeze.h"
#include "plus/physlight/physlight.h"
#include "plus/avatarrefl/avatarrefl.h"
#include "plus/photoscreen/photoscreen.h"
#include "plus/skyscreen/skyscreen.h"
#include "plus/slwx/slwx.h"

#include "llagent.h"
#include "llcallbacklist.h"
#include "llheroprobemanager.h"
#include "llfloaterreg.h"
#include "llglslshader.h"
#include "llsettingssky.h"
#include "llstartup.h"
#include "llviewercontrol.h"
#include "pipeline.h"

#include <random>

extern bool gCubeSnapshot;

namespace plus::lightning
{
    namespace
    {
        LLStaticHashedString sLightning("plus_lightning");
        LLStaticHashedString sCeiling("plus_lightning_ceiling");

        constexpr char SETTING_MODE[] = "PlusLightning";
        constexpr char SETTING_FLASH[] = "PlusLightningFlash";
        constexpr char SETTING_IN_PHOTO[] = "PlusLightningInPhoto";
        constexpr char SETTING_RAIN[] = "PlusRain";
        constexpr char SETTING_SNOW[] = "PlusSnow";
        constexpr char POSER_FLOATER[] = "fs_poser";

        // The sky's added light at the strongest flash (linear, the sky's own units: 0.8 is about the sky of a
        // dull day, so by night a flash is many times the sky). The setting scales it; the ceiling under "no
        // post" and the sky's clamp hold the rest; by day it is taken down to DAY_SHARE.
        constexpr F32 PEAK_LIGHT = 0.8f;
        constexpr F32 DAY_SHARE = 0.5f;
        // What the flash adds to the ambient at its strongest (in its units, before the exposure): small
        constexpr F32 AMBIENT_GAIN = 0.12f;
        // The stroke seen from the ground is low in the sky: its direction's height (before it is made a unit)
        constexpr F32 STROKE_HEIGHT = 0.25f;
        constexpr F32 TIMER_SECONDS = 0.25f;

        struct Flash
        {
            F32 level = 0.f;                    // 0 - 1: the pulses' brightness times PlusLightningFlash
            F32 dir[3] = { 0.f, 1.f, 0.f };     // the stroke's direction in the sky's frame (OpenGL: x, y up, z)
        };

        core::Core sCore;
        F64 sLastClock = -1.0;
        bool sSeeded = false;
        bool sTicking = false;
        Flash sFlash;

        S32 clampedRain(S32 level)
        {
            return llclamp(level, 0, 3);
        }

        // The rain level now: the parcel's or the sky's weather stands in only while PlusRain and PlusSnow are
        // both 0 (slwx::effective() says so), and while it snows there is no rain. Not plus::rain's level on
        // purpose: that one is 0 where the rain cannot be drawn (HDR off), while the lightning comes whether or
        // not the rain can be drawn (research/401: it comes where it rains, by the weather)
        S32 rainLevel()
        {
            static LLCachedControl<S32> rain(gSavedSettings, SETTING_RAIN, 0);
            static LLCachedControl<S32> snow(gSavedSettings, SETTING_SNOW, 0);
            plus::slwx::Effective weather;
            if (plus::slwx::effective(weather))
            {
                return weather.snowLevel > 0 ? 0 : clampedRain(weather.rainLevel);
            }
            return snow > 0 ? 0 : clampedRain(rain);
        }

        // The photo screen or the poser is open. The photo tools window alone does not count: its Rain and
        // Snow page sets the lightning, whose effect must be seen at once
        bool photoOrPoserOpen()
        {
            return plus::photoscreen::isActive() || LLFloaterReg::instanceVisible(POSER_FLOATER);
        }

        // 0 at night, 1 in full day: the sun's height (z of its direction) from just under the horizon to 0.4
        F32 daylight(const LLSettingsSky& sky)
        {
            if (!sky.getIsSunUp())
            {
                return 0.f;
            }
            const F32 t = llclamp((sky.getSunDirection().mV[VZ] + 0.05f) / 0.45f, 0.f, 1.f);
            return t * t * (3.f - 2.f * t);
        }

        F32 dayGain(const LLSettingsSky& sky)
        {
            return 1.f - (1.f - DAY_SHARE) * daylight(sky);
        }

        // What shows now (also advances the scheduler)
        const Flash& current()
        {
            tick();
            static LLCachedControl<F32> strength(gSavedSettings, SETTING_FLASH, 0.6f);
            const F32 wanted = llfinite((F32)strength) ? llclamp((F32)strength, 0.f, 1.f) : 0.f;
            const F32 level = sCore.flash(plus::freeze::worldSeconds()) * wanted;
            sFlash.level = level > 0.002f ? level : 0.f;
            if (sFlash.level > 0.f)
            {
                // the world's axes (x east, y north, z up) to the sky's (y up): LLEnvironment::toLightNorm
                const F32 east = std::cos(sCore.azimuth());
                const F32 north = std::sin(sCore.azimuth());
                const F32 norm = 1.f / std::sqrt(1.f + STROKE_HEIGHT * STROKE_HEIGHT);
                sFlash.dir[0] = north * norm;
                sFlash.dir[1] = STROKE_HEIGHT * norm;
                sFlash.dir[2] = east * norm;
            }
            return sFlash;
        }

        void onUIReady()
        {
            if (!sTicking)
            {
                sTicking = true;
                // for what is not drawn: the thunder queue's clock, and the end of a flash
                doPeriodically([]() { tick(); return false; }, TIMER_SECONDS);
            }
        }

        void init() {}

        plus::FeatureRegistration sRegistration({ "lightning", &init, &onUIReady });
    }

    void tick()
    {
        static LLCachedControl<S32> mode(gSavedSettings, SETTING_MODE, 2);
        static LLCachedControl<bool> in_photo(gSavedSettings, SETTING_IN_PHOTO, false);

        if (!sSeeded)
        {
            sSeeded = true;
            std::random_device device;
            sCore.seed(device());
        }
        const F64 now = plus::freeze::worldSeconds();

        // Not in the world (the login, the logout), or moving between places: nothing is kept, the thunder
        // that was on its way (it was of the place left) included
        if (LLStartUp::getStartupState() != STATE_STARTED || gAgent.getTeleportState() != LLAgent::TELEPORT_NONE)
        {
            sCore.reset();
            sLastClock = -1.0;
            return;
        }
        // Frozen: the world's clock stands still, so a stroke would hang lit: off at once. Checked before the
        // once-per-clock-value return below, which would let the first tick after the freeze through unseen
        if (plus::freeze::isFrozen() || mode < 1)
        {
            sCore.update(now, false, mode, 0);      // the mode too: 0 drops the thunder queue
            sLastClock = now;
            return;
        }
        if (now == sLastClock)
        {
            return;
        }
        sLastClock = now;

        // The photo mode and the poser matter only where a stroke could come or is on (the floater lookups are
        // left out of the frames of a dry sky)
        const S32 rain = rainLevel();
        const bool matters = rain >= core::MIN_RAIN_LEVEL || sCore.heldRain() >= core::MIN_RAIN_LEVEL
                             || sCore.state() != core::State::Off;
        const bool allowed = in_photo || !matters || !photoOrPoserOpen();
        const core::State before = sCore.state();
        sCore.update(now, allowed, mode, rain);
        if (before != core::State::Flashing && sCore.state() == core::State::Flashing)
        {
            LL_DEBUGS("PlusLightning") << "stroke " << (S32)sCore.distance() << " m, azimuth "
                                       << (S32)(sCore.azimuth() * RAD_TO_DEG) << " deg, strength " << sCore.strength()
                                       << ", " << sCore.pulseCount() << " pulse(s), thunder queued: "
                                       << sCore.thunderCount() << LL_ENDL;
        }
    }

    void bind(LLGLSLShader& shader, const LLSettingsSky& sky, bool drawn)
    {
        F32 light = 0.f;
        const Flash* flash = nullptr;
        if (drawn)
        {
            flash = &current();
            // in the sky's own units, taken to what the tone mapping applies on top (1 under "no post"), so
            // that the screen shows the flash's strength whatever RenderExposure is
            // physlight (research/416 s30): the sky's pixels are times the main light's factor after this (softenLightF.glsl), so it is divided out as well: the flash's strength on the screen stays what it was
            light = flash->level * PEAK_LIGHT * dayGain(sky) / (llmax(plus::effectiveExposure(), (F32)plus::physlight::MIN_EFFECTIVE_EXPOSURE) * (F32)plus::physlight::lightFactor(sky.getIsSunUp()));
        }
        if (!(light > 0.f))
        {
            // the shaders read nothing else then
            shader.uniform4f(sLightning, 0.f, 0.f, 0.f, 0.f);
            return;
        }
        shader.uniform4f(sLightning, light, flash->dir[0], flash->dir[1], flash->dir[2]);
        shader.uniform1f(sCeiling, plus::skyscreen::noPostCeiling(sky));
    }

    bool inProbePass()
    {
        // The planar passes (the water mirror, the avatars' reflection, the hero probe's mirror) set gCubeSnapshot
        // too but are drawn again within a few frames (PlusWaterMirrorRate, RenderHeroProbeUpdateRate): a flash in
        // them stays only until then
        return gCubeSnapshot && !plus::avatarrefl::inPlanarPass() && !gPipeline.mHeroProbeManager.isMirrorPass();
    }

    F32 ambientAdd(const LLSettingsSky& sky)
    {
        const Flash& flash = current();
        if (!(flash.level > 0.f))
        {
            return 0.f;
        }
        // physlight (research/416 s30): the ambient light is times its factor in the shaders (amblit), so it is divided out as well
        return flash.level * AMBIENT_GAIN * dayGain(sky) / (llmax(plus::effectiveExposure(), (F32)plus::physlight::MIN_EFFECTIVE_EXPOSURE) * (F32)plus::physlight::ambientFactor());
    }

    bool popDueThunder(core::Thunder& out)
    {
        tick();
        return sCore.popDueThunder(plus::freeze::worldSeconds(), out);
    }

    std::size_t pendingThunder()
    {
        return sCore.thunderCount();
    }
}
