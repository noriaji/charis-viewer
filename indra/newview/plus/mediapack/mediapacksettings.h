/**
 * @file mediapacksettings.h
 * @brief The media pack's settings window ("Media parts", research/415 3.1.1). Internal to plus/mediapack.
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

#ifndef PLUS_MEDIAPACKSETTINGS_H
#define PLUS_MEDIAPACKSETTINGS_H

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            // Registers the window (floater "plus_mediapack", an RmlUi window; not in safe mode) and the menu function
            // "Plus.MediaPack.Open" that Preferences > Setup's button calls. Called from the feature's init.
            void registerSettings();
        }
    }
}

#endif // PLUS_MEDIAPACKSETTINGS_H
