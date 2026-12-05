/**
 * @file llskyilluminance.cpp
 * @brief Illuminance values (lux) stored inside a sky setting (research/416).
 *
 * <plus> physlight: new file (Charis). </plus>
 */
#include "linden_common.h"

#include "llskyilluminance.h"

#include <cmath>

namespace
{
    // One row per stored key: name, member.
    struct Field
    {
        const char* name;
        F32 LLSkyIlluminance::* member;
        F32 blendRef;
    };

    const Field sFields[] =
    {
        { "sun",     &LLSkyIlluminance::sun,     LLSkyIlluminance::BLEND_SUN_LUX },
        { "moon",    &LLSkyIlluminance::moon,    LLSkyIlluminance::BLEND_MOON_LUX },
        { "ambient", &LLSkyIlluminance::ambient, 0.f },   // no fixed reference (it depends on the sun's height): lerp takes each side's from ambientRefA/B
    };

    // A value that is there is held to the range (in double first, so that huge values do not overflow F32);
    // one that is not a number or not positive is "no key" (0).
    F32 clampValue(F64 d)
    {
        if (!std::isfinite(d) || d <= 0.0)
        {
            return 0.f;
        }
        return (F32)(d < LLSkyIlluminance::MIN_LUX ? LLSkyIlluminance::MIN_LUX : (d > LLSkyIlluminance::MAX_LUX ? LLSkyIlluminance::MAX_LUX : d));
    }
}

LLSkyIlluminance LLSkyIlluminance::fromLLSD(const LLSD& data)
{
    LLSkyIlluminance result;
    if (!data.isMap() || data.size() > MAX_KEYS)
    {
        return result;
    }
    for (const Field& f : sFields)
    {
        if (!data.has(f.name))
        {
            continue;
        }
        const LLSD& v = data[f.name];
        if (v.type() != LLSD::TypeReal && v.type() != LLSD::TypeInteger)
        {
            continue;
        }
        result.*(f.member) = clampValue(v.asReal());
    }
    if (data.has("land") && data["land"].type() == LLSD::TypeBoolean)
    {
        result.fromLand = data["land"].asBoolean();
    }
    return result;
}

LLSkyIlluminance LLSkyIlluminance::clamped() const
{
    LLSkyIlluminance result = *this;
    for (const Field& f : sFields)
    {
        result.*(f.member) = clampValue(this->*(f.member));
    }
    return result;
}

LLSD LLSkyIlluminance::toLLSD() const
{
    LLSD result = LLSD::emptyMap();
    for (const Field& f : sFields)
    {
        if (this->*(f.member) > 0.f)
        {
            result[f.name] = (LLSD::Real)(this->*(f.member));
        }
    }
    if (fromLand)
    {
        result["land"] = true;
    }
    return result;
}

F32 LLSkyIlluminance::ambientReference(F32 sunHeight)
{
    const F64 h = std::isnan(sunHeight) ? -1.0 : (F64)sunHeight;   // not a number: the night's, as getIsSunUp() takes it
    F64 u = (h - (F64)AMBIENT_BAND_LOW) / ((F64)AMBIENT_BAND_HIGH - (F64)AMBIENT_BAND_LOW);
    u = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);
    const F64 w = u * u * (3.0 - 2.0 * u);
    const F64 lm = std::log((F64)BLEND_MOON_LUX);
    const F64 ls = std::log((F64)BLEND_SUN_LUX);
    return (F32)((F64)AMBIENT_REF_RATIO * std::exp(lm + (ls - lm) * w));
}

LLSkyIlluminance LLSkyIlluminance::lerp(const LLSkyIlluminance& a, const LLSkyIlluminance& b, F32 t, F32 ambientRefA, F32 ambientRefB)
{
    LLSkyIlluminance result;
    const F64 u = std::isfinite(t) ? (t < 0.f ? 0.0 : (t > 1.f ? 1.0 : (F64)t)) : 0.0;
    for (const Field& f : sFields)
    {
        const F32 x = a.*(f.member);
        const F32 y = b.*(f.member);
        if (x <= 0.f && y <= 0.f)
        {
            continue;   // neither side has the key: nor has the blend
        }
        const bool ambient = (f.member == &LLSkyIlluminance::ambient);
        const F32 refA = ambient ? ambientRefA : f.blendRef;
        const F32 refB = ambient ? ambientRefB : f.blendRef;
        const F64 lx = std::log(x > 0.f ? (F64)x : (refA > 0.f ? (F64)refA : (F64)y));
        const F64 ly = std::log(y > 0.f ? (F64)y : (refB > 0.f ? (F64)refB : (F64)x));
        result.*(f.member) = clampValue(std::exp(lx + (ly - lx) * u));
    }
    // in between, part of it is other people's: all of it is; the ends are the ends
    result.fromLand = (t <= 0.f) ? a.fromLand : ((t >= 1.f) ? b.fromLand : (a.fromLand || b.fromLand));
    return result;
}

void LLSkyIlluminance::stripFromDayCycle(LLSD& day)
{
    if (!day.isMap() || !day.has("frames") || !day["frames"].isMap())
    {
        return;
    }
    LLSD& frames = day["frames"];
    for (LLSD::map_iterator it = frames.beginMap(); it != frames.endMap(); ++it)
    {
        if (it->second.isMap() && it->second.has("illuminance"))
        {
            it->second.erase("illuminance");
        }
    }
}

void LLSkyIlluminance::markSkyLLSDFromLand(LLSD& sky)
{
    if (sky.isMap() && sky.has("illuminance") && sky["illuminance"].isMap())
    {
        LLSkyIlluminance v = fromLLSD(sky["illuminance"]);
        v.fromLand = true;
        sky["illuminance"] = v.toLLSD();
    }
}

bool LLSkyIlluminance::operator==(const LLSkyIlluminance& other) const
{
    if (fromLand != other.fromLand)
    {
        return false;
    }
    for (const Field& f : sFields)
    {
        if (this->*(f.member) != other.*(f.member))
        {
            return false;
        }
    }
    return true;
}
