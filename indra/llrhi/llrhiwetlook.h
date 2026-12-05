/**
 * @file llrhiwetlook.h
 * @brief Wet look (wet ground and puddles): what the viewer hands the
 *        backend.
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

#ifndef LL_LLRHIWETLOOK_H
#define LL_LLRHIWETLOOK_H

#include "stdtypes.h"

#include "llrhirain.h"
#include "llrhisnow.h"

// Research/120 section 6 (stage 1 of the rain). Between the G-buffer pass
// and the lighting, the viewer (plus/wetlook) makes the G-buffer wet, so the
// official lighting (sun, local lights, reflection probes) lights the wet
// surfaces as it lights any other:
//   - the base colour darker and more saturated, by how porous the surface
//     is (rough surfaces soak up water, metals and glossy ones do not);
//   - the roughness lower (PBR), the specular colour and gloss higher
//     (legacy materials);
//   - puddles on flat ground (a low-frequency noise in world space): almost
//     no roughness, no metal, the normal flat with rain ripples on it.
// Surfaces facing up take all of it, walls a share, undersides none, and
// nothing under a roof (the overhead map, llrhirain.h; research/120 section 8).
// A shader cannot read the G-buffer while drawing into it, so it takes two
// passes, each into the GL framebuffer bound when it is called:
//   1. WetLookCompute: the bound target is a copy target with three colour
//      attachments in the G-buffer's first three formats (base colour,
//      specular / ORM, normal), sharing the main view's depth. The wet
//      G-buffer goes there; pixels that are not wet (the sky) are copied.
//   2. WetLookWriteBack: the bound target is the G-buffer itself (three
//      attachments, or four with the emissive one, which is left alone).
//      The copy target's base colour (its red, green and blue: the alpha of
//      the G-buffer is kept; the copy target's own alpha is the snow's glint
//      for the lighting to read), specular and normal are written back,
//      except on the sky (left as it is).
// Both may test the avatar mark (STENCIL_AVATAR, llrhiskinsss.h) so that
// avatars stay dry or take less; a second compute pass on their bare skin
// (STENCIL_AVATAR_SKIN) lays no snow there. While the snow's mesh was drawn
// (llrhisnow.h), the write-back leaves its pixels (STENCIL_SNOW) as the mesh drew them; the compute pass
// goes through them while the snow's glints are worked out (research/420: the alpha it writes there is the
// mesh's glint, the rest it draws there is never written back), and skips them otherwise.
// Projection values are GL's (column-major, eye space looking down -z).
namespace LLRHI
{
    // The world offset in WetLookCompute::eye_to_world is the global position
    // of the agent frame wrapped at this (m): the puddle noise repeats with it,
    // so it stays put across regions and keeps its precision.
    constexpr F32 WET_LOOK_WORLD_PERIOD = 4096.f;
    // WetLookCompute::time wraps at this (s): the rain drops' life (1.6 s) divides it
    // whole (WET_LOOK_RIPPLE_CYCLES times), and the shader counts its cycles modulo that, so the wrap shows nothing.
    // The shader takes both from here (LLVKWetLook's rippleConstants()); a life that does not divide the period fails to compile.
    constexpr F32 WET_LOOK_TIME_PERIOD = 1000.f;
    constexpr F32 WET_LOOK_RIPPLE_LIFE = 1.6f;
    constexpr U32 WET_LOOK_RIPPLE_CYCLES = static_cast<U32>(WET_LOOK_TIME_PERIOD / WET_LOOK_RIPPLE_LIFE + 0.5f);
    // WetLookCompute::ripple_rate when none is given: how dense the rain drops are
    // (drops per square metre and cycle: 1.5 times this squared, at most 24; it never changes how fast the rings spread).
    constexpr F32 WET_LOOK_RIPPLE_RATE = 0.8f;
    // WetLookCompute::water_height without water: below everything.
    constexpr F32 WET_LOOK_NO_WATER = -1.0e6f;
    // The snow's glints' grid (research/420): the finest level has WET_LOOK_GLINT_CELLS cells per metre, each of the
    // WET_LOOK_GLINT_LEVELS levels is twice the size of the one before. The wet look's shader takes these two numbers from here
    // (SNOW_GLINT_CELLS, SNOW_GLINT_LEVELS are written into its source from them). The glints' origin is a whole number of
    // coarsest cells (WET_LOOK_GLINT_ORIGIN_CELL m), which divide the world's period whole.
    constexpr F32 WET_LOOK_GLINT_CELLS = 120.f;
    constexpr U32 WET_LOOK_GLINT_LEVELS = 8;
    constexpr F64 WET_LOOK_GLINT_ORIGIN_CELL = (F64)(1u << WET_LOOK_GLINT_LEVELS) / WET_LOOK_GLINT_CELLS;
    static_assert((S32)(WET_LOOK_WORLD_PERIOD * WET_LOOK_GLINT_CELLS) % (1 << WET_LOOK_GLINT_LEVELS) == 0,
                  "the coarsest glint cell must divide the world's period whole");

    // Which pixels a pass draws on (the avatar mark in the main view's stencil, and the snow's mesh:
    // STENCIL_SNOW, llrhisnow.h, the mesh's own pixels that the paint leaves alone).
    enum WetLookPixels : U32
    {
        WET_LOOK_EVERYWHERE = 0,        // no stencil test
        WET_LOOK_NOT_AVATARS = 1,       // where STENCIL_AVATAR is clear
        WET_LOOK_AVATARS = 2,           // where it is set
        WET_LOOK_AVATAR_SKIN = 3,       // where STENCIL_AVATAR_SKIN is set (compute only: drawn over an earlier pass)
        WET_LOOK_NOT_SNOW = 4,          // where STENCIL_SNOW is clear
        WET_LOOK_NOT_AVATARS_NOR_SNOW = 5,  // where both STENCIL_AVATAR and STENCIL_SNOW are clear
        WET_LOOK_PIXEL_CHOICES = 6
    };

    struct WetLookCompute
    {
        U32 depth_texture = 0;          // the scene depth (the bound target's own)
        U32 diffuse_texture = 0;        // G-buffer 0: base colour (legacy: sRGB, alpha the fullbright mix; PBR: linear)
        U32 specular_texture = 0;       // G-buffer 1: legacy specular colour and gloss; PBR occlusion, roughness, metallic
        U32 normal_texture = 0;         // G-buffer 2: encoded normal, environment intensity, the G-buffer flag
        F32 inverse_projection[16] = {};
        F32 eye_to_world[16] = {};      // eye space -> world (agent, offset so the puddles stay put across regions)
        F32 up[3] = {};                 // world up in eye space, unit length
        F32 wetness = 0.f;              // 0..1: the water film on surfaces facing up
        F32 soaked = 0.f;               // 0..1: how much of the film is falling rain's (walls take more of it,
                                        // level surfaces get glossier, no dry patches between the puddles)
        F32 water_height = WET_LOOK_NO_WATER;   // world (agent) z of the water: nothing below it is made wet
        F32 darkening = 1.f;            // 0..1: the share of the darkening the film brings (less on avatars)
        F32 puddles = 0.f;              // 0..1: how much of the flat ground is under puddles
        F32 ripples = 0.f;              // the rain ripples' tilt of the puddles' normal (0: still water)
        F32 time = 0.f;                 // s, for the ripples, wrapped at WET_LOOK_TIME_PERIOD
        F32 ripple_rate = WET_LOOK_RIPPLE_RATE;     // drop density (more while it rains)
        F32 puddle_reflect = 0.8f;      // 0..1: how clearly the puddles mirror (darker ground under them, more mirror on legacy materials)
        F32 puddle_wobble = 0.0f;       // 0..1: the puddles' surface wobble (what they mirror wobbles with it)
        F32 wave_offset[4] = {};        // m, 0..WET_LOOK_WORLD_PERIOD: where the wobble's two octaves have drifted to (xy, zw)
        F32 snow = 0.f;                 // 0..1: the snow cover on what is open to the sky (flat surfaces first, then slopes)
        // The snow's glints (research/420): the copy target's base colour alpha is how much each pixel glints now
        // (square-rooted, 0..1; every pixel the pass draws gets one, 0 where nothing glints), for the lighting to add
        // the light of. glint_cell_pixels 0: not worked out (alpha 0 everywhere).
        F32 glint_cell_pixels = 0.f;    // how big a grain's cell is on the screen, in pixels (more: fewer glints; 3.5..7 of the settings)
        F32 ripple_scale = 1.f;         // window pixels per pixel of this target (a snapshot's): the rain's rings fade at the distance the window's pixels would
        F32 glint_scale = 1.f;          // window pixels per pixel of this target (a snapshot's: its glints come out as the window's, a little bigger)
        F32 glint_light[3] = {};        // the sun's (or the moon's) direction in eye space, towards it (a unit vector)
        // The glints' own origin (a float of the world's xy is half a millimetre coarse at 4000 m): the eye's world xy
        // (eye_to_world's translation, wrapped, in double) is cut into glint_origin whole cells of WET_LOOK_GLINT_ORIGIN_CELL m
        // and glint_local metres (the rest, 0 to a cell).
        F32 glint_origin[2] = {};       // whole numbers
        F32 glint_local[2] = {};        // m
        RainOverhead overhead;          // to_map from eye space; no map: everything is open to the sky
        // The snow's top while its mesh was drawn this frame (atlas 0: none): a pixel under it is snow (the
        // camera in the snow). snow_offset: what eye_to_world adds to agent x, y (its wrapped offset).
        SnowTop snow_top;
        F32 snow_offset[2] = {};
        WetLookPixels pixels = WET_LOOK_EVERYWHERE;
    };

    struct WetLookWriteBack
    {
        U32 diffuse_texture = 0;        // WetLookCompute's target, attachment 0
        U32 specular_texture = 0;       // attachment 1
        U32 normal_texture = 0;         // attachment 2
        // Where the write-back writes: a part of what the compute pass drew (it may have drawn the snow's mesh's
        // pixels too): everywhere, not on avatars, or either but the snow's mesh (not WET_LOOK_AVATARS or
        // WET_LOOK_AVATAR_SKIN alone).
        WetLookPixels pixels = WET_LOOK_EVERYWHERE;
    };

    // On unless LLRHI_WET_LOOK=0 (a switch for tests: the passes are then
    // never recorded). The viewer's setting (PlusWetLook, off by default)
    // decides whether they run.
    extern bool sWetLook;

    // Set by the Vulkan backend. Each records its pass into the bound draw
    // framebuffer; false when it could not (nothing recorded).
    extern bool (*sWetLookCompute)(const WetLookCompute& pass);
    extern bool (*sWetLookWriteBack)(const WetLookWriteBack& pass);
}

#endif // LL_LLRHIWETLOOK_H
