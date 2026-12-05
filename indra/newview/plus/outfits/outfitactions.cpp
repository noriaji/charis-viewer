/**
 * @file outfitactions.cpp
 * @brief Outfit list: what the buttons and the right-click menu do to an outfit (research/398 5).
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

#include "outfitactions.h"

#include "llappearancemgr.h"
#include "llfloaterreg.h"
#include "llfloatersidepanelcontainer.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llnotificationsutil.h"
#include "llviewerfoldertype.h"
#include "llviewerinventory.h"

namespace plus::outfits
{
    void wearOutfit(const LLUUID& id)
    {
        if (id.notNull())
        {
            LLAppearanceMgr::instance().replaceCurrentOutfit(id);
        }
    }

    void addOutfit(const LLUUID& id)
    {
        if (id.notNull())
        {
            LLAppearanceMgr::instance().addCategoryToCurrentOutfit(id);
        }
    }

    void takeOffOutfit(const LLUUID& id)
    {
        if (id.notNull())
        {
            LLAppearanceMgr::instance().takeOffOutfit(id);
        }
    }

    void editWornOutfit()
    {
        LLFloaterSidePanelContainer::showPanel("appearance", LLSD().with("type", "edit_outfit"));
    }

    void renameOutfit(const LLUUID& id)
    {
        if (id.notNull())
        {
            LLAppearanceMgr::instance().renameOutfit(id);
        }
    }

    void deleteOutfit(const LLUUID& id)
    {
        if (id.isNull())
        {
            return;
        }
        LLNotificationsUtil::add("DeleteOutfits", LLSD(), LLSD(), [id](const LLSD& notification, const LLSD& response)
        {
            if (LLNotificationsUtil::getSelectedOption(notification, response) == 0 && gInventory.getCategory(id))
            {
                gInventory.removeCategory(id);
            }
        });
    }

    void changeThumbnail(const LLUUID& id)
    {
        if (id.notNull())
        {
            LLFloaterReg::showInstance("change_item_thumbnail", LLSD(id));
        }
    }

    void toggleFavorite(const LLUUID& id)
    {
        if (id.notNull())
        {
            toggle_favorite(id);
        }
    }

    void saveOverOutfit(const LLUUID& id)
    {
        if (id.isNull())
        {
            return;
        }
        LLNotificationsUtil::add("ConfirmOverwriteOutfit", LLSD(), LLSD(), [id](const LLSD& notification, const LLSD& response)
        {
            if (LLNotificationsUtil::getSelectedOption(notification, response) == 0)
            {
                LLAppearanceMgr::getInstance()->onOutfitFolderCreated(id, true);
            }
        });
    }

    void saveWornOutfit(bool as_new)
    {
        if (!as_new && LLAppearanceMgr::getInstance()->updateBaseOutfit())
        {
            return;     // saved over the worn outfit; if that fails the name is asked for anyway
        }
        std::string outfit_name;
        if (!LLAppearanceMgr::getInstance()->getBaseOutfitName(outfit_name))
        {
            outfit_name = LLViewerFolderType::lookupNewCategoryName(LLFolderType::FT_OUTFIT);
        }
        LLSD args;
        args["DESC"] = outfit_name;
        LLNotificationsUtil::add("SaveOutfitAs", args, LLSD(), [](const LLSD& notification, const LLSD& response)
        {
            if (LLNotificationsUtil::getSelectedOption(notification, response) == 0)
            {
                std::string name = response["message"].asString();
                LLStringUtil::trim(name);
                if (!name.empty())
                {
                    LLAppearanceMgr::getInstance()->makeNewOutfitLinks(name);
                }
            }
        });
    }

    void takeOffItems(const std::vector<LLUUID>& item_ids)
    {
        if (!item_ids.empty())
        {
            LLAppearanceMgr::instance().removeItemsFromAvatar(item_ids);
        }
    }

    bool canWearOutfit(const LLUUID& id)
    {
        return id.notNull() && LLAppearanceMgr::instance().getCanReplaceCOF(id);
    }

    bool canAddOutfit(const LLUUID& id)
    {
        return id.notNull() && LLAppearanceMgr::getCanAddToCOF(id);
    }

    bool canTakeOffOutfit(const LLUUID& id)
    {
        return id.notNull() && LLAppearanceMgr::getCanRemoveFromCOF(id);
    }

    bool canRenameOutfit(const LLUUID& id)
    {
        return id.notNull() && get_is_category_renameable(&gInventory, id);
    }

    bool canDeleteOutfit(const LLUUID& id)
    {
        return id.notNull() && LLAppearanceMgr::instance().getCanRemoveOutfit(id);
    }

    bool isWornOutfit(const LLUUID& id)
    {
        return id.notNull() && LLAppearanceMgr::instance().getBaseOutfitUUID() == id;
    }

    bool isFavoriteOutfit(const LLUUID& id)
    {
        LLViewerInventoryCategory* cat = gInventory.getCategory(id);
        return cat && cat->getIsFavorite();
    }
}
