/**
 * @file physlightsky.cpp
 * @brief Physical light units (plus/physlight): the sky the environment shows now, as physlight::frame() takes it.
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

#include "plus/physlight/physlight.h"

#include "plus.h"
#include "plus/slwx/slwx.h"

#include "llappviewer.h"
#include "llenvironment.h"
#include "llimagegl.h"
#include "llsettingssky.h"

// The constants of the sky settings (llinventory cannot see plus/) and of physmath.h are one set
namespace
{
    constexpr bool close(double a, double b)
    {
        return (a > b ? a - b : b - a) <= 1e-6 * (b > 0.0 ? b : -b);
    }
    static_assert(close(LLSkyIlluminance::MIN_LUX, plus::physlight::MIN_LUX) && close(LLSkyIlluminance::MAX_LUX, plus::physlight::MAX_LUX), "lux range");
    static_assert(close(LLSkyIlluminance::BLEND_SUN_LUX, plus::physlight::REF_SUN_LUX) && close(LLSkyIlluminance::BLEND_MOON_LUX, plus::physlight::REF_MOON_LUX), "references");
    static_assert(close(LLSkyIlluminance::AMBIENT_REF_RATIO, plus::physlight::AMBIENT_REF_RATIO), "ambient ratio");
    static_assert(close(LLSkyIlluminance::AMBIENT_BAND_LOW, plus::physlight::AMBIENT_BAND_LOW) && LLSkyIlluminance::AMBIENT_BAND_HIGH == plus::physlight::AMBIENT_BAND_HIGH, "twilight band");
}

extern LLPointer<LLImageGL> gEXRImage;   // llreflectionmapmanager.cpp
extern bool gSnapshot;                   // llviewerdisplay.cpp

namespace plus::physlight
{
    void frameFromEnvironment()
    {
        FrameInput in;
        in.frameNumber = gFrameCount;
        in.dtSeconds   = gSnapshot ? 0.0 : (double)gFrameIntervalSeconds;   // a snapshot's tiles are one moment: the exposure does not move
        in.neutral     = true;
        if (enabled())
        {
            LLEnvironment& environment = LLEnvironment::instance();
            const LLSettingsSky::ptr_t sky = environment.getCurrentSky();
            // The classic sky is lit as it always was; with no post-processing there is no exposure to bring the
            // picture back; a HDRI sky has its own picture (the test is the frame's, not a pass's: one ratio
            // is for the whole picture).
            in.neutral = !sky || plus::isNoPost(sky.get()) || plus::isClassicSky(sky.get()) || gEXRImage.notNull();
            if (!in.neutral)
            {
                in.up.sunUp  = environment.getIsSunUp();
                in.up.moonUp = environment.getIsMoonUp();
                in.up.sunHeight = (double)environment.getSunDirection().mV[2];   // the sine of the sun's height (z is up)
                if (sky->hasIlluminance())
                {
                    // the land's values are other people's: used only when their weather is
                    const LLSkyIlluminance& values = sky->getIlluminance();
                    if (!values.fromLand || plus::slwx::allowParcel())
                    {
                        in.lux.sun     = values.sun;
                        in.lux.moon    = values.moon;
                        in.lux.ambient = values.ambient;
                    }
                }
            }
        }
        frame(in);
    }
}
