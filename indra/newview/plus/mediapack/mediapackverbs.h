/**
 * @file mediapackverbs.h
 * @brief The verbs of mediapack.h the UI pieces call, with the reason written to the log when the pack does not take
 *        them (internal to plus/mediapack; the band, the chip, the guide and the settings window share them).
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

#ifndef PLUS_MEDIAPACKVERBS_H
#define PLUS_MEDIAPACKVERBS_H

#include "mediapack.h"

#include <string>

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            // Called after the user's yes. True when the pack took it; else why is in the log (the state's own table decides:
            // a limit of tries, a pack in progress, a pack that is not published).
            inline bool startInstall(Kind kind)
            {
                std::string why;
                if (!install(kind, why))
                {
                    LL_INFOS("MediaPack") << "The " << kindName(kind) << " pack was not started: " << why << LL_ENDL;
                    return false;
                }
                return true;
            }

            // "Install from a file": the file was picked by the user; what is wrong with it is told by the pack's checks.
            inline bool startInstallFromFile(Kind kind, const std::string& path)
            {
                std::string why;
                if (!installFromFile(kind, path, why))
                {
                    LL_INFOS("MediaPack") << "The " << kindName(kind) << " pack was not started from the file: " << why << LL_ENDL;
                    return false;
                }
                return true;
            }

            inline bool startRemove(Kind kind)
            {
                std::string why;
                if (!remove(kind, why))
                {
                    LL_INFOS("MediaPack") << "The " << kindName(kind) << " pack was not removed: " << why << LL_ENDL;
                    return false;
                }
                return true;
            }
        }
    }
}

#endif // PLUS_MEDIAPACKVERBS_H
