/**
 * @file mediapacktext.h
 * @brief The words of the media pack's UI that the code composes (sizes, a state's line, why a pack failed), from the
 *        localized texts of panel_plus_mediapack_strings.xml. Internal to plus/mediapack (research/415 3).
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

#ifndef PLUS_MEDIAPACKTEXT_H
#define PLUS_MEDIAPACKTEXT_H

#include "mediapack.h"

#include "llstring.h"

#include <string>

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            namespace text
            {
                // The localized text named name; the same with its [ARGS] put in.
                std::string get(const char* name);
                std::string get(const char* name, const LLStringUtil::format_map_t& args);

                // A pack the UI is about: published and not shipped in the viewer's own llplugin/ folder.
                bool wanted(Kind kind);

                // "the browser", "music and video" or "the browser and music/video" for the kinds set.
                std::string whatWords(bool browser, bool stream);
                // The size in whole MB of the downloads of the kinds set ("148", "208": the table's approxMB).
                std::string sizeMB(bool browser, bool stream);
                // The kind's name ("Browser", "Music and video").
                std::string kindWords(Kind kind);

                // Why a Failed pack failed, in the user's words.
                std::string failureWords(Kind kind);
                // What the UI follows of the packs, in small numbers: a piece of the UI composes its words again only when this
                // changed (a frame's cost is a few reads, no string). progress is in whole percent.
                struct Sig
                {
                    int state[2] = {};
                    int percent[2] = {};
                    int failure[2] = {};
                    bool needed[2] = {};
                    bool older[2] = {};
                    int consent = 0;
                    int offer = 0;
                    bool operator==(const Sig&) const = default;
                };
                Sig signature();

                // The pack's state as one line: "Downloading 42% (62/148 MB)", "Not installed", "Installed", ...
                std::string stateLine(Kind kind);
            }
        }
    }
}

#endif // PLUS_MEDIAPACKTEXT_H
