/**
 * @file llvkwetlook.h
 * @brief Wet look (wet ground and puddles) recorded directly in Vulkan.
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

#ifndef LL_LLVKWETLOOK_H
#define LL_LLVKWETLOOK_H

// The passes of llrhiwetlook.h (research/120 section 6) as native fullscreen
// passes (llvkfullscreen) writing three or four colour attachments at once,
// on the GL framebuffers the viewer binds; they may test the avatar mark in
// the stencil.
namespace LLVKWetLook
{
    // GLSL: the snow's noise (WORLD_PERIOD, hash, wrapCell, the snow noise's constants, gradientAt,
    // gradientNoise, snowOctave, snowNoise(world)), written once: the wet look paints the snow with it and
    // plus/snow's ring pass (llvksnow.cpp) shapes the snow's heights by it. Needs `#version 450` before it.
    extern const char* const SNOW_NOISE_GLSL;

    // GLSL: the snow's look (research/403 section 4.5): its PBR material (SNOW_ALBEDO, SNOW_ROUGHNESS), the
    // faces it settles on (SNOW_FLAT_LOW, SNOW_FLAT_HIGH), and the G-buffer's normal encoding
    // (encodeNormal). (The glints are not here: the wet look's compute pass works them out, research/420.) The wet look's paint and the
    // snow's mesh (llvksnow.cpp) both use it, so the two look the same. After SNOW_NOISE_GLSL.
    extern const char* const SNOW_LOOK_GLSL;

    // Installs LLRHI::sWetLookCompute and sWetLookWriteBack (unless
    // LLRHI_WET_LOOK=0). The pipelines are made at the first pass.
    void install();
}

#endif // LL_LLVKWETLOOK_H
