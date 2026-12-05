/**
 * @file class3\deferred\pointShadowV.glsl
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

// plus/pointshadow (research/188): pointLightV for the point lights that have a shadow, drawn one by one
// (their own program: the batched light program's vertex shader is rewritten by the backend). The box of
// the light as pointLightV draws it, or, with PLUS_POINT_FULLSCREEN (the camera is inside the box), a
// full-screen triangle whose `center` is already in view space.

uniform mat4 modelview_projection_matrix;
uniform mat4 modelview_matrix;

in vec3 position;

uniform vec3 center;
uniform float size;

out vec4 vary_fragcoord;
out vec3 trans_center;

void main()
{
#ifdef PLUS_POINT_FULLSCREEN
    vec4 pos = vec4(position.xyz, 1.0);
    vary_fragcoord = pos;
    trans_center = center;
    gl_Position = pos;
#else
    vec3 p = position*size+center;
    vec4 pos = modelview_projection_matrix * vec4(p.xyz, 1.0);
    vary_fragcoord = pos;
    trans_center = (modelview_matrix*vec4(center.xyz, 1.0)).xyz;
    gl_Position = pos;
#endif
}
