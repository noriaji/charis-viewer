/**
 * @file physlightui.h
 * @brief Physical light units (plus/physlight): the controls in the Personal Lighting window
 *        (floater_adjust_environment.xml, panel lp_5).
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

#ifndef PLUS_PHYSLIGHTUI_H
#define PLUS_PHYSLIGHTUI_H

#include "llsettingssky.h"

#include <functional>

class LLFloater;

namespace plus::physlight::ui
{
    // The sky the window edits now (null when it has none).
    using SkyGetter = std::function<LLSettingsSky::ptr_t()>;

    // From the window's postBuild(): the controls of the sky's illuminances report to `sky`. The switch and the
    // two exposure sliders are bound to their settings in the XUI (control_name). The callbacks live as long as
    // the controls, which the window owns.
    void bind(LLFloater& floater, SkyGetter sky);

    // From the window's refresh(), after it has enabled its children: the controls show `sky`. A classic sky (it
    // is lit as it always was) has its illuminance controls switched off.
    void refresh(LLFloater& floater, const LLSettingsSky::ptr_t& sky);
}

#endif // PLUS_PHYSLIGHTUI_H
