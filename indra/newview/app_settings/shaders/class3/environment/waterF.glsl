/**
 * @file waterF.glsl
 *
 * $LicenseInfo:firstyear=2022&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2022, Linden Research, Inc.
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

// class3/environment/waterF.glsl

#define WATER_MINIMAL 1

out vec4 frag_color;

#ifdef HAS_SUN_SHADOW
float sampleDirectionalShadow(vec3 pos, vec3 norm, vec2 pos_screen);
#endif

vec3 scaleSoftClipFragLinear(vec3 l);
void calcAtmosphericVarsLinear(vec3 inPositionEye, vec3 norm, vec3 light_dir, out vec3 sunlit, out vec3 amblit, out vec3 atten, out vec3 additive);
vec4 applyWaterFogViewLinear(vec3 pos, vec4 color);

void mirrorClip(vec3 pos);

// PBR interface
vec2 BRDF(float NoV, float roughness);

void calcDiffuseSpecular(vec3 baseColor, float metallic, inout vec3 diffuseColor, inout vec3 specularColor);

void pbrIbl(vec3 diffuseColor,
    vec3 specularColor,
    vec3 radiance, // radiance map sample
    vec3 irradiance, // irradiance map sample
    float ao,       // ambient occlusion factor
    float nv,       // normal dot view vector
    float perceptualRoughness,
    out vec3 diffuse,
    out vec3 specular);

void pbrPunctual(vec3 diffuseColor, vec3 specularColor,
                    float perceptualRoughness,
                    float metallic,
                    vec3 n, // normal
                    vec3 v, // surface point to camera
                    vec3 l, // surface point to light
                    out float nl,
                    out vec3 diff,
                    out vec3 spec);

vec3 pbrBaseLight(vec3 diffuseColor,
                  vec3 specularColor,
                  float metallic,
                  vec3 pos,
                  vec3 norm,
                  float perceptualRoughness,
                  vec3 light_dir,
                  vec3 sunlit,
                  float scol,
                  vec3 radiance,
                  vec3 irradiance,
                  vec3 colorEmissive,
                  float ao,
                  vec3 additive,
                  vec3 atten);

uniform sampler2D bumpMap;
uniform sampler2D bumpMap2;
uniform float     blend_factor;
#ifdef TRANSPARENT_WATER
uniform sampler2D screenTex;
uniform sampler2D depthMap;
#endif

uniform sampler2D exclusionTex;

uniform int classic_mode;
uniform vec3 plus_light_factors; // <plus> physlight (research/416 s29): x: the ambient light's factor - 1, y: the main light's factor - 1 (0, 0: the classic picture) </plus>
uniform vec3 lightDir;
uniform vec3 specular;
uniform float blurMultiplier;
uniform float refScale;
uniform float kd;
uniform vec3 normScale;
uniform float fresnelScale;
uniform float fresnelOffset;

// <plus> sea (plus/sea, research/402): the ocean swell. Two looping tiles baked once on the CPU
// (plus/sea/seafft.h), RGBA16F in a 2-D array of 64 frames each: R, G the slope dh/dx and dh/dy
// (in the tile's own axes), B the foam source (about 1 where the crests break), A the variance
// of the slope inside the texel (what the mips lose; a pixel that covers many texels is rougher).
// waterV.glsl gives the world's x and y; the tiles are fixed to the world, turned to the swell's
// direction. Nothing moves a vertex: the slopes go into the official waves' normals.
#ifdef PLUS_SEA_SWELL
uniform sampler2DArray plus_sea_swell0;     // the wide tile (256 m at size 1)
uniform sampler2DArray plus_sea_swell1;     // the narrow tile (64 m)
uniform vec4 plusSeaParams;     // x: strength (0: no swell), y: whitecaps, z: debug view (1 slopes, 2 foam source), w: -
uniform vec4 plusSeaFrame;      // x, y: the frame (0..64) of the wide and the narrow tile, z, w: cos and sin of the direction
uniform vec4 plusSeaShift;      // the tiles' shift in metres: xy wide, zw narrow
uniform vec4 plusSeaTile;       // x, y: 1 / the side of the wide and of the narrow tile
uniform vec4 plusSeaFade;       // the distances the wide (xy) and the narrow (zw) tile fade out between
in vec2 vary_sea_xy;

const float PLUS_SEA_REFL_GAIN = 0.3;           // the share of the swell's slope the reflections (mirror, SSR) get
const float PLUS_SEA_NORMSCALE_REF = 2.0;       // the EEP water's normScale (mean) at which the swell has the strength asked for
const float PLUS_SEA_ROUGH_GAIN = 0.5;          // how far the slopes' variance inside a pixel roughens the water
const float PLUS_SEA_FOAM_FROM = 0.35;          // the foam source (x strength) where foam starts ...
const float PLUS_SEA_FOAM_FULL = 0.9;           // ... and where it is full
const float PLUS_SEA_FOAM_MAX = 0.95;           // the foam's colour never goes above this (it does not stick to white under a bright sky)
const float PLUS_SEA_FOAM_ALBEDO = 0.75;        // the foam's colour, as a share of the light (never a white that glows)

// The frame between two of the 64 (the loop closes: 63 goes on to 0).
vec4 plusSeaFetch0(vec2 uv, float frame)
{
    float f0 = floor(frame);
    return mix(texture(plus_sea_swell0, vec3(uv, mod(f0, 64.0))),
               texture(plus_sea_swell0, vec3(uv, mod(f0 + 1.0, 64.0))), frame - f0);
}

vec4 plusSeaFetch1(vec2 uv, float frame)
{
    float f0 = floor(frame);
    return mix(texture(plus_sea_swell1, vec3(uv, mod(f0, 64.0))),
               texture(plus_sea_swell1, vec3(uv, mod(f0 + 1.0, 64.0))), frame - f0);
}
#endif
// </plus>

//bigWave is (refCoord.w, view.w);
in vec4 refCoord;
in vec4 littleWave;
in vec4 view;
in vec3 vary_position;
in vec3 vary_normal;
in vec3 vary_tangent;
in vec3 vary_light_dir;

vec3 BlendNormal(vec3 bump1, vec3 bump2)
{
    vec3 n = mix(bump1, bump2, blend_factor);
    return n;
}

vec3 srgb_to_linear(vec3 col);
vec3 linear_to_srgb(vec3 col);

vec3 atmosLighting(vec3 light);
vec3 scaleSoftClip(vec3 light);
vec3 toneMapNoExposure(vec3 color);

vec3 transform_normal(vec3 vN, vec3 vT, vec3 vB, vec3 vNt)
{
    return normalize(vNt.x * vT + vNt.y * vB + vNt.z * vN);
}

void sampleReflectionProbesWater(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, vec3 amblit_linear);

void sampleReflectionProbes(inout vec3 ambenv, inout vec3 glossenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, bool transparent, vec3 amblit_linear);

void sampleReflectionProbesLegacy(inout vec3 ambenv, inout vec3 glossenv, inout vec3 legacyenv,
        vec2 tc, vec3 pos, vec3 norm, float glossiness, float envIntensity, bool transparent, vec3 amblit);


vec3 getPositionWithNDC(vec3 ndc);

void generateWaveNormals(out vec3 wave1, out vec3 wave2, out vec3 wave3)
{
    // Generate all of our wave normals.
    // We layer these back and forth.

    vec2 bigwave = vec2(refCoord.w, view.w);

    vec3 wave1_a = texture(bumpMap, bigwave).xyz * 2.0 - 1.0;
    vec3 wave2_a = texture(bumpMap, littleWave.xy).xyz * 2.0 - 1.0;
    vec3 wave3_a = texture(bumpMap, littleWave.zw).xyz * 2.0 - 1.0;

    vec3 wave1_b = texture(bumpMap2, bigwave).xyz * 2.0 - 1.0;
    vec3 wave2_b = texture(bumpMap2, littleWave.xy).xyz * 2.0 - 1.0;
    vec3 wave3_b = texture(bumpMap2, littleWave.zw).xyz * 2.0 - 1.0;

    wave1 = BlendNormal(wave1_a, wave1_b);
    wave2 = BlendNormal(wave2_a, wave2_b);
    wave3 = BlendNormal(wave3_a, wave3_b);
}

void calculateFresnelFactors(out vec3 df3, out vec2 df2, vec3 viewVec, vec3 wave1, vec3 wave2, vec3 wave3, vec3 wavef)
{
    // We calculate the fresnel here.
    // We do this by getting the dot product for each sets of waves, and applying scale and offset.

    df3 = max(vec3(0), vec3(
        dot(viewVec, wave1),
        dot(viewVec, (wave2 + wave3) * 0.5),
        dot(viewVec, wave3)
    ) * fresnelScale + fresnelOffset);

    df3 *= df3;

    df2 = max(vec2(0), vec2(
        df3.x + df3.y + df3.z,
        dot(viewVec, wavef) * fresnelScale + fresnelOffset
    ));
}

void main()
{
    mirrorClip(vary_position);

    vec3 vN = vary_normal;
    vec3 vT = vary_tangent;
    vec3 vB = cross(vN, vT);

    vec3 pos = vary_position.xyz;
    float linear_depth = 1 / -pos.z;

    float dist = length(pos.xyz);

    //normalize view vector
    vec3 viewVec = normalize(pos.xyz);

    // Setup our waves.

    vec3 wave1 = vec3(0, 0, 1);
    vec3 wave2 = vec3(0, 0, 1);
    vec3 wave3 = vec3(0, 0, 1);

    generateWaveNormals(wave1, wave2, wave3);

    // <plus> sea (plus/sea, research/402): the swell's slopes added to the three waves (each gets
    // the same, and their mix below weighs the three to 1: the mix's x and y take it in full).
    // Before everything that reads the waves: the fresnel, the light, the reflections.
#ifdef PLUS_SEA_SWELL
    vec2 sea_slope = vec2(0.0);     // the tile's slope in the world's axes (before the gain)
    float sea_foam_src = 0.0;
    float sea_rough = 0.0;
    // strength x the EEP water's normScale link x the low camera's weakening: the swell's gain, and
    // the same for the whitecaps and the foam view (a quiet water set in the EEP, or a view across the
    // water from just above it, gets fewer whitecaps too)
    float sea_scale = 0.0;
    vec2 sea_added = vec2(0.0);     // all that was added to the waves' x and y
    if (plusSeaParams.x > 0.0)
    {
        // the world's x, y in the tile's axes: q = R p (the swell travels along the tile's +x)
        vec2 sea_q = vec2(plusSeaFrame.z * vary_sea_xy.x + plusSeaFrame.w * vary_sea_xy.y,
                         -plusSeaFrame.w * vary_sea_xy.x + plusSeaFrame.z * vary_sea_xy.y);
        float sea_w0 = 1.0 - smoothstep(plusSeaFade.x, plusSeaFade.y, dist);
        float sea_w1 = 1.0 - smoothstep(plusSeaFade.z, plusSeaFade.w, dist);
        vec4 sea_t0 = plusSeaFetch0((sea_q + plusSeaShift.xy) * plusSeaTile.x, plusSeaFrame.x);
        vec4 sea_t1 = plusSeaFetch1((sea_q + plusSeaShift.zw) * plusSeaTile.y, plusSeaFrame.y);
        vec2 sea_g = sea_t0.xy * sea_w0 + sea_t1.xy * sea_w1;
        sea_slope = vec2(plusSeaFrame.z * sea_g.x - plusSeaFrame.w * sea_g.y,
                         plusSeaFrame.w * sea_g.x + plusSeaFrame.z * sea_g.y);
        sea_foam_src = max(sea_t0.z * sea_w0, sea_t1.z * sea_w1);

        // the water's own scale (the EEP "normal scale") and the camera's height over the water
        // (c: the sine of the view's elevation; a low camera sees the far slopes edge on)
        vec3 sea_n_up = normalize(vN);
        vec3 sea_n_t = normalize(vT);
        vec3 sea_n_b = cross(sea_n_up, sea_n_t);
        float sea_c = clamp(-dot(viewVec, sea_n_up), 0.0, 1.0);
        float sea_link = clamp(dot(normScale, vec3(1.0 / 3.0)) / PLUS_SEA_NORMSCALE_REF, 0.0, 2.0);
        sea_scale = plusSeaParams.x * sea_link * mix(0.25, 1.0, smoothstep(0.03, 0.3, sea_c));
        float sea_gain = sea_scale;
        sea_rough = sqrt(sea_t0.w * sea_w0 * sea_w0 + sea_t1.w * sea_w1 * sea_w1) * sea_gain * PLUS_SEA_ROUGH_GAIN;

        // N.V of the water before the swell is added: the fix below is for what the swell turned
        // away, not for the EEP waves' own facing away (that stays as the official water has it)
        vec3 sea_v = vec3(dot(-viewVec, sea_n_t), dot(-viewVec, sea_n_b), sea_c);
        float sea_nv0 = dot(normalize((wave1 + wave2 * 0.4 + wave3 * 0.6) * 0.5), sea_v);

        sea_added = -sea_slope * sea_gain;
        wave1.xy += sea_added;
        wave2.xy += sea_added;
        wave3.xy += sea_added;

        // what the swell turned away from the eye (N.V now under t, t = the smaller of 0.05 and the N.V
        // before the swell) is moved toward the eye's side along the water's up (in the water's own axes,
        // where up is z); the result is positive, not exactly t. Where the official waves faced away
        // themselves (N.V < 0), it goes back only to their own value.
        float sea_t = min(0.05, sea_nv0);
        vec3 sea_sum = (wave1 + wave2 * 0.4 + wave3 * 0.6) * 0.5;
        vec3 sea_n = normalize(sea_sum);
        float sea_nv = dot(sea_n, sea_v);
        if (sea_nv < sea_t)
        {
            vec3 sea_n2 = normalize(sea_n + vec3(0.0, 0.0, (sea_t - sea_nv) / max(sea_c, 0.01)));
            vec2 sea_fix = sea_n2.xy / max(sea_n2.z, 0.05) * sea_sum.z - sea_sum.xy;
            wave1.xy += sea_fix;
            wave2.xy += sea_fix;
            wave3.xy += sea_fix;
            sea_added += sea_fix;
        }
    }
#endif
    // </plus>

    float dmod = sqrt(dist);
    vec2 distort = (refCoord.xy/refCoord.z) * 0.5 + 0.5;

    vec3 wavef = (wave1 + wave2 * 0.4 + wave3 * 0.6) * 0.5;

    vec3 df3 = vec3(0);
    vec2 df2 = vec2(0);

    vec3 sunlit;
    vec3 amblit;
    vec3 additive;
    vec3 atten;
    calcAtmosphericVarsLinear(pos.xyz, wavef, vary_light_dir, sunlit, amblit, additive, atten);

    calculateFresnelFactors(df3, df2, normalize(view.xyz), wave1, wave2, wave3, wavef);

    vec3 waver = wavef*3;

    vec3 up = transform_normal(vN, vT, vB, vec3(0,0,1));
    float vdu = -dot(viewVec, up)*2;

    // <plus> sea (plus/sea, research/402 1.3): the reflections get PLUS_SEA_REFL_GAIN of the swell's slope
#ifdef PLUS_SEA_SWELL
    vec3 wave_refl = wavef;
    wave_refl.xy -= sea_added * (1.0 - PLUS_SEA_REFL_GAIN);
    vec3 wave_ibl = wave_refl * normScale;
#else
    vec3 wave_ibl = wavef * normScale;
#endif
    // </plus>
    wave_ibl.z *= 2.0;
    wave_ibl = transform_normal(vN, vT, vB, normalize(wave_ibl));

    vec3 norm = transform_normal(vN, vT, vB, normalize(wavef));

    vdu = clamp(vdu, 0, 1);
    //wavef.z *= max(vdu*vdu*vdu, 0.1);

    wavef = normalize(wavef);

    //wavef = vec3(0, 0, 1);
    wavef = transform_normal(vN, vT, vB, wavef);

    float dist2 = dist;
    dist = max(dist, 5.0);

    //figure out distortion vector (ripply)
    vec2 distort2 = distort + waver.xy * refScale / max(dmod, 1.0) * 2;

    distort2 = clamp(distort2, vec2(0), vec2(0.999));

    float shadow = 1.0f;

    float water_mask = texture(exclusionTex, distort).r;

#ifdef HAS_SUN_SHADOW
    shadow = sampleDirectionalShadow(pos.xyz, norm.xyz, distort);
#endif

    vec3 sunlit_linear = sunlit;
    float fade = 1;
#ifdef TRANSPARENT_WATER
    float depth = texture(depthMap, distort).r;

    vec3 refPos = getPositionWithNDC(vec3(distort*2.0-vec2(1.0), depth*2.0-1.0));

    // Calculate some distance fade in the water to better assist with refraction blending and reducing the refraction texture's "disconnect".
#ifdef SHORELINE_FADE
    fade = max(0,min(1, (pos.z - refPos.z) / 10));
#else
    fade = 1;
#endif
    fade *= water_mask;
    distort2 = mix(distort, distort2, min(1, fade * 10));
    depth = texture(depthMap, distort2).r;

    refPos = getPositionWithNDC(vec3(distort2 * 2.0 - vec2(1.0), depth * 2.0 - 1.0));

    if (pos.z < refPos.z - 0.05)
    {
        distort2 = distort;
    }

    vec4 fb = texture(screenTex, distort2);

#else
    vec4 fb = applyWaterFogViewLinear(viewVec*2048.0, vec4(vec3(1.0 + plus_light_factors.y), 1.0)); // <plus> physlight (research/416 s31): the background's 1 is the classic picture's: times the main light's factor </plus>

    if (water_mask < 1)
        discard;
#endif

    float metallic = 1.0;
    float perceptualRoughness = blurMultiplier;
    // <plus> sea (plus/sea, research/402): the slopes the mips averaged away are a roughness
#ifdef PLUS_SEA_SWELL
    perceptualRoughness = min(1.0, perceptualRoughness + sea_rough);
#endif
    // </plus>
    float gloss      = 1 - perceptualRoughness;

    vec3  irradiance = vec3(0);
    vec3  radiance  = vec3(0);
    vec3 legacyenv = vec3(0);

    // TODO: Make this an option.
#ifdef WATER_MINIMAL
    sampleReflectionProbesWater(irradiance, radiance, distort2, pos.xyz, wave_ibl.xyz, gloss, amblit);
#elif WATER_MINIMAL_PLUS
    sampleReflectionProbes(irradiance, radiance, distort2, pos.xyz, wave_ibl.xyz, gloss, false, amblit);
#endif

    vec3 diffuseColor = vec3(0);
    vec3 specularColor = vec3(0);
    vec3 specular_linear = srgb_to_linear(specular);
    calcDiffuseSpecular(specular_linear, metallic, diffuseColor, specularColor);

    vec3 v = -normalize(pos.xyz);

    vec3 colorEmissive = vec3(0);
    float ao = 1.0;
    vec3 light_dir = transform_normal(vN, vT, vB, lightDir);

    float NdotV = clamp(abs(dot(norm, v)), 0.001, 1.0);

    float nl = 0;
    vec3 diffPunc = vec3(0);
    vec3 specPunc = vec3(0);

    pbrPunctual(diffuseColor, specularColor, perceptualRoughness, metallic, normalize(wavef+up*max(dist, 32.0)/32.0*(1.0-vdu)), v, normalize(light_dir), nl, diffPunc, specPunc);

    vec3 punctual = clamp(nl * (diffPunc + specPunc), vec3(0), vec3(10)) * sunlit_linear * shadow * atten;
    radiance *= df2.y;
    //radiance = toneMapNoExposure(radiance);
    vec3 color = vec3(0);
    color = mix(fb.rgb, radiance, min(1, df2.x)) + punctual.rgb;

    float water_haze_scale = 4;

    if (classic_mode > 0)
        water_haze_scale = 1;

    // This looks super janky, but we do this to restore water haze in the distance.
    // These values were finagled in to try and bring back some of the distant brightening on legacy water.  Also works reasonably well on PBR skies such as PBR midday.
    // color = mix(color, additive * water_haze_scale, (1 - atten));

    // We shorten the fade here at the shoreline so it doesn't appear too soft from a distance.
    fade *= 60;
    fade = min(1, fade);
    color = mix(fb.rgb, color, fade);

    // <plus> sea (plus/sea, research/402): whitecaps where the swell's crests break. Lit as the water
    // itself is (the punctual light's own terms: the sun with its shadow, the ambient, the air
    // between), with no floor of its own (it does not glow at night), and under the albedo cap.
#ifdef PLUS_SEA_SWELL
#ifdef TRANSPARENT_WATER
    if (plusSeaParams.x > 0.0 && plusSeaParams.y > 0.0)
    {
        float sea_foam = plusSeaParams.y * smoothstep(PLUS_SEA_FOAM_FROM, PLUS_SEA_FOAM_FULL, sea_foam_src * sea_scale);
        // never brighter than PLUS_SEA_FOAM_MAX: under the old sky's light (sunlit and amblit are scaled
        // up there) the lit albedo goes past 1 and the foam would stick to a flat white
        vec3 sea_foam_color = min(vec3(PLUS_SEA_FOAM_ALBEDO) * (sunlit_linear * shadow * clamp(nl, 0.0, 1.0) + amblit) * atten, vec3(PLUS_SEA_FOAM_MAX * (1.0 + plus_light_factors.y))); // physlight (research/416 s30): the cap is in the units of the main light's factor, as frag_color's top is
        color = mix(color, sea_foam_color, sea_foam * water_mask * fade);
    }
#endif
#endif
    // </plus>

    float spec = min(max(max(punctual.r, punctual.g), punctual.b), 0);

    // <plus> sea (plus/sea, research/402 8.1): PlusSeaDebug 1: the tile's slopes as colour (grey: none),
    // 2: the foam source. Shows whether the swell is there at all, before any look at the picture.
#ifdef PLUS_SEA_SWELL
    if (plusSeaParams.z > 0.5 && plusSeaParams.z < 1.5)
    {
        color = vec3(0.5 + 4.0 * sea_slope.x, 0.5 + 4.0 * sea_slope.y, 0.5);
    }
    else if (plusSeaParams.z > 1.5 && plusSeaParams.z < 2.5)
    {
        color = vec3(smoothstep(PLUS_SEA_FOAM_FROM, PLUS_SEA_FOAM_FULL, sea_foam_src * sea_scale));
    }
    if (plusSeaParams.z > 0.5 && plusSeaParams.z < 2.5)
    {
        color *= 1.0 + plus_light_factors.y; // physlight: the debug colours are in the classic picture's units (as fullbrightF)
    }
#endif
    // </plus>

    frag_color = min(vec4(vec3(1.0 + plus_light_factors.y), 1.0),max(vec4(color.rgb, spec * water_mask), vec4(0))); // <plus> physlight (research/416 s30): the top is the main light's factor times the classic 1 (before the exposure) </plus>
}

