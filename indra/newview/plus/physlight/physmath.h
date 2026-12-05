/**
 * @file physmath.h
 * @brief Physical light units (plus/physlight): the lights of a sky in lux, each one's factor against its
 *        reference, and the exposure that brings the whole picture back. Plain C++, no viewer types, so it
 *        can be tested on its own (physmath_test.cpp). Design: research/416.
 *
 * The idea: a sky holds the illuminance of the sun, the moon and the ambient light (lux). Each light's
 * shader value is multiplied by its factor f = P / ref (P: the sky's value, ref: the reference the classic
 * look stands for). The picture as a whole is brought back by one exposure ratio r, applied in the tone
 * mapping. A sky with no illuminance has P = ref: every factor is 1 and r is 1 (the classic picture).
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

#ifndef PLUS_PHYSLIGHT_PHYSMATH_H
#define PLUS_PHYSLIGHT_PHYSMATH_H

#include <algorithm>
#include <cmath>

namespace plus::physlight
{
    // The references: the illuminance (lux = lm/m2, the glTF KHR_lights_punctual unit of a directional
    // light) the classic look of each light stands for. A clear noon sun is about 100000, a full moon
    // about 0.3. The ambient light's reference is a fifth of the main light's (see ambientRef).
    constexpr double REF_SUN_LUX  = 100000.0;
    constexpr double REF_MOON_LUX = 0.3;
    constexpr double AMBIENT_REF_RATIO = 0.2;

    // What a stored value is held to. 1000000 is well over the sun; 0.0001 is a starlit night.
    constexpr double MIN_LUX = 0.0001;
    constexpr double MAX_LUX = 1000000.0;

    // A light's factor and the exposure ratio are held to six stops either way, so a strange value in a
    // sky cannot make the picture black or white.
    constexpr double MIN_FACTOR = 1.0 / 64.0;
    constexpr double MAX_FACTOR = 64.0;

    // The exposure's range in stops: the same six stops as the factor's range (log2 of MAX_FACTOR).
    constexpr double MAX_EV_STOPS = 6.0;

    // The user's exposure compensation, in stops (a stop doubles the light). It works under a sky that gives
    // illuminances only: a sky with none is the classic picture whatever it is.
    constexpr double MAX_BIAS_STOPS = 4.0;

    // The twilight band: the sine of the sun's height from BAND_LOW (night) to BAND_HIGH (the horizon). Over it the main
    // light goes from the sun's to the moon's in the logarithm, by a smooth step (sunWeight): its reference (and the
    // ambient light's, a fifth of it), its illuminance (and so the exposure's target) and the factor of the moon's light.
    // Above the horizon it is all the day's: the shaders light by the sun whenever it is up, and the exposure is
    // measured against it. Nothing jumps when the shaders swap the sun for the moon at the horizon.
    // The same band as LLSkyIlluminance::AMBIENT_BAND_* (physlightsky.cpp ties them).
    constexpr double AMBIENT_BAND_LOW  = -0.15;
    constexpr double AMBIENT_BAND_HIGH = 0.0;

    // How fast the exposure follows the light, in stops per second.
    constexpr double MIN_ADAPT_SPEED = 0.1;
    constexpr double MAX_ADAPT_SPEED = 8.0;
    constexpr double DEFAULT_ADAPT_SPEED = 1.0;

    // The longest frame the adaptation counts (a long hitch must not jump the exposure to its end).
    constexpr double MAX_ADAPT_DT = 0.25;

    // While there is no main light (the sun below the twilight band and the moon down), the exposure stays as it was
    // for this long, then goes to the rest exposure (restEv: the compensation alone), so that a daytime exposure does
    // not light a night's ambient light for long. A neutral sky that lasts this long forgets the exposure (Tracker::neutral).
    constexpr double HOLD_SECONDS = 5.0;

    // A frame's seconds as the exposure counts them: 0 to MAX_ADAPT_DT (time does not go back, a hitch is a short frame).
    inline double frameSeconds(double dt)
    {
        return std::isfinite(dt) ? std::clamp(dt, 0.0, MAX_ADAPT_DT) : 0.0;
    }

    // A value from outside (a sky file, a setting): finite and positive, held to [MIN_LUX, MAX_LUX];
    // otherwise the fallback.
    inline double sanitizeLux(double lux, double fallback)
    {
        if (!std::isfinite(lux) || lux <= 0.0)
        {
            return fallback;
        }
        return std::clamp(lux, MIN_LUX, MAX_LUX);
    }

    inline double clampBias(double stops)
    {
        return std::isfinite(stops) ? std::clamp(stops, -MAX_BIAS_STOPS, MAX_BIAS_STOPS) : 0.0;
    }

    inline double clampAdaptSpeed(double speed)
    {
        return std::isfinite(speed) ? std::clamp(speed, MIN_ADAPT_SPEED, MAX_ADAPT_SPEED) : DEFAULT_ADAPT_SPEED;
    }

    inline double clampFactor(double f)
    {
        return std::isfinite(f) ? std::clamp(f, MIN_FACTOR, MAX_FACTOR) : 1.0;
    }

    // The illuminances of a sky. A light a sky does not give (0, or not a number, or not positive) has
    // no key: it is taken as its reference.
    struct SkyLux
    {
        double sun     = 0.0;
        double moon    = 0.0;
        double ambient = 0.0;
    };

    // Which lights are above the horizon (the shaders use the sun whenever it is up), and the sun's height.
    struct Sky
    {
        bool   sunUp  = false;
        bool   moonUp = false;
        // The sine of the sun's height above the horizon (-1 to 1). More than 1: not known, the sun being up decides
        // (the day's or the night's). Not a number: the night's (as LLSettingsSky::getIsSunUp() takes it, and
        // LLSkyIlluminance::ambientReference).
        double sunHeight = 2.0;
    };

    // 1 by day (the sun at or above the horizon), 0 at night (below the twilight band), a smooth step over the band.
    inline double sunWeight(const Sky& up)
    {
        if (std::isnan(up.sunHeight))
        {
            return 0.0;
        }
        if (up.sunHeight > 1.0)
        {
            return up.sunUp ? 1.0 : 0.0;
        }
        const double t = std::clamp((up.sunHeight - AMBIENT_BAND_LOW) / (AMBIENT_BAND_HIGH - AMBIENT_BAND_LOW), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }

    // The night's value and the day's (both positive) mixed in their logarithm by w (0: the night's, 1: the day's, exactly).
    inline double mixLog(double night, double day, double w)
    {
        if (w <= 0.0)
        {
            return night;
        }
        if (w >= 1.0)
        {
            return day;
        }
        return std::exp(std::log(night) + (std::log(day) - std::log(night)) * w);
    }

    // The main light's reference: the sun's by day, the moon's at night (also with no moon), mixed over the twilight band.
    inline double refDominant(const Sky& up)
    {
        return mixLog(REF_MOON_LUX, REF_SUN_LUX, sunWeight(up));
    }

    // The ambient light's reference: a fifth of the main light's.
    inline double ambientRef(const Sky& up)
    {
        return AMBIENT_REF_RATIO * refDominant(up);
    }

    // ---- local lights (research/417): point lights, spot lights, projectors ----

    // The luminous intensity (candela) of a light of strength 1 (the legacy strength is 0..1: the colour times
    // its alpha). The setting is PlusPhysicalLightCd.
    constexpr double MIN_LIGHT_CD     = 1.0;
    constexpr double MAX_LIGHT_CD     = 2000.0;
    constexpr double DEFAULT_LIGHT_CD = 10.0;

    // A light is not taken to be nearer than this (the size of a bulb), so the inverse square has no pole.
    constexpr double LIGHT_MIN_DISTANCE = 0.25;

    inline double clampLightCd(double cd)
    {
        return std::isfinite(cd) ? std::clamp(cd, MIN_LIGHT_CD, MAX_LIGHT_CD) : DEFAULT_LIGHT_CD;
    }

    // What a light's colour (the legacy strength) is multiplied by to be in the scene's units: its candela per
    // strength over the main light's reference (refDominant: mixed over the twilight band like the exposure's target,
    // so the lights do not all come on at once at sunset). The picture is then at (illuminance / the sky's main
    // illuminance) after the exposure ratio.
    inline double lightColorScale(double cd, const Sky& up)
    {
        return clampLightCd(cd) / refDominant(up);
    }

    // The window of a light of reach R at distance d (metres): 1 at the light, falling smoothly to 0 at R, 0 beyond.
    // A copy of the formula of the shaders' calcDistanceAttenuation (x), for the unit test; tools/selftest
    // physlight-lights ties the shader's constants to these (the shader does not take a NaN as 0).
    inline double lightWindow(double d, double reach)
    {
        if (!std::isfinite(d) || !std::isfinite(reach) || reach <= 0.0)
        {
            return 0.0;
        }
        const double x = std::fabs(d) / reach;
        const double w = std::clamp(1.0 - x * x * x * x, 0.0, 1.0);
        return w * w;
    }

    // The inverse square (1/m2) at distance d (metres), with no pole near the light. A copy of the formula of the
    // shaders' calcDistanceAttenuation (y), for the unit test (tied by physlight-lights, as lightWindow).
    inline double lightInverseSquare(double d)
    {
        const double m = std::isfinite(d) ? std::fabs(d) : LIGHT_MIN_DISTANCE;
        return 1.0 / std::max(m * m, LIGHT_MIN_DISTANCE * LIGHT_MIN_DISTANCE);
    }

    // ---- where the factors go (research/416 s29) ----
    // The sky's colours are sRGB; the shaders make them linear (srgb_to_linear) and then add up, scale and clamp. A factor on the sRGB colour
    // would count as its 2.2th power, and the exposure ratio (1/f) would not bring it back: the factors multiply the LINEAR light, after
    // srgb_to_linear (atmosphericsFuncs.glsl sunlit/amblit, atmosphericsF.glsl and hazeF.glsl the haze, softenLightF.glsl the sky, waterF.glsl the
    // light's colour: the uniform plus_light_factors, which is the factor minus 1 so that an unset uniform, 0, is the classic picture).
    // A copy of srgbF.glsl's srgb_to_linear (the standard transfer function), and of the order the shaders do it in, for the unit test.
    inline double srgbToLinear(double c)
    {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }

    // What the screen gets from a colour of the sky (sRGB, the uniform's) lit by a light of factor f, under the exposure ratio r: the shaders'
    // order (colour -> linear -> times f -> times r). The picture a sky of the factors makes.
    inline double screenOfLight(double colourSrgb, double factor, double ratio)
    {
        return srgbToLinear(colourSrgb) * factor * ratio;
    }

    // The same with the factor on the sRGB colour, as it was (a mistake: the linear light came out as f^2.2 to f^2.4 times). For the test only.
    inline double screenOfLightOnSrgb(double colourSrgb, double factor, double ratio)
    {
        return srgbToLinear(colourSrgb * factor) * ratio;
    }

    struct Factors
    {
        // The sun's light: its illuminance over its reference while the sun is up. While it is down it is the main light's factor (the
        // moon's): the cloud shader lights by the sun's colour at night too (the classic sky's own way), and the exposure follows the
        // moon, so the sun's own factor there would show as f_sun / f_moon times the classic picture. The two are the same by day.
        double sun     = 1.0;
        // The moon's light, which the shaders light by whenever the sun is down: the main light's factor, the moon's own at
        // night and the sun's at the horizon, mixed in the logarithm over the twilight band (so the light on the screen
        // does not jump when the shaders swap the sun for the moon). By day the sun's (the moon's light does not light the
        // world then; its disc is seen at the day's exposure).
        double moon    = 1.0;
        double ambient = 1.0;
        // How many stops brighter the main light is than its reference (log2 of the factor above), less the user's
        // compensation, held to +-MAX_EV_STOPS. Only when hasTarget: below the twilight band with the moon down
        // there is no main light.
        double targetEv  = 0.0;
        bool   hasTarget = false;
        // The exposure with no main light: the compensation alone (0 for a sky with no illuminances).
        double restEv = 0.0;
    };

    inline bool hasKeys(const SkyLux& lux)
    {
        return (std::isfinite(lux.sun) && lux.sun > 0.0) || (std::isfinite(lux.moon) && lux.moon > 0.0) ||
               (std::isfinite(lux.ambient) && lux.ambient > 0.0);
    }

    inline double clampEv(double ev)
    {
        return std::isfinite(ev) ? std::clamp(ev, -MAX_EV_STOPS, MAX_EV_STOPS) : 0.0;
    }

    // The factors of a sky. With no keys every factor is 1 and the target is 0: the classic picture, the compensation
    // too (it works under a sky that gives illuminances only).
    inline Factors computeFactors(const SkyLux& lux, const Sky& up, double biasStops)
    {
        Factors out;
        const double w          = sunWeight(up);
        const double ambientRf  = ambientRef(up);
        const double sun        = sanitizeLux(lux.sun, REF_SUN_LUX);
        const double moon       = sanitizeLux(lux.moon, REF_MOON_LUX);
        const double ambient    = sanitizeLux(lux.ambient, ambientRf);
        const double bias       = hasKeys(lux) ? clampBias(biasStops) : 0.0;
        // the main light against its reference: the sun's and the moon's mixed as their references are (refDominant)
        const double main = mixLog(moon / REF_MOON_LUX, sun / REF_SUN_LUX, w);
        out.sun     = clampFactor(up.sunUp ? sun / REF_SUN_LUX : main);
        out.moon    = clampFactor(main);
        out.ambient = clampFactor(ambient / ambientRf);
        out.restEv  = clampEv(-bias);
        if (w > 0.0 || up.moonUp)
        {
            out.targetEv  = clampEv(std::log2(main) - bias);
            out.hasTarget = true;
        }
        return out;
    }

    // A factor held so that the factor times the exposure ratio stays within the factor's range (an ambient light of
    // 1/64 or 64 under an exposure of six stops would be 4096 times on the screen, and the screen is RGBA16F): at the
    // exposure now (ev stops, ratio 2^-ev) the factor is in [MIN_FACTOR * 2^ev, MAX_FACTOR * 2^ev] as well.
    inline double clampFactorAtEv(double factor, double ev)
    {
        if (!std::isfinite(factor))
        {
            factor = 1.0;
        }
        const double e = clampEv(ev);
        const double lo = std::max(MIN_FACTOR, MIN_FACTOR * std::exp2(e));
        const double hi = std::min(MAX_FACTOR, MAX_FACTOR * std::exp2(e));
        return std::clamp(factor, lo, hi);
    }

    // The ratio the tone mapping multiplies the exposure by: a sky ev stops brighter than the reference is
    // brought back down. Held to [MIN_FACTOR, MAX_FACTOR].
    inline double exposureRatio(double ev)
    {
        return std::isfinite(ev) ? clampFactor(std::exp2(-ev)) : 1.0;
    }

    // The exposure (in stops) following its target at a limited speed. The first update after reset() takes
    // the target at once (no fade-in from nothing); so does snap().
    struct ExposureAdapter
    {
        double ev    = 0.0;
        bool   valid = false;

        void reset()
        {
            ev    = 0.0;
            valid = false;
        }

        // The exposure at the target now.
        void snap(double target)
        {
            if (std::isfinite(target))
            {
                ev    = target;
                valid = true;
            }
        }

        // dt in seconds (held to 0..MAX_ADAPT_DT); speed in stops per second. A target that is not a
        // number leaves the exposure where it is. Returns the new exposure.
        double update(double target, double dt, double speed)
        {
            if (!std::isfinite(target))
            {
                return ev;
            }
            if (!valid)
            {
                snap(target);
                return ev;
            }
            const double step = clampAdaptSpeed(speed) * frameSeconds(dt);
            ev += std::clamp(target - ev, -step, step);
            return ev;
        }
    };

    // What one frame of a sky does: the factors, the exposure following the main light, the exposure ratio.
    // Pure state; physlight.cpp feeds it once per frame.
    struct Tracker
    {
        Factors          factors;
        ExposureAdapter  adapter;
        double           ratio = 1.0;

        void reset()
        {
            factors = Factors();
            adapter.reset();
            ratio        = 1.0;
            mNoLightSec  = 0.0;
            mNeutralSec  = 0.0;
        }

        void update(const SkyLux& lux, const Sky& up, double biasStops, double dt, double speed)
        {
            if (!hasKeys(lux))
            {
                // A sky with no illuminances is the classic picture at once (no exposure of a sky before it is left over).
                reset();
                return;
            }
            mNeutralSec = 0.0;
            factors = computeFactors(lux, up, biasStops);
            if (factors.hasTarget)
            {
                // The target moves smoothly through sunset and sunrise (the main light is mixed over the twilight band,
                // as the moon's factor is), so the exposure keeps up with it; it steps only when the sky itself does.
                mNoLightSec = 0.0;
                adapter.update(factors.targetEv, dt, speed);
            }
            else
            {
                mNoLightSec += frameSeconds(dt);
                if (mNoLightSec > HOLD_SECONDS)
                {
                    adapter.update(factors.restEv, dt, speed);
                }
            }
            ratio = exposureRatio(adapter.ev);
            // each factor held against the exposure it is seen at
            factors.sun     = clampFactorAtEv(factors.sun, adapter.ev);
            factors.moon    = clampFactorAtEv(factors.moon, adapter.ev);
            factors.ambient = clampFactorAtEv(factors.ambient, adapter.ev);
        }

        // A frame of a neutral sky (the classic sky, no post-processing, a HDRI sky: every factor is 1 then, the caller sees
        // to it): the exposure is kept for a short spell (a shot must not send it back to its start), and forgotten when
        // the spell is longer than HOLD_SECONDS (the next keyed sky starts at its own target, not at an old one).
        void neutral(double dt)
        {
            mNeutralSec += frameSeconds(dt);
            if (mNeutralSec > HOLD_SECONDS)
            {
                reset();
            }
        }

    private:
        double mNoLightSec = 0.0;
        double mNeutralSec = 0.0;
    };
}

#endif // PLUS_PHYSLIGHT_PHYSMATH_H