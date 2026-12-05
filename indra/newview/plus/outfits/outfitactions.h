/**
 * @file outfitactions.h
 * @brief Outfit list: what the buttons and the right-click menu do to an outfit (wear, add, take off, rename, delete,
 *        favorite ...), and when each is allowed. The RmlUi window calls these; the XUI list keeps its own
 *        (LLOutfitContextMenu), frozen (research/398 5).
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

#ifndef PLUS_OUTFITACTIONS_H
#define PLUS_OUTFITACTIONS_H

#include "lluuid.h"

#include <vector>

namespace plus::outfits
{
    // Actions on the outfit (a folder id in My Outfits). Nothing is done for a null or unknown id.
    void wearOutfit(const LLUUID& id);          // replace the current outfit
    void addOutfit(const LLUUID& id);           // add to the current outfit
    void takeOffOutfit(const LLUUID& id);
    void editWornOutfit();                      // the outfit edit panel (it edits the outfit that is worn)
    void renameOutfit(const LLUUID& id);
    void deleteOutfit(const LLUUID& id);        // asks first
    void changeThumbnail(const LLUUID& id);
    void toggleFavorite(const LLUUID& id);
    void saveOverOutfit(const LLUUID& id);      // asks first
    // "Save" / "Save as" of what is worn now: Save updates the worn outfit and asks for a name when it cannot (as_new
    // always asks).
    void saveWornOutfit(bool as_new);
    void takeOffItems(const std::vector<LLUUID>& item_ids);

    // When each is allowed (what the XUI list's menu and gear menu show as enabled / visible).
    bool canWearOutfit(const LLUUID& id);
    bool canAddOutfit(const LLUUID& id);
    bool canTakeOffOutfit(const LLUUID& id);
    bool canRenameOutfit(const LLUUID& id);
    bool canDeleteOutfit(const LLUUID& id);
    bool isWornOutfit(const LLUUID& id);        // the outfit that is worn now (the base outfit)
    bool isFavoriteOutfit(const LLUUID& id);
}

#endif // PLUS_OUTFITACTIONS_H
