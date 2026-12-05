/**
 * @file outfitfolders.h
 * @brief Outfit list: the folders of My Outfits as a hierarchy (where a row stands, which folders are open and kept
 *        across a restart). Shared by the XUI list (lloutfitslist.cpp) and the RmlUi window (research/398 5).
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

#ifndef PLUS_OUTFITFOLDERS_H
#define PLUS_OUTFITFOLDERS_H

#include "lluuid.h"

#include <memory>
#include <set>
#include <string>
#include <vector>

namespace plus::outfits
{
    // My Outfits (null before the inventory has it).
    LLUUID myOutfitsId();

    // The folder row above cat_id: null at the top level, and also when the parent is not a folder row (an outfit with
    // an outfit inside stands alone at the top, as folderPath says).
    LLUUID parentFolder(const LLUUID& cat_id, const LLUUID& my_outfits);

    // Fills the names (and ids) from the top folder under My Outfits down to cat_id, and the id of its parent folder
    // (null at the top level). False if cat_id is not inside My Outfits or lies inside an outfit.
    // Known limits (rare): a folder row moved into an outfit stays at the top level; an old style outfit (no type, 4+
    // items) that gets a subfolder turns into a folder row with indented rows.
    bool folderPath(const LLUUID& cat_id, const LLUUID& my_outfits, LLUUID& parent_id, std::vector<std::string>& path,
                    std::vector<LLUUID>& ids);

    // A row is shown when every folder above it is open (rowShown of outfitlistlogic.h with the inventory's parents).
    bool rowShownIn(const LLUUID& cat_id, const LLUUID& my_outfits, const std::set<LLUUID>& open_folders);

    // The open folders, kept per account (PlusOutfitOpenFolders) so the list looks the same after a restart.
    // mOpen is the live set; the setting holds it without mTemp (folders the program opened to show an outfit).
    // Restored once; stored after every click on a folder and after "expand/collapse all"; the file is written a few
    // seconds after the last store, and by the owner's flush() (logout, the window going).
    class OpenFolders
    {
    public:
        OpenFolders();
        ~OpenFolders();
        OpenFolders(const OpenFolders&) = delete;
        OpenFolders& operator=(const OpenFolders&) = delete;

        bool isOpen(const LLUUID& id) const { return mOpen.count(id) > 0; }
        const std::set<LLUUID>& open() const { return mOpen; }
        // The user opens or closes a folder (the program's mark on it goes).
        void setByUser(const LLUUID& id, bool open);
        // The program opens a folder to show a row: not saved. Returns true if it was closed.
        bool openByProgram(const LLUUID& id);
        // Open all the given folders / close every one (also the ones without a row yet or not folders any more); all
        // decided by the user.
        void setAll(const std::set<LLUUID>& folders, bool open);
        void forget(const LLUUID& id);

        // From the saved setting, once (a second call does nothing).
        void restore(const LLUUID& my_outfits);
        // The setting from the live set; the file is written a few seconds later.
        void store(const LLUUID& my_outfits);
        // Writes the file now if a store is waiting.
        void flush();

    private:
        std::set<LLUUID> mOpen;
        std::set<LLUUID> mTemp;
        bool mRestored = false;
        bool mDirty = false;            // the setting changed, the file is not written yet
        bool mFlushQueued = false;
        std::shared_ptr<bool> mAlive;   // the queued flush finds this false when the owner is gone
    };
}

#endif // PLUS_OUTFITFOLDERS_H
