/**
 * @file physlight.h
 * @brief Physical light units (plus/physlight): the switch, and each frame's factors and exposure ratio.
 *        The numbers are in physmath.h. Main thread only.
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

#ifndef PLUS_PHYSLIGHT_H
#define PLUS_PHYSLIGHT_H

#include "plus/physlight/physmath.h"

namespace plus::physlight
{
    // PlusPhysicalLight: the lights of a sky are lit by their illuminance (research/416). Off by default.
    bool enabled();

    struct FrameInput
    {
        SkyLux       lux;
        Sky          up;
        // The sky is one that is not lit this way (the classic sky, no post-processing, a HDRI sky): every
        // factor is 1. Whoever knows the sky says so.
        bool         neutral  = false;
        double       dtSeconds = 0.0;
        unsigned int frameNumber = 0;
    };

    // Takes the sky that is current now (LLEnvironment::update(), once per display(), after the sky has been moved on
    // for the frame and before its uniforms are made from it): the factors and the exposure ratio of the frame. A call
    // with the frameNumber of the one before (when that one took the sky) does nothing. (A snapshot's tiles are
    // display() calls too: frameFromEnvironment() gives them no time, the exposure stays where it is.)
    // With the switch off, or under a sky with no illuminances, it forgets the exposure (the classic picture at once; the
    // next keyed sky starts at its target). A neutral sky (the classic sky, a shot with no post-processing, a HDRI sky)
    // makes every factor 1 while it lasts and keeps the exposure as it was for HOLD_SECONDS, then forgets it.
    void frame(const FrameInput& input);

    // frame() for the sky the environment shows now (LLEnvironment): its illuminances (the land's only when
    // other people's weather is allowed), which lights are up, the sun's height, and whether the sky is neutral (the
    // classic sky, no post-processing, a HDRI sky). Called from LLEnvironment::update() (see frame()).
    void frameFromEnvironment();

    // Whether the factors of this frame are the real ones (the switch is on, the sky is not neutral, and no
    // NeutralScope is open).
    bool active();

    // The factor of each light's value, and the ratio the tone mapping multiplies the exposure by. 1 when not
    // active(). While the sun is down the sun's factor and the moon's are both the main light's (the moon's own at night, going to the
    // sun's over the twilight band below the horizon, so the light does not jump when the shaders swap the sun for the moon; the cloud
    // shader and the haze take the sun's colour at night too); by day the sun's own factor, and the moon's is the sun's.
    // WHERE they go: on the LINEAR light, after the shaders made the sRGB colours linear (plus_light_factors: the main light's and the
    // ambient light's factor minus 1, which atmosphericsFuncs.glsl, atmosphericsF.glsl, hazeF.glsl, softenLightF.glsl and waterF.glsl
    // multiply by). Not on the sRGB colours (the 2.2th power), so the uniforms of the colours are the classic ones. The users here that
    // take a colour and make it linear themselves (atmosphere, rain, skin fill, volumetric, ssgi) multiply their linear result.
    double sunFactor();
    double moonFactor();
    double ambientFactor();
    double exposureRatio();

    // The factor of the light that is the main one now: the sun's when it is up (the shaders take the sun whenever it is up), else the
    // moon's (moonFactor()). For a feature that takes the sun's or the moon's light from the sky or from the pipeline (a share of it): the
    // world is lit by the colour times this factor, and so must it be. 1 when not active.
    double lightFactor(bool sunUp);

    // Whether the local lights are in candela and fall off by the inverse square: the sky gives illuminances and the
    // factors are in use (the same as flatExposure()). The shaders' physical_light is this.
    bool physicalLight();

    // What the colour of every local light (the legacy strength) is multiplied by: PlusPhysicalLightCd over the
    // main light's reference (physmath.h refDominant: by the sun's height, mixed over the twilight band) when
    // physicalLight(), else 1.
    double lightColorScale();

    // Whether the sky gives illuminances and the factors are in use: the dynamic exposure (the exposure map)
    // is then kept at 1, as the ratio does its work. False for a sky with no illuminances: nothing changes (the
    // exposure compensation works under a sky that gives illuminances only, so that the picture is the classic one).
    bool flatExposure();

    // The lowest value plus::effectiveExposure() takes (RenderExposure's 0.5 at the lowest ratio): what a
    // feature that divides by it must not go under.
    constexpr double MIN_EFFECTIVE_EXPOSURE = 0.5 * MIN_FACTOR;

    // For a place that draws with the sky's uniforms but is not the picture of the world (the material
    // preview window): every factor is 1 while it is open. Nests.
    class NeutralScope
    {
    public:
        NeutralScope();
        ~NeutralScope();
        NeutralScope(const NeutralScope&) = delete;
        NeutralScope& operator=(const NeutralScope&) = delete;
    };
}

#endif // PLUS_PHYSLIGHT_H
