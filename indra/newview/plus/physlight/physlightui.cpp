/**
 * @file physlightui.cpp
 * @brief Physical light units (plus/physlight): the controls in the Personal Lighting window.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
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

#include "llviewerprecompiledheaders.h"

#include "plus/physlight/physlightui.h"
#include "plus/physlight/physmath.h"

#include "plus.h"
#include "plus/slwx/slwx.h"

#include "llcheckboxctrl.h"
#include "llenvironment.h"
#include "llfloater.h"
#include "llsliderctrl.h"
#include "llviewercontrol.h"
#include "lltextbox.h"

#include <cmath>
#include <cstdio>

namespace plus::physlight::ui
{
    namespace
    {
        constexpr char CHECK_SKY[]     = "physlight_sky";
        constexpr char LABEL_TITLE[]   = "physlight_lbl";
        constexpr char SLIDER_CD[]     = "physlight_cd";
        constexpr char LABEL_CD[]      = "physlight_cd_lbl";
        constexpr char SETTING_CD[]    = "PlusPhysicalLightCd";

        // One row per light: its slider, its label, the string with the number in it, the member, its reference.
        struct Row
        {
            const char* slider;
            const char* label;
            const char* format;
            F32 LLSkyIlluminance::* member;
            double ref;
        };

        const Row sRows[] =
        {
            { "physlight_sun",     "physlight_sun_lbl",     "physlight_sun_fmt",     &LLSkyIlluminance::sun,     REF_SUN_LUX },
            { "physlight_moon",    "physlight_moon_lbl",    "physlight_moon_fmt",    &LLSkyIlluminance::moon,    REF_MOON_LUX },
            { "physlight_ambient", "physlight_ambient_lbl", "physlight_ambient_fmt", &LLSkyIlluminance::ambient, AMBIENT_REF_RATIO * REF_SUN_LUX },
        };

        // The slider holds log10 of the lux.
        F32 sliderFromLux(double lux)
        {
            return (F32)std::log10(sanitizeLux(lux, REF_SUN_LUX));
        }

        double luxFromSlider(double value)
        {
            return sanitizeLux(std::pow(10.0, std::isfinite(value) ? value : 0.0), REF_SUN_LUX);
        }

        // 4 digits, but never in the form 1e+05
        std::string numberText(double value)
        {
            char text[32];
            std::snprintf(text, sizeof(text), value >= 1000.0 ? "%.0f" : "%.4g", value);
            return text;
        }

        void showLabel(LLFloater& floater, const Row& row, double lux)
        {
            LLStringUtil::format_map_t args;
            args["[LUX]"] = numberText(lux);
            if (LLTextBox* label = floater.findChild<LLTextBox>(row.label))
            {
                label->setText(floater.getString(row.format, args));
            }
        }

        // The value a light starts with when the sky begins to give illuminances: the one that lights it as it
        // always was (the ambient light's reference follows the main light, so the sun when it is up).
        double startValue(const Row& row, const LLEnvironment& environment)
        {
            if (row.member == &LLSkyIlluminance::ambient)
            {
                const Sky up{ environment.getIsSunUp(), environment.getIsMoonUp(), (double)environment.getSunDirection().mV[2] };
                return ambientRef(up);
            }
            return row.ref;
        }

        // The strength-1 light (PlusPhysicalLightCd) is a setting of the viewer, not of the sky; its slider holds log10 of
        // the candela (1 to 2000 is 0 to 3.3), so that 10 is not at the very left.
        void showCd(LLFloater& floater, double cd)
        {
            LLStringUtil::format_map_t args;
            args["[CD]"] = numberText(cd);
            if (LLTextBox* label = floater.findChild<LLTextBox>(LABEL_CD))
            {
                label->setText(floater.getString("physlight_cd_fmt", args));
            }
        }

        void onCdChanged(LLFloater& floater)
        {
            LLSliderCtrl* slider = floater.findChild<LLSliderCtrl>(SLIDER_CD);
            if (!slider)
            {
                return;
            }
            const double value = slider->getValue().asReal();
            const double cd = clampLightCd(std::pow(10.0, std::isfinite(value) ? value : 1.0));
            gSavedSettings.setF32(SETTING_CD, (F32)cd);
            showCd(floater, cd);
        }

        void onSkyToggled(LLFloater& floater, const SkyGetter& getSky)
        {
            const LLSettingsSky::ptr_t sky = getSky();
            LLCheckBoxCtrl* check = floater.findChild<LLCheckBoxCtrl>(CHECK_SKY);
            if (!sky || !check)
            {
                return;
            }
            if (check->get())
            {
                if (!sky->hasIlluminance() || sky->getIlluminance().fromLand)
                {
                    LLSkyIlluminance values;
                    for (const Row& row : sRows)
                    {
                        values.*(row.member) = (F32)startValue(row, LLEnvironment::instance());
                    }
                    sky->setIlluminance(values);   // the user's own: not marked as the land's
                }
            }
            else
            {
                sky->clearIlluminance();
            }
            sky->update();
            refresh(floater, sky);
        }

        void onSliderChanged(LLFloater& floater, const SkyGetter& getSky, const Row& row)
        {
            const LLSettingsSky::ptr_t sky = getSky();
            LLSliderCtrl* slider = floater.findChild<LLSliderCtrl>(row.slider);
            if (!sky || !slider || !sky->hasIlluminance())
            {
                return;
            }
            LLSkyIlluminance values = sky->getIlluminance();
            const double lux = luxFromSlider(slider->getValue().asReal());
            values.*(row.member) = (F32)lux;
            values.fromLand = false;
            sky->setIlluminance(values);
            sky->update();
            showLabel(floater, row, lux);
        }
    }

    void bind(LLFloater& floater, SkyGetter sky)
    {
        if (LLCheckBoxCtrl* check = floater.findChild<LLCheckBoxCtrl>(CHECK_SKY))
        {
            check->setCommitCallback([&floater, sky](LLUICtrl*, const LLSD&) { onSkyToggled(floater, sky); });
        }
        if (LLSliderCtrl* slider = floater.findChild<LLSliderCtrl>(SLIDER_CD))
        {
            slider->setCommitCallback([&floater](LLUICtrl*, const LLSD&) { onCdChanged(floater); });
        }
        for (const Row& row : sRows)
        {
            if (LLSliderCtrl* slider = floater.findChild<LLSliderCtrl>(row.slider))
            {
                slider->setCommitCallback([&floater, sky, &row](LLUICtrl*, const LLSD&) { onSliderChanged(floater, sky, row); });
            }
        }
    }

    void refresh(LLFloater& floater, const LLSettingsSky::ptr_t& sky)
    {
        {
            static LLCachedControl<F32> cd_setting(gSavedSettings, SETTING_CD, (F32)DEFAULT_LIGHT_CD);
            const double cd = clampLightCd((double)cd_setting);
            if (LLSliderCtrl* slider = floater.findChild<LLSliderCtrl>(SLIDER_CD))
            {
                slider->setValue((F32)std::log10(cd));
            }
            showCd(floater, cd);
        }
        const bool classic = !sky || plus::isClassicSky(sky.get());
        const bool has = sky && sky->hasIlluminance();
        // the land's values are used only when other people's weather is (they are shown, but not in use)
        const bool unused = has && sky->getIlluminance().fromLand && !plus::slwx::allowParcel();
        if (LLCheckBoxCtrl* check = floater.findChild<LLCheckBoxCtrl>(CHECK_SKY))
        {
            check->set(has);
            check->setEnabled(!classic);
        }
        if (LLTextBox* title = floater.findChild<LLTextBox>(LABEL_TITLE))
        {
            title->setToolTip(classic && sky ? floater.getString("physlight_classic_tip") : std::string());
        }
        const LLSkyIlluminance values = has ? sky->getIlluminance() : LLSkyIlluminance();
        for (const Row& row : sRows)
        {
            const F32 given = values.*(row.member);
            const double lux = given > 0.f ? (double)given : startValue(row, LLEnvironment::instance());
            if (LLSliderCtrl* slider = floater.findChild<LLSliderCtrl>(row.slider))
            {
                slider->setValue(sliderFromLux(lux));
                slider->setEnabled(has && !classic && !unused);
            }
            showLabel(floater, row, lux);
        }
    }
}
