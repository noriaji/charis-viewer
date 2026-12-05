/**
 * @file llvksnow.h
 * @brief Snow with a real height (research/403, stage 1) recorded directly in
 *        Vulkan.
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

#ifndef LL_LLVKSNOW_H
#define LL_LLVKSNOW_H

// The passes of llrhisnow.h (research/403 sections 4.2 to 4.5) as native fullscreen
// passes (llvkfullscreen) into the framebuffers the viewer binds, and the snow's mesh
// into the G-buffer.
namespace LLVKSnow
{
    // GLSL: where the snow's top is (LLRHI::SnowTop): snowBaseFetch (the base T's height from its texture:
    // the land, a roof, a floor; the seed, ring and mesh passes reach it only through their own snowBaseAt,
    // research/424-s1.md section 8), snowRingVertex, snowInnerBox (where a ring leaves its cells to the finer one) and
    // snowTopHeightAt (the snow's height at a point from the finest ring that holds it), with the constants
    // they need. Functions of their arguments only (no uniforms): the snow's seed, ring and mesh passes and
    // the wet look's compute pass (a pixel under the top is snow) read the top the same way. Needs
    // `#version 450` before it.
    extern const char* const TOP_GLSL;

    // GLSL: the snow's height by the world's noise, shared by the ring pass and the far shell (llvksnowshell): the
    // swell (swellAt) and a thin cover's patches (snowPatches). Needs LLVKWetLook::SNOW_NOISE_GLSL (which
    // holds the SNOW_* constants too) in front of it.
    extern const char* const SHAPE_GLSL;

    // GLSL of the mesh (research/403 4.5): the uniform block both stages share, and the fragment stage (the
    // far shell's too: the same white PBR surface). The fragment stage is, in this order: `#version 450`,
    // `#define COLOR_COUNT n` (3 to 5), MESH_BLOCK_GLSL (the body reads u.view and u.params), MESH_FRAGMENT_HEAD_GLSL,
    // LLVKWetLook::SNOW_NOISE_GLSL, SNOW_LOOK_GLSL, MESH_FRAGMENT_BODY_GLSL.
    extern const char* const MESH_BLOCK_GLSL;
    extern const char* const MESH_FRAGMENT_HEAD_GLSL;
    extern const char* const MESH_FRAGMENT_BODY_GLSL;

    // The ring pass's and mesh's base (snowBaseAt, snowBaseTexelAt, snowBaseSlope: needs the pass's `base_map` and
    // SNOW_BASE_BOX in front of it): what the ray's stages (llvksnowray) share with the mesh.
    const char* baseGlsl();

    // Installs LLRHI::sSnowCover and the other passes (unless LLRHI_SNOW_HEIGHT=0). The pipelines are
    // made at each pass's first use.
    void install();
}

#endif // LL_LLVKSNOW_H
