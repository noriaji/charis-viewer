/**
 * @file class3\deferred\pointShadowUtilF.glsl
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

// plus/pointshadow (research/188): how much of a point light reaches a pixel, from the light's six face maps
// (the cube of depth maps plus/pointshadow draws; shadowMap0..5 are the faces +X -X +Y -Y +Z -Z in agent space).
// Attached to the point light shadow programs only; pointLightF calls it with PLUS_POINT_SHADOW.

#if defined(SUN_SHADOW) && defined(SPOT_SHADOW)

uniform sampler2DShadow shadowMap0;
uniform sampler2DShadow shadowMap1;
uniform sampler2DShadow shadowMap2;
uniform sampler2DShadow shadowMap3;
uniform sampler2DShadow shadowMap4;
uniform sampler2DShadow shadowMap5;

uniform mat4 plus_ps_face[6];   // agent space -> face texture space (x, y, depth in 0..1)
uniform mat4 plus_ps_inv_view;  // this view's space -> agent space
uniform vec4 plus_ps_params;    // x: near (m), y: one texel in metres at 1 m, z: face size in texels, w: fade in (0..1)

// 0: shadowed .. 1: lit. A 5 tap compare: the middle and four diagonal neighbours, each a bilinear compare.
float plusPointFaceRead(sampler2DShadow faceMap, vec3 c, float texel)
{
    float s = textureLod(faceMap, c, 0.0);
    s += textureLod(faceMap, vec3(c.xy + vec2( texel,  texel), c.z), 0.0);
    s += textureLod(faceMap, vec3(c.xy + vec2(-texel,  texel), c.z), 0.0);
    s += textureLod(faceMap, vec3(c.xy + vec2( texel, -texel), c.z), 0.0);
    s += textureLod(faceMap, vec3(c.xy + vec2(-texel, -texel), c.z), 0.0);
    return s * 0.2;
}

// pos: the pixel (view space), n: its normal (view space), lv: pixel to light centre (view space), lightDist: |lv|.
float plusPointShadow(vec3 pos, vec3 n, vec3 lv, float lightDist)
{
    // Next to the light (a lamp shade, a bulb's glass): no shadow, so a light inside a fitting is not dark.
    if (lightDist < plus_ps_params.x)
    {
        return 1.0;
    }

    // The face the pixel is in: the light's axis it is most along, in agent space.
    vec3 d = mat3(plus_ps_inv_view) * (-lv);
    vec3 a = abs(d);
    int face = 0;
    if (a.x >= a.y && a.x >= a.z)
    {
        face = d.x >= 0.0 ? 0 : 1;
    }
    else if (a.y >= a.z)
    {
        face = d.y >= 0.0 ? 2 : 3;
    }
    else
    {
        face = d.z >= 0.0 ? 4 : 5;
    }

    // The pixel moved off its surface, along the normal (more where the light grazes) and toward the light, by a
    // few texels of the map where it is: no map-resolution acne, no leak at contact.
    vec3 L = lv / lightDist;
    float nl = clamp(dot(n, L), 0.0, 1.0);
    float texel_m = plus_ps_params.y * lightDist;
    vec3 p = pos + n * (texel_m * (0.5 + 2.0 * (1.0 - nl))) + L * texel_m;

    vec4 s = plus_ps_face[face] * (plus_ps_inv_view * vec4(p, 1.0));
    if (s.w <= 0.0)
    {
        return 1.0;
    }
    s.xyz /= s.w;
    if (s.z > 1.0)
    {
        return 1.0;
    }
    // The offset can carry the read off the face's edge (the pixel is on the seam): read the face's inside, a
    // texel in, where the next face's 92 degrees overlap says the same thing, not "lit".
    float texel = 1.0 / plus_ps_params.z;
    s.xy = clamp(s.xy, vec2(texel), vec2(1.0 - texel));
    float lit;
    if (face == 0)      lit = plusPointFaceRead(shadowMap0, s.xyz, texel);
    else if (face == 1) lit = plusPointFaceRead(shadowMap1, s.xyz, texel);
    else if (face == 2) lit = plusPointFaceRead(shadowMap2, s.xyz, texel);
    else if (face == 3) lit = plusPointFaceRead(shadowMap3, s.xyz, texel);
    else if (face == 4) lit = plusPointFaceRead(shadowMap4, s.xyz, texel);
    else                lit = plusPointFaceRead(shadowMap5, s.xyz, texel);

    return mix(1.0, lit, plus_ps_params.w);
}

#else

float plusPointShadow(vec3 pos, vec3 n, vec3 lv, float lightDist)
{
    return 1.0;
}

#endif
