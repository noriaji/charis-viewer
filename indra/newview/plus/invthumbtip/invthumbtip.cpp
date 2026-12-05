/**
 * @file invthumbtip.cpp
 * @brief The picture a folder shows in its tooltip; the switch and delay of picture tooltips.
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

#include "plus/invthumbtip/invthumbtip.h"

#include "llcontrol.h"
#include "llrender2dutils.h"
#include "llfoldertype.h"
#include "lltimer.h"
#include "lluicolortable.h"
#include "llinventorymodel.h"
#include "lltooltip.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"

#include <unordered_map>

namespace plus
{
namespace invthumbtip
{
    namespace
    {
        // A folder's first texture is searched again when its version or its number of items changes, and at the
        // latest after this many seconds (a rename changes neither): a folder of thousands of items is walked at
        // each search, and the tooltip asks every frame the mouse rests on it.
        constexpr F64 CACHE_SECONDS = 5.0;
    }

    FolderPicture folderPicture(const LLViewerInventoryCategory* category)
    {
        if (!category)
        {
            return {};
        }
        if (category->getThumbnailUUID().notNull())
        {
            return { category->getThumbnailUUID(), true, 0 };
        }
        LLInventoryModel::cat_array_t* cats  = nullptr;
        LLInventoryModel::item_array_t* items = nullptr;
        gInventory.getDirectDescendentsOf(category->getUUID(), cats, items);
        if (!items)
        {
            return {};
        }
        const LLViewerInventoryItem* first = nullptr;
        S32 textures = 0;
        for (const LLPointer<LLViewerInventoryItem>& entry : *items)
        {
            const LLViewerInventoryItem* item = entry.get();
            if (item && item->getIsLinkType())
            {
                item = item->getLinkedItem();
            }
            if (item && item->getType() == LLAssetType::AT_TEXTURE && item->getAssetUUID().notNull())
            {
                ++textures;
                if (!first || LLStringUtil::compareDict(item->getName(), first->getName()) < 0)
                {
                    first = item;
                }
            }
        }
        return { first ? first->getAssetUUID() : LLUUID::null, false, textures };
    }

    bool tipsOn()
    {
        static LLCachedControl<bool> on(gSavedSettings, "FSShowInventoryThumbnailTooltips", true);
        return on;
    }

    F32 tipDelay()
    {
        static LLCachedControl<F32> delay(gSavedSettings, "FSInventoryThumbnailTooltipsDelay", 0.7f);
        static LLCachedControl<F32> fast(gSavedSettings, "ToolTipFastDelay", 0.1f);
        return LLToolTipMgr::instance().toolTipVisible() ? fast() : delay();
    }

    FolderPicture tipPicture(const LLUUID& category_id)
    {
        static LLCachedControl<bool> firstImage(gSavedSettings, "PlusInvFolderFirstImageTip", true);
        static LLUUID        cachedId;
        static S32           cachedVersion = 0;
        static S32           cachedCount   = 0;
        static F64           cachedTime    = 0.0;
        static FolderPicture cachedPicture;

        const LLViewerInventoryCategory* category = gInventory.getCategory(category_id);
        if (!category)
        {
            return {};
        }
        if (category->getThumbnailUUID().notNull())
        {
            return { category->getThumbnailUUID(), true, 0 };   // one look: not kept
        }
        // Without the first-image switch only an outfit with exactly one texture shows it (the official rule).
        const bool outfit = category->getPreferredType() == LLFolderType::FT_OUTFIT;
        if (!firstImage && !outfit)
        {
            return {};
        }
        const F64 now = LLTimer::getTotalSeconds();
        if (cachedId != category_id || cachedVersion != category->getVersion()
            || cachedCount != category->getDescendentCount() || now - cachedTime >= CACHE_SECONDS)
        {
            cachedId      = category_id;
            cachedVersion = category->getVersion();
            cachedCount   = category->getDescendentCount();
            cachedTime    = now;
            cachedPicture = folderPicture(category);
        }
        if (!firstImage && cachedPicture.textures != 1)
        {
            return {};
        }
        return cachedPicture;
    }

    bool galleryFolderOn()
    {
        static LLCachedControl<bool> on(gSavedSettings, "PlusInvGalleryFolderPicture", true);
        return on;
    }

    namespace
    {
        constexpr S32 FOLDER_SIDE_MARGIN   = 2;
        constexpr S32 FOLDER_BOTTOM_MARGIN = 4;
        constexpr S32 FOLDER_TOP_MARGIN    = 12;   // from the top of the tile to the top of the body (the tab stands in it)
        constexpr S32 FOLDER_TAB_WIDTH     = 56;
        constexpr S32 FOLDER_TAB_HEIGHT    = 12;

        LLRect folderBody(const LLRect& tile)
        {
            return LLRect(tile.mLeft + FOLDER_SIDE_MARGIN, tile.mTop - FOLDER_TOP_MARGIN,
                          tile.mRight - FOLDER_SIDE_MARGIN, tile.mBottom + FOLDER_BOTTOM_MARGIN);
        }
    }

    LLRect galleryPictureRect(const LLRect& tile)
    {
        const LLRect body = folderBody(tile);
        const S32 left    = body.mLeft + (body.getWidth() - GALLERY_PICTURE_SIZE) / 2;
        const S32 bottom  = body.mBottom + (body.getHeight() - GALLERY_PICTURE_SIZE) / 2;
        return LLRect(left, bottom + GALLERY_PICTURE_SIZE, left + GALLERY_PICTURE_SIZE, bottom);
    }

    LLRect galleryStarRect(const LLRect& tile, const LLRect& star)
    {
        constexpr S32 CORNER_MARGIN = 4;
        const S32 right = tile.mRight - CORNER_MARGIN;
        const S32 top   = tile.mTop - CORNER_MARGIN;
        return LLRect(right - star.getWidth(), top, right, top - star.getHeight());
    }

    void drawGalleryFolder(const LLRect& tile, F32 alpha, const LLRect* favourite)
    {
        // names for the colours (the skin may set them); the values here are the defaults
        static const LLUIColor tabColor   = LLUIColorTable::instance().getColor("PsInvFolderTab", LLColor4(0.94f, 0.66f, 0.10f, 1.f));
        static const LLUIColor bodyColor  = LLUIColorTable::instance().getColor("PsInvFolderBody", LLColor4(0.99f, 0.78f, 0.22f, 1.f));
        static const LLUIColor frontColor = LLUIColorTable::instance().getColor("PsInvFolderFront", LLColor4(1.f, 0.86f, 0.42f, 1.f));
        static const LLUIColor frameColor = LLUIColorTable::instance().getColor("PsInvFolderFrame", LLColor4(1.f, 1.f, 1.f, 0.9f));
        static const LLUIColor starGround = LLUIColorTable::instance().getColor("PsInvFolderStar", LLColor4(0.1f, 0.12f, 0.18f, 0.8f));

        const LLRect body = folderBody(tile);
        const LLRect pic  = galleryPictureRect(tile);
        gl_rect_2d(LLRect(body.mLeft, body.mTop + FOLDER_TAB_HEIGHT, body.mLeft + FOLDER_TAB_WIDTH, body.mTop - 2), tabColor.get() % alpha, true);
        gl_rect_2d(body, bodyColor.get() % alpha, true);
        // the front of the folder: the strip below the picture
        gl_rect_2d(LLRect(body.mLeft, pic.mBottom - 2, body.mRight, body.mBottom), frontColor.get() % alpha, true);
        if (favourite)
        {
            LLRect ground = *favourite;
            ground.stretch(1);
            gl_rect_2d(ground, starGround.get() % alpha, true);
        }
        LLRect frame = pic;
        frame.stretch(1);
        gl_rect_2d(frame, frameColor.get() % alpha, false);
    }

    F64 pictureRecheckAt(const LLUUID& folder_id, F64 now)
    {
        return now + PICTURE_RECHECK_SECONDS * (1.0 + (folder_id.mData[0] % 8) / 8.0);
    }

    namespace
    {
        struct PictureAnswer
        {
            S32  version = 0;
            S32  count   = 0;
            S32  held    = 0;   // the items the viewer has (the server's count does not change when they arrive)
            F64  at      = 0.0;
            bool has     = false;
        };
        constexpr size_t MAX_ANSWERS = 20000;
        std::unordered_map<LLUUID, PictureAnswer> sAnswers;   // UI thread only
    }

    bool hasGalleryPicture(const LLUUID& category_id)
    {
        if (!galleryFolderOn())
        {
            return false;
        }
        const LLViewerInventoryCategory* category = gInventory.getCategory(category_id);
        if (!category)
        {
            return false;
        }
        const F64 now = LLTimer::getTotalSeconds();
        const auto found = sAnswers.find(category_id);
        if (found != sAnswers.end() && found->second.version == category->getVersion()
            && found->second.count == category->getDescendentCount() && found->second.held == category->getViewerDescendentCount()
            && now - found->second.at < PICTURE_RECHECK_SECONDS)
        {
            return found->second.has;
        }
        if (sAnswers.size() >= MAX_ANSWERS)
        {
            sAnswers.clear();
        }
        PictureAnswer& answer = sAnswers[category_id];
        answer.version = category->getVersion();
        answer.count   = category->getDescendentCount();
        answer.held    = category->getViewerDescendentCount();
        answer.at      = now;
        answer.has     = folderPicture(category).id.notNull();
        return answer.has;
    }

    void forgetGalleryPicture(const LLUUID& category_id)
    {
        sAnswers.erase(category_id);
    }

    bool mayFetchFolder(const LLUUID& folder_id, F64 now)
    {
        constexpr size_t MAX_REMEMBERED = 4096;
        struct Asked
        {
            F64 at = 0.0;   // when the folder was asked for the last time
            S32 times = 0;
        };
        static std::unordered_map<LLUUID, Asked> asked;
        static F64 windowStart = 0.0;
        static S32 windowCount = 0;

        const auto it = asked.find(folder_id);
        if (it != asked.end() && (now - it->second.at < FETCH_AGAIN_SECONDS || it->second.times >= MAX_FETCHES_PER_FOLDER))
        {
            return false;
        }
        if (now - windowStart >= 1.0)
        {
            windowStart = now;
            windowCount = 0;
        }
        if (windowCount >= MAX_FETCH_PER_SECOND)
        {
            return false;
        }
        if (asked.size() >= MAX_REMEMBERED)
        {
            asked.clear();
        }
        ++windowCount;
        Asked& entry = asked[folder_id];
        entry.at = now;
        ++entry.times;
        return true;
    }
}
}
