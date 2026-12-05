/**
 * @file invthumbtip.h
 * @brief The picture a folder shows in its tooltip (and in the inventory detail pane), and the
 *        switch and delay of inventory thumbnail tooltips (Firestorm's settings).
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

#ifndef PLUS_INVTHUMBTIP_H
#define PLUS_INVTHUMBTIP_H

#include "lluuid.h"
#include "llrect.h"

class LLViewerInventoryCategory;

namespace plus
{
namespace invthumbtip
{
    // The picture a folder shows: the one registered as its thumbnail, else the texture asset of the first texture
    // directly in it (the first by name, compared as the lists compare; a link counts as the texture it points to).
    // Null when it has none. 'registered' tells which of the two it is: a stand-in is only a hint of what is in the
    // folder, so the places that show one keep it small (STAND_IN_SIZE; the tooltip: "plus_stand_in" in its params).
    // 'textures' is how many textures (links counted) lie directly in the folder.
    struct FolderPicture
    {
        LLUUID id;
        bool   registered = false;
        S32    textures   = 0;
    };
    constexpr S32 STAND_IN_SIZE = 256;   // the size a folder's stand-in picture is kept at (a power of two)
    FolderPicture folderPicture(const LLViewerInventoryCategory* category);

    // FSShowInventoryThumbnailTooltips: the tooltips with a picture are on.
    bool tipsOn();

    // How long the mouse rests before a picture tooltip shows (FSInventoryThumbnailTooltipsDelay); the short
    // ToolTipFastDelay while another tooltip is still showing.
    F32 tipDelay();

    // The picture the tooltip of this folder shows: its registered thumbnail, else the first texture in it
    // (PlusInvFolderFirstImageTip on), else, as the official viewer does, the one texture of an outfit that has just
    // one. id null: none, so the tooltip has no picture. The search is kept (per folder, until its version or its
    // number of items changes, or a few seconds pass), as the tooltip is asked every frame the mouse rests.
    FolderPicture tipPicture(const LLUUID& category_id);

    // The gallery ("large icons") view: a folder that has a picture (as folderPicture() tells) is drawn as a simple
    // folder with the whole picture inside it, in a tile of the same size as the tile of an image alone.
    // PlusInvGalleryFolderPicture (settings_plus.xml, on by default).
    bool galleryFolderOn();
    constexpr S32 GALLERY_PICTURE_SIZE = 96;   // the picture's side in the folder, in a tile 128 wide (it is fetched and kept only as large)
    // Where the picture goes, the folder behind it, and the favourite star, for a tile of this rect (in the item's
    // coordinates). 'star' is the star's rect as the XML gives it (its size is kept).
    LLRect galleryPictureRect(const LLRect& tile);
    LLRect galleryStarRect(const LLRect& tile, const LLRect& star);
    // alpha: as the item's picture is drawn (LLThumbnailCtrl: 1 in an active window, else the item's current
    // transparency; as in the official viewer a cut item is not faint in an active window). favourite: the
    // star's rect when it shows (it gets a dark ground, as it is grey on yellow), else null.
    void drawGalleryFolder(const LLRect& tile, F32 alpha, const LLRect* favourite);

    // The tiles ask for the contents of a folder whose contents are not known: at most MAX_FETCHES_PER_FOLDER times (while the
    // list remembers it), not the same folder again within
    // FETCH_AGAIN_SECONDS (a tile is made again every time the window enters a folder, and a folder whose count the
    // server keeps wrong never gets complete), and at most MAX_FETCH_PER_SECOND folders a second. 'now' is seconds.
    constexpr F64 FETCH_AGAIN_SECONDS = 60.0;
    constexpr S32 MAX_FETCH_PER_SECOND = 4;
    constexpr S32 MAX_FETCHES_PER_FOLDER = 3;   // a folder that never gets complete (the server's count is wrong) is given up
    bool mayFetchFolder(const LLUUID& folder_id, F64 now);

    // How often the picture is looked for again whatever the folder's version and size say (a link in the folder
    // can change its target without changing either).
    constexpr F64 PICTURE_RECHECK_SECONDS = 10.0;

    // Whether the folder has a picture for the gallery (a registered one, or the first image in it; false while the
    // switch is off, for a link, and for what is not a folder). The inventory filter sorts the large icons view by it
    // (the grid takes the folders with a picture, the list under it the others), so the grid and the list agree.
    // The answer is kept per folder (until its version or its number of items changes, or PICTURE_RECHECK_SECONDS
    // pass): a filter is asked for every folder at each change of the filter.
    bool hasGalleryPicture(const LLUUID& category_id);
    // The answer for this folder is asked again at the next call (its picture was seen to change).
    void forgetGalleryPicture(const LLUUID& category_id);
    // The time of the next such look for this folder: PICTURE_RECHECK_SECONDS later, and up to the same again by the
    // folder (tiles made together do not all look in the same frame).
    F64 pictureRecheckAt(const LLUUID& folder_id, F64 now);
}
}

#endif // PLUS_INVTHUMBTIP_H
