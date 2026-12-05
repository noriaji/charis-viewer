/**
 * @file llskyilluminance.h
 * @brief Illuminance values (lux) stored inside a sky setting (research/416).
 *
 * <plus> physlight: new file (Charis). The data is pure, with no rendering dependency
 * (llskyilluminance.cpp); marking the values of a sky or a day cycle as other people's is in
 * llskyilluminancemark.cpp. The sky setting LLSD carries one optional map "illuminance" with the keys
 * "sun", "moon" and "ambient" (lux; a light with no key is not there). Reading never fails: values are
 * clamped, NaN / wrong types / unknown keys are dropped. setIlluminance() clamps the same way, so a saved
 * value reads back unchanged. The numbers the viewer makes of them (factors against references, the exposure)
 * are in newview/plus/physlight/physmath.h.
 * </plus>
 */
#ifndef LL_LLSKYILLUMINANCE_H
#define LL_LLSKYILLUMINANCE_H

#include "stdtypes.h"
#include "llsd.h"

#include <memory>

class LLSettingsBase;

struct LLSkyIlluminance
{
    // lux; 0 = the sky gives no value for that light
    F32 sun     = 0.f;
    F32 moon    = 0.f;
    F32 ambient = 0.f;

    // Other people's: it came with the land's environment (the parcel's, the region's or a script's) and was
    // marked when it arrived. Kept by every copy and blend, dropped only when a user writes a new value
    // (setIlluminance with a value that has it false). The viewer uses a marked value only when the user
    // allows other people's weather (PlusWeatherAllowParcel).
    bool fromLand = false;

    // The range of a value that is there.
    static constexpr F32 MIN_LUX = 0.0001f;
    static constexpr F32 MAX_LUX = 1000000.f;

    // The values a blend takes for a side that has no key: the reference of the classic look for the sun and the
    // moon. The ambient light has no fixed one (its reference is a fifth of the main light's, which depends on the
    // sun's height): see lerp.
    static constexpr F32 BLEND_SUN_LUX  = 100000.f;
    static constexpr F32 BLEND_MOON_LUX = 0.3f;

    // The ambient light's reference for a sky whose sun is at this height (the sine, -1 to 1, the z of getSunDirection()):
    // a fifth of the moon's and the sun's references mixed in their logarithm by a smooth step over the height, from the
    // night's (-0.15) to the day's (0, the horizon: with the sun up the reference is the day's, the one the exposure is
    // measured against). plus/physlight/physmath.h ambientRef is the same (physlightsky.cpp ties the constants). A height
    // that is not a number is taken as the night's (as getIsSunUp() takes it).
    static constexpr F32 AMBIENT_REF_RATIO  = 0.2f;
    static constexpr F32 AMBIENT_BAND_LOW   = -0.15f;
    static constexpr F32 AMBIENT_BAND_HIGH  = 0.f;
    static F32 ambientReference(F32 sunHeight);

    // Upper limit of keys in the incoming map; a bigger map is treated as malformed (no values).
    static const S32 MAX_KEYS = 16;

    bool any() const { return sun > 0.f || moon > 0.f || ambient > 0.f; }

    // Returns a copy with every value that is there in range (a value that is not a number, or not positive,
    // is "no key").
    LLSkyIlluminance clamped() const;
    // Clamps to the range, drops NaN / wrong types / unknown keys. Never fails.
    static LLSkyIlluminance fromLLSD(const LLSD& data);
    // Writes only the keys that are there (no value gives an empty map).
    LLSD toLLSD() const;
    // t = 0 gives a, t = 1 gives b. By the logarithm (a straight blend of 100000 and 0.3 would make a dawn
    // jump). A sun or moon only one side has is blended with the reference (BLEND_*) in place of the side without it.
    // An ambient light only one side has: the side without it takes the reference of ITS OWN sky (ambientRefA when a has
    // none, ambientRefB when b has none: ambientReference of that sky's sun height, before the blend moves the sun), so
    // that the blend is continuous with that sky's own factor of 1; a reference of 0 (not given) takes the other side's value.
    static LLSkyIlluminance lerp(const LLSkyIlluminance& a, const LLSkyIlluminance& b, F32 t, F32 ambientRefA = 0.f, F32 ambientRefB = 0.f);

    // Removes "illuminance" from every sky frame of a day cycle LLSD (the copy the caller owns). Used before
    // a day cycle goes to the server, which may refuse keys it does not know.
    static void stripFromDayCycle(LLSD& day);

    // Marks the values of a sky, or of every sky keyframe of a day cycle, as other people's. Already marked
    // ones and ones with no values are left alone. The viewer calls it when the land's environment arrives.
    static void markFromLand(const std::shared_ptr<LLSettingsBase>& settings);
    // The same for a sky as LLSD (a script's sky): normalised (read and written back) and marked. No map: untouched.
    static void markSkyLLSDFromLand(LLSD& sky);
    // Whether a sky, or any sky keyframe of a day cycle, has values marked fromLand.
    static bool isMarkedFromLand(const std::shared_ptr<LLSettingsBase>& settings);
    // Whether a sky, or any sky keyframe of a day cycle, has values at all (marked or not).
    static bool hasAnyIlluminance(const std::shared_ptr<LLSettingsBase>& settings);

    bool operator==(const LLSkyIlluminance& other) const;
    bool operator!=(const LLSkyIlluminance& other) const { return !(*this == other); }
};

#endif // LL_LLSKYILLUMINANCE_H
