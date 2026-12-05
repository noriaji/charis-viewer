/**
 * @file bumpF.glsl
 *
 * $LicenseInfo:firstyear=2007&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2007, Linden Research, Inc.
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
 *
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

/*[EXTRA_CODE_HERE]*/

#if defined(HAS_MOTION) // <plus> tu-motion-v1: frag_data[4] the motion vectors (research/373, llrhimotion.h)
out vec4 frag_data[5];
#else // </plus>
out vec4 frag_data[4];
#endif // <plus> tu-motion-v1 </plus>

uniform float minimum_alpha;
uniform sampler2D diffuseMap;
uniform sampler2D bumpMap;

in vec3 vary_mat0;
in vec3 vary_mat1;
in vec3 vary_mat2;

in vec4 vertex_color;
in vec2 vary_texcoord0;
in vec3 vary_position;

void mirrorClip(vec3 pos);
// <plus> plus/materialize (research/256): set by name, all 0 unless a band
// is drawn; the helpers are in globalF.glsl
uniform vec4 materialize_plane;
uniform vec4 materialize_params;
uniform vec4 materialize_color;
void materializeClip(vec3 pos, vec4 plane, vec4 params);
vec4 materializeEdge(vec3 pos, vec4 plane, vec4 params, vec3 color);
uniform vec3  plus_light_factors; // physlight (research/416 s31): x: the ambient light's factor - 1, y: the main light's factor - 1 (0, 0: the classic picture; an unset uniform is that too)
vec4 materializeLegacyAlbedo(vec4 albedo, vec4 edge);
// </plus>
vec4 encodeNormal(vec3 n, float env, float gbuffer_flag);

void main()
{
    mirrorClip(vary_position);
    materializeClip(vary_position, materialize_plane, materialize_params); // <plus> plus/materialize (research/256) </plus>

    vec4 col = texture(diffuseMap, vary_texcoord0.xy);

    if(col.a < minimum_alpha)
    {
        discard;
    }
    col *= vertex_color;

    vec3 norm = texture(bumpMap, vary_texcoord0.xy).rgb * 2.0 - 1.0;

    vec3 tnorm = vec3(dot(norm,vary_mat0),
            dot(norm,vary_mat1),
            dot(norm,vary_mat2));

    frag_data[0] = vec4(col.rgb, 0.0);
    frag_data[1] = vertex_color.aaaa; // spec
#if defined(HAS_MOTION) // <plus> tu-motion-v1: no motion of its own, the camera's is filled in after the G-buffer
    frag_data[4] = vec4(0.0);
#endif // </plus>
    //frag_data[1] = vec4(vec3(vertex_color.a), vertex_color.a+(1.0-vertex_color.a)*vertex_color.a); // spec - from former class3 - maybe better, but not so well tested
    vec3 nvn = normalize(tnorm);
    frag_data[2] = encodeNormal(nvn, vertex_color.a, GBUFFER_FLAG_HAS_ATMOS);

#if defined(HAS_EMISSIVE)
    frag_data[3] = vec4(0, 0, 0, 0);
#endif

    // <plus> plus/materialize (research/256): the band's edge (and the wireframe's
    // lines) glows, in the emissive target (softenLightF.glsl adds it to legacy faces) or, without
    // one, as fullbright albedo
    vec4 materialize_edge = materializeEdge(vary_position, materialize_plane, materialize_params, materialize_color.rgb);
    // physlight (research/416 s31): the band is lit on the screen as C++ made it (divided by effectiveExposure(), the ratio in it); the G-buffer's emission is times the main light's factor in softenLightF/pbrBaseLight, so it is divided out here
    materialize_edge.rgb /= 1.0 + plus_light_factors.y;
#if defined(HAS_EMISSIVE)
    frag_data[3].rgb += materialize_edge.rgb;
#else
    frag_data[0] = materializeLegacyAlbedo(frag_data[0], materialize_edge);
#endif
    // </plus>
}
