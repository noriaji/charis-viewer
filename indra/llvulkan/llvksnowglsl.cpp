/**
 * @file llvksnowglsl.cpp
 * @brief GLSL the snow's passes share (research/421 4.2): the height's swell and patches, and
 *        the mesh's block and fragment stage (the far shell's fragment stage is the mesh's).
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

#include "linden_common.h"

#include "llvksnow.h"

// Needs, in front of it: LLVKWetLook::SNOW_NOISE_GLSL (snowOctave and the SNOW_* constants), and `#version 450`.
const char* const LLVKSnow::SHAPE_GLSL = R"GLSL(
// The heights' gentle swell: one octave of long waves (cells SHAPE_CELL m, about 7 m across, dividing the
// world's period), its value (mostly -0.4..0.4) times SHAPE_SWING, at most SHAPE_SWING / 2 either way: the
// height mostly within +-12 %, at most +-15 %.
const float SHAPE_CELL = 16.0;
const float SHAPE_SWING = 0.3;
// The patches of a thin cover come in over twice the paint's edge: softer sides than the paint's outline.
const float PATCH_EDGE_SCALE = 2.0;
// The paint's noise without its small octave, 0..1 around 0.5: where a thin cover's patches lie (the paint's
// own outline, so the mesh rises where the paint is white).
float patchNoise(vec2 world)
{
    vec3 sum = SNOW_LARGE_SHARE * snowOctave(world, SNOW_CELL_LARGE, SNOW_TURN_LARGE, 3u) +
               SNOW_MID_SHARE * snowOctave(world, SNOW_CELL_MID, SNOW_TURN_MID, 4u);
    return clamp(0.5 + SNOW_NOISE_CONTRAST * sum.x, 0.0, 1.0);
}

// The height's share by the swell, around 1.
float swellAt(vec2 world)
{
    return 1.0 + SHAPE_SWING * clamp(snowOctave(world, SHAPE_CELL, SNOW_TURN_LARGE, 8u).x, -0.5, 0.5);
}

// The height's share by a thin cover's patches (0..1): the paint's outline, softer by PATCH_EDGE_SCALE.
float snowPatches(vec2 world, float cover)
{
    float ragged = SNOW_RAGGED * smoothstep(0.0, 0.2, cover);
    return smoothstep(0.0, SNOW_EDGE * PATCH_EDGE_SCALE, cover * SNOW_THICKNESS - (1.0 - patchNoise(world)) * ragged);
}

)GLSL";

// Mesh (section 4.5): the rings' cells as two triangles each (six vertices a cell, no vertex or index buffer:
// gl_VertexIndex says which), then the seams' skirts (two triangles an edge), the ring atlas's heights over the
// land, into the G-buffer. Both stages share the block.
const char* const LLVKSnow::MESH_BLOCK_GLSL = R"GLSL(
layout(std140, set = 0, binding = 0) uniform SnowMesh
{
    mat4 view;                  // agent -> eye
    mat4 view_proj;             // agent -> clip
    vec4 ring[3];               // xy: the vertex (0, 0)'s agent x, y, z: the cell (m), w: cells across
    vec4 base_box;              // the base T's box
    vec4 params;                // xy: agent -> world xy for the noise, z: 1 to tint by height (LLRHI_SNOW_MESH_TINT, a diagnostic),
                                // w: 1 when the base T takes in what stands on the land (PlusSnowOnObjects: the sink inside it capped)
    vec4 ray;                   // x: the side of the boxes the rings are drawn in by rays, 0 when the mesh draws them; y: how many of the rings (finest first) the rays draw (llvksnowray)
} u;
)GLSL";

// The fragment stage, with COLOR_COUNT (3, 4 or 5) defined in front: the G-buffer's attachments (base colour,
// ORM, normal; the emissive one; the motion vectors). Snow is a PBR surface: white, matte, no metal, no
// light of its own; it does not move (the motion pass fills the camera's motion in).
const char* const LLVKSnow::MESH_FRAGMENT_HEAD_GLSL = R"GLSL(
#ifdef SNOW_RAY
// The rings by rays (llvksnowray): the fragment stage works these out itself, from the ray's hit.
vec3 vary_eye;
vec2 vary_world;
vec3 vary_normal;
float vary_height;
bool ray_inside;       // the eye is in the snow (the ray starts in it)
#else
layout(location = 0) in vec3 vary_eye;
layout(location = 1) in vec2 vary_world;
layout(location = 2) in vec3 vary_normal;
layout(location = 3) in float vary_height;
#endif

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) out vec4 out_normal;
#if COLOR_COUNT >= 4
layout(location = 3) out vec4 out_emissive;
#endif
#if COLOR_COUNT >= 5
layout(location = 4) out vec4 out_motion;
#endif
)GLSL";

const char* const LLVKSnow::MESH_FRAGMENT_BODY_GLSL = R"GLSL(
const float FLAG_HAS_PBR = 0.67;        // llshadermgr.cpp: GBUFFER_FLAG_HAS_PBR
// The small octave of the snow's noise (the paint's third, left out of the heights): bumps this high (m) in
// the normal only, fading out from SMALL_BUMP_NEAR to SMALL_BUMP_FAR m (it would shimmer further off), the
// slope it adds at most SMALL_BUMP_TILT_MAX.
const float SMALL_BUMP = 0.02;
const float SMALL_BUMP_NEAR = 8.0;
const float SMALL_BUMP_FAR = 20.0;
const float SMALL_BUMP_TILT_MAX = 0.2;

// Whether the triangle is seen from under the snow's top (the camera in the snow): the face's own normal (from
// the position's screen derivatives, turned towards the eye) against the top's upward normal. When the face is
// too small for its derivatives, by the eye's side of the top.
bool seenFromBelow(vec3 pos, vec3 top_up)
{
    vec3 face = cross(dFdx(pos), dFdy(pos));
    if (dot(face, face) < 1e-20)
    {
        return dot(top_up, pos) > 0.0;
    }
    if (dot(face, pos) > 0.0)
    {
        face = -face;
    }
    return dot(face, top_up) < 0.0;
}

void main()
{
#ifdef SNOW_SHELL
    if (shellDrop())        // the far shell's (llvksnowshell.cpp): what is under the thinnest layer, and the bare paint
    {
        discard;
    }
#endif
    mat3 to_eye = mat3(u.view);
    vec3 up = normalize(to_eye[2]);
    vec3 pos = vary_eye;
    float depth = length(pos);
    vec3 top_world = normalize(vary_normal);
    vec3 n;
#ifdef SNOW_RAY
    bool below = ray_inside;
#else
    bool below = seenFromBelow(pos, normalize(to_eye * top_world));
#endif
    if (below)
    {
        // The underside: lit as the wet look lights what lies buried (straight up, plain white: no bumps; the
        // wet look's glints gate on the eye being on the normal's side, so none here), so that being in the snow is all one white.
        n = up;
    }
    else
    {
#ifdef SNOW_SHELL
        vec2 slope = vec2(0.0);     // the far shell stands past SMALL_BUMP_FAR, where the bumps are gone (the factor below is 0)
#else
        vec2 slope = snowOctave(vary_world, SNOW_CELL_SMALL, SNOW_TURN_SMALL, 5u).yz * SMALL_BUMP *
                     (1.0 - smoothstep(SMALL_BUMP_NEAR, SMALL_BUMP_FAR, depth));
        float tilt = length(slope);
        if (tilt > SMALL_BUMP_TILT_MAX)
        {
            slope *= SMALL_BUMP_TILT_MAX / tilt;
        }
#endif
        n = normalize(to_eye * normalize(top_world + vec3(-slope, 0.0)));
    }
    // (No glints here: the wet look's paint works out how much each pixel glints, on the mesh's pixels too, and the
    // lighting adds the light, research/420.)
    vec3 albedo = SNOW_ALBEDO;
    if (u.params.z > 0.5)
    {
        // Diagnostic: red at the land, yellow 0.3 m over it (below the land, dark red).
        albedo = mix(vec3(1.0, 0.0, 0.0), vec3(1.0, 1.0, 0.0), clamp(vary_height / 0.3, 0.0, 1.0));
#ifdef SNOW_SHELL
        albedo = albedo.bgr;    // the far shell's: blue to cyan
#endif
    }
    out_diffuse = vec4(albedo, 0.0);
    out_specular = vec4(1.0, SNOW_ROUGHNESS, 0.0, 0.0);   // occlusion, roughness, metal
    out_normal = vec4(encodeNormal(n), 0.0, FLAG_HAS_PBR);
#if COLOR_COUNT >= 4
    out_emissive = vec4(0.0);
#endif
#if COLOR_COUNT >= 5
    out_motion = vec4(0.0);
#endif
}
)GLSL";
