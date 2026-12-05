/**
 * @file pointshadow.h
 * @brief Shadows for the nearest point lights (PlusPointShadows, research/188
 *        in the sl-viewer repository).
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

#ifndef PLUS_POINTSHADOW_H
#define PLUS_POINTSHADOW_H

#include "stdtypes.h"

#include "glm/mat4x4.hpp"

class LLCamera;
class LLDrawable;
class LLGLSLShader;
class LLRenderTarget;

// The official deferred renderer gives the sun and two projectors a shadow;
// every other local light shines through walls. With PlusPointShadows = N the
// N most important point lights of the main view (not projectors, not lights
// worn on an avatar) each get a shadow: six square depth maps (one per cube
// face, 92 degrees wide so the seams overlap) drawn from the light with the
// shadow casters of renderShadow, and read by the light's own draw (the
// deferred point light program with PLUS_POINT_SHADOW; the lights without a
// slot go through the official batched draw as before).
//
// Per frame, main thread, all of it between generateSunShadow's projector
// shadows and renderDeferredLighting's local lights:
//   generate()   choose the slots from the candidates, draw the faces. A slot
//                is "live" from the generate() that drew it to the next one
//                (a snapshot that ran none reads the last view's maps; the
//                face matrices are agent space). With shadows off, or in a
//                probe face, slotOf() says -1 and every light is lit the old way.
//   slotOf()     lighting: the live slot of a light, or -1.
//   bindSlot()   lighting: the six face maps and the uniforms for one slot.
// Off (setting 0, shadow detail below 2, no program): generate() frees the
// maps and returns; the lighting sees no slot.
//
// Stage S2 of research/188 (no cache: every face of every slot is drawn each
// frame; S3 draws only what changed).
namespace plus::pointshadow
{
    constexpr U32 MAX_SLOTS = 8;
    constexpr U32 FACES = 6;

    // One point light the main view could shadow, read by the pipeline.
    struct Candidate
    {
        LLDrawable* drawable = nullptr;
        F32 center[3] = { 0.f, 0.f, 0.f };  // agent space
        F32 size = 0.f;                      // the light's radius as the point light shader reads it
        F32 brightness = 0.f;                // the light's colour length (a dim light is not worth a slot)
        F32 owner_radius = 0.f;              // what encloses the light's own prim (half its scale, the sheared-prim bound of the official limit)
    };

    // The slots wanted: PlusPointShadows clamped to 0..2 (ENABLED_SLOTS in the .cpp, until the maps are kept between frames; MAX_SLOTS is the room made), 0 when
    // shadows are below "Sun/Moon + Projectors" or the programs are missing.
    U32 wantedSlots();

    // The two programs (box and full-screen) built, set by the shader manager.
    void setProgramsReady(bool ready);
    bool programsReady();

    // Choose the slots from `candidates` (the main camera's frustum test is the
    // caller's) and draw their faces.
    void generate(LLCamera& camera, const Candidate* candidates, U32 count);

    // Free the maps and forget the slots (setting off, shadows off, GL buffers
    // released). Cheap when there is nothing.
    void release();

    // The lighting pass asks once before its light loop: some slot is live (and the setting and
    // shadow detail still allow it). False: skip slotOf() for every light.
    bool anyLive();

    // The live slot of a light for this frame's lighting, or -1. Ask anyLive() first.
    S32 slotOf(const LLDrawable* drawable);

    // A drawable is leaving the world (LLPipeline::unlinkDrawable): its slot, if any, lets go of it.
    void forget(const LLDrawable* drawable);

    // The lights the lighting pass drew apart because they have a slot, in the
    // order it met them: beginLights() at the start of the local light loop,
    // addLight() for each, queuedLights() when the pass draws them. At most one
    // per slot.
    struct LitLight
    {
        S32 slot = -1;
        F32 center[3] = { 0.f, 0.f, 0.f };  // agent space
        F32 size = 0.f;
        F32 color[3] = { 0.f, 0.f, 0.f };   // linear, light scale applied
        F32 falloff = 0.f;
    };
    void beginLights();
    void addLight(const LitLight& light);
    const LitLight* queuedLights(U32& count);

    // Binds slot's six face maps to the program's shadow map samplers and
    // sets the program's plus_ps_* uniforms.
    void bindSlot(LLGLSLShader& shader, S32 slot);

    // The six face maps of a live slot, for the pass that samples them.
    LLRenderTarget* faceTarget(S32 slot, U32 face);
}

#endif // PLUS_POINTSHADOW_H
