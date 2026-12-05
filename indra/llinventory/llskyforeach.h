/**
 * @file llskyforeach.h
 * @brief Calls a function on every sky of a setting (research/371, research/416).
 *
 * <plus> sky-weather, physlight: new file (Charis). Shared by llskyweathermark.cpp and
 * llskyilluminancemark.cpp. </plus>
 */
#ifndef LL_LLSKYFOREACH_H
#define LL_LLSKYFOREACH_H

#include "llsettingsdaycycle.h"
#include "llsettingssky.h"

#include <memory>

// Calls `fn` on every sky of `settings`: the sky itself, or the sky keyframes of a day cycle.
template <typename Fn>
void llSkyForEach(const std::shared_ptr<LLSettingsBase>& settings, Fn fn)
{
    if (!settings)
    {
        return;
    }
    if (const LLSettingsSky::ptr_t sky = std::dynamic_pointer_cast<LLSettingsSky>(settings))
    {
        fn(sky);
    }
    else if (const LLSettingsDay::ptr_t day = std::dynamic_pointer_cast<LLSettingsDay>(settings))
    {
        // every sky track (the water track has none)
        for (U32 track = LLSettingsDay::TRACK_GROUND_LEVEL; track < LLSettingsDay::TRACK_MAX; ++track)
        {
            for (const auto& frame : day->getCycleTrackConst(track))
            {
                if (const LLSettingsSky::ptr_t keyframe = std::dynamic_pointer_cast<LLSettingsSky>(frame.second))
                {
                    fn(keyframe);
                }
            }
        }
    }
}

#endif // LL_LLSKYFOREACH_H
