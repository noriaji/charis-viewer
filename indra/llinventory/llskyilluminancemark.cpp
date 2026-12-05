/**
 * @file llskyilluminancemark.cpp
 * @brief Marking the illuminance of a sky or a day cycle as other people's (research/416).
 *
 * <plus> physlight: new file (Charis). Apart from llskyilluminance.cpp, which is pure data, because it
 * reaches into the sky and day cycle classes. </plus>
 */
#include "linden_common.h"

#include "llskyilluminance.h"

#include "llskyforeach.h"

void LLSkyIlluminance::markFromLand(const std::shared_ptr<LLSettingsBase>& settings)
{
    llSkyForEach(settings, [](const LLSettingsSky::ptr_t& sky)
    {
        if (sky->hasIlluminance() && !sky->getIlluminance().fromLand)
        {
            LLSkyIlluminance v = sky->getIlluminance();
            v.fromLand = true;
            sky->setIlluminance(v);
        }
    });
}

bool LLSkyIlluminance::isMarkedFromLand(const std::shared_ptr<LLSettingsBase>& settings)
{
    bool marked = false;
    llSkyForEach(settings, [&marked](const LLSettingsSky::ptr_t& sky)
    {
        marked = marked || (sky->hasIlluminance() && sky->getIlluminance().fromLand);
    });
    return marked;
}

bool LLSkyIlluminance::hasAnyIlluminance(const std::shared_ptr<LLSettingsBase>& settings)
{
    bool any = false;
    llSkyForEach(settings, [&any](const LLSettingsSky::ptr_t& sky)
    {
        any = any || sky->hasIlluminance();
    });
    return any;
}
