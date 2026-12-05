/**
 * @file mediapackui.h
 * @brief The media pack's UI (research/415 3, branch mediapack-ui): the band at the login screen, the chip at the bottom
 *        right, the words over a browser view that has no browser, the settings window. What the rest of the viewer calls.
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

#ifndef PLUS_MEDIAPACKUI_H
#define PLUS_MEDIAPACKUI_H

#include <string>

class LLPanel;

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            // A browser view (LLMediaCtrl) cannot get its plugin from the viewer's own folder and the pack that would give
            // it is not Ready: the pack is published, not shipped with the viewer, and not installed. False for a
            // development build, an old zip and a table that is not filled in (the official behaviour then). Main thread.
            bool browserMissing();

            // The hook of LLMediaCtrl (llmediactrl.cpp): the view has been given something to show (url may be empty: not
            // known, or not a web address). When the browser is missing a child over the whole view says so and offers the
            // pack ([get it], [open in the standard browser] for an https/http url); it hides itself once the pack is
            // Ready. The words depend on the view's name (the login screen's news, the terms of service, any other
            // window). Cheap and safe to call every time.
            // True when the words are there (made, or made before); false when the browser is not missing, in a safe start, or when
            // RmlUi or the document could not be started (then the caller keeps whatever the official window shows).
            bool attachGuide(LLPanel& media_ctrl, const std::string& url);

            // The settings window (Preferences > Setup, "Media parts"); also what a button of the band offers.
            void openSettings();
        }
    }
}

#endif // PLUS_MEDIAPACKUI_H
