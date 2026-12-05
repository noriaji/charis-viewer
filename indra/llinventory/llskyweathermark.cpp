/**
 * @file llskyweathermark.cpp
 * @brief Marking the weather of a sky or a day cycle as other people's (research/371).
 *
 * <plus> sky-weather: new file (Charis). Apart from llskyweather.cpp, which is pure data, because it
 * reaches into the sky and day cycle classes. </plus>
 */
#include "linden_common.h"

#include "llskyweather.h"

#include "llskyforeach.h"

void LLSkyWeather::markFromLand(const std::shared_ptr<LLSettingsBase>& settings)
{
    llSkyForEach(settings, [](const LLSettingsSky::ptr_t& sky)
    {
        if (sky->hasWeather() && !sky->getWeather().fromLand)
        {
            LLSkyWeather w = sky->getWeather();
            w.fromLand = true;
            sky->setWeather(w);
        }
    });
}

void LLSkyWeather::markSkyLLSDFromLand(LLSD& sky)
{
    if (sky.isMap() && sky.has("weather") && sky["weather"].isMap())
    {
        LLSkyWeather w = fromLLSD(sky["weather"]);
        w.fromLand = true;
        sky["weather"] = w.toLLSD();
    }
}

bool LLSkyWeather::isMarkedFromLand(const std::shared_ptr<LLSettingsBase>& settings)
{
    bool marked = false;
    llSkyForEach(settings, [&marked](const LLSettingsSky::ptr_t& sky)
    {
        marked = marked || (sky->hasWeather() && sky->getWeather().fromLand);
    });
    return marked;
}

bool LLSkyWeather::hasAnyWeather(const std::shared_ptr<LLSettingsBase>& settings)
{
    bool any = false;
    llSkyForEach(settings, [&any](const LLSettingsSky::ptr_t& sky)
    {
        any = any || sky->hasWeather();
    });
    return any;
}
