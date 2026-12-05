/**
 * @file skyLightningF.glsl
 * @brief The lightning's flash on the sky and the clouds (plus/lightning, research/401), shared by both.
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

// Linked into the WindLight sky (skyF.glsl) and the clouds (cloudsF.glsl, 2D and VOLUMETRIC) by
// llviewershadermgr.cpp, as skyRainbowF.glsl is. Both add the same flash to what they write
// (plusLightningOver): light in absolute (linear) units, so that it shows by night and is small beside the
// day's sky. plus/lightning hands it the strength already worked out (the flash's level, the setting, the
// cap, the day's share) and the stroke's direction; it is 0 while there is no flash, and the shaders then
// leave what they write as it is.

uniform vec4 plus_lightning;            // x: the flash's light (linear; 0: none), yzw: the stroke's direction (unit, the sky's frame)
uniform float plus_lightning_ceiling;   // "no post": the most a channel's linear light may reach (1 on the screen); 0: no ceiling

vec3 srgb_to_linear(vec3 c);
vec3 plusToSrgb(vec3 c);

// shown: what the sky (or a cloud) writes (sRGB, after skyF.glsl's * 2); view_dir: its rel_pos_norm;
// gain: 1 for the sky, more for the clouds (lit from within). Returns it with the flash added; as it is
// while plus_lightning.x is 0.
vec3 plusLightningOver(vec3 shown, vec3 view_dir, float gain)
{
    if (plus_lightning.x <= 0.0)
    {
        return shown;
    }
    float len = length(view_dir);
    vec3 v = len > 1e-6 ? view_dir / len : vec3(0.0, 1.0, 0.0);
    // sheet lightning: all the sky lit, the stroke's side more (a lobe towards it), the low sky more than the zenith
    float toward = max(dot(v, plus_lightning.yzw), 0.0);
    float shape = (0.45 + 0.55 * toward * toward * toward) * (1.0 - 0.35 * clamp(v.y, 0.0, 1.0));
    vec3 add = (plus_lightning.x * gain * shape) * vec3(0.80, 0.88, 1.0);
    vec3 sky = srgb_to_linear(max(shown, vec3(0.0)));
    if (plus_lightning_ceiling > 0.0)
    {
        add = min(add, max(vec3(plus_lightning_ceiling) - sky, vec3(0.0)));
    }
    return plusToSrgb(sky + add);
}
