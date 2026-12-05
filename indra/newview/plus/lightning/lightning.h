/**
 * @file lightning.h
 * @brief Lightning while it rains: a stroke scheduler (lightningcore.h), its flash on the sky, the clouds
 *        and (a little) the scene, and the thunder queue the thunder's branch reads (research/401).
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

#ifndef PLUS_LIGHTNING_H
#define PLUS_LIGHTNING_H

#include "lightningcore.h"

#include "stdtypes.h"

class LLGLSLShader;
class LLSettingsSky;

// Settings (settings_plus.xml):
//   PlusLightning         0 off (the thunder queue is emptied too), 1 distant only, 2 standard, 3 fierce
//   PlusLightningFlash    0 - 1: the flash's strength (0: no flash; the thunder stays)
//   PlusLightningVolume   0 - 1: the thunder's loudness (read by the thunder's branch, not here)
//   PlusLightningInPhoto  flashes also in the photo screen and the poser (off: none there)
//
// The rain level it takes from plus::slwx::effective() (a parcel's or the sky's weather) or else PlusRain,
// and none while it snows. Unlike plus/rain, it takes the level also where the rain cannot be drawn (HDR off).
// A stroke needs level 2 or more held for 5 s. The clock is the world's (plus::freeze::worldSeconds()): while the world is frozen there is no lightning. Teleports and the
// logout drop everything, the thunder queue too. Main thread only.
namespace plus::lightning
{
    // Moves the scheduler to now (the world clock). Idempotent for one clock value; every frame, from the
    // drawing (bind, ambientAdd) and from a 0.25 s timer for what is not drawn (the thunder queue). Cheap:
    // with PlusLightning 0 or no rain it does a few comparisons and returns.
    void tick();

    // Sets the plus_lightning* uniforms of the bound sky (skyF.glsl) or cloud (cloudsF.glsl) shader for sky
    // (skyLightningF.glsl). drawn: false where no flash is drawn (a reflection probe's passes, the HDRI sky):
    // the flash is then 0 and the shaders leave the sky as it is. The light is in the sky's units divided by the
    // exposure the tone mapping applies (plus::effectiveExposure()), so the screen shows its strength whatever
    // RenderExposure is. No allocation.
    void bind(LLGLSLShader& shader, const LLSettingsSky& sky, bool drawn);

    // A reflection probe is being drawn (gCubeSnapshot, but not one of the planar passes, which are drawn again
    // within a few frames: the water mirror every PlusWaterMirrorRate, a mirror every RenderHeroProbeUpdateRate;
    // the flash stays in them only until then): the flash must not be in a probe, or it would stay there after
    // it is over.
    bool inProbePass();

    // What the flash adds to the scene's ambient light this frame, in the units of the ambient colour the
    // sky hands the shaders (the sky's values as they are: sRGB under a classic sky, linear otherwise; the
    // difference is small at this size): 0 without a flash. Small, held back by day, and divided by the
    // exposure the tone mapping applies (plus::effectiveExposure()) so that it shows about the same on the
    // screen. For LLSettingsVOSky::applySpecial (not in a reflection probe's pass, nor under the HDRI sky: the
    // caller leaves it out). The same ambient colour is also read by the sky's and the clouds' own shaders, so
    // the sky and the clouds get this a second time; at most 0.12 at exposure 1 (0.24 at 0.5), much less than the flash itself.
    F32 ambientAdd(const LLSettingsSky& sky);

    // The thunder queue (core::Core): what is due now, if any. For the thunder's branch (lightning-sound):
    // it plays it or drops it (muted, no sound); nothing else takes from the queue. False when none is due.
    // Its terms: PlusLightning 0 empties the queue (nothing to play whatever the reader looks at); thunder
    // more than THUNDER_STALE_SECONDS (3 s) past its time is dropped when asked for (a long frame or a frozen
    // clock does not make a crowd); a teleport and the logout empty it.
    bool popDueThunder(core::Thunder& out);

    // How many are waiting (for logs and a test of the reading side).
    std::size_t pendingThunder();
}

#endif // PLUS_LIGHTNING_H
