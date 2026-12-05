/**
 * @file outfitfolders.cpp
 * @brief Outfit list: the folders of My Outfits as a hierarchy (research/398 5).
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

#include "outfitfolders.h"

#include "outfitcontents.h"
#include "outfitlistlogic.h"

#include "llcallbacklist.h"
#include "llinventorymodel.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llstartup.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "plus/plus.h"

#include <algorithm>

namespace plus::outfits
{
    namespace
    {
        constexpr std::size_t MAX_SAVED_OPEN_FOLDERS = 1024;    // out of reach in practice
        const char* const OPEN_FOLDERS_SETTING = "PlusOutfitOpenFolders";
        constexpr float FLUSH_DELAY = 3.f;      // seconds after the last click before the file is written

        // Drops folders that are gone (deleted, in the Trash) or were moved out of My Outfits, once the inventory is
        // complete; before that a folder that is not loaded yet must stay
        void pruneOpenFolders(std::set<LLUUID>& ids, const LLUUID& my_outfits)
        {
            if (my_outfits.isNull() || !LLInventoryModelBackgroundFetch::instance().isEverythingFetched())
            {
                return;
            }
            const LLUUID trash = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
            for (std::set<LLUUID>::iterator it = ids.begin(); it != ids.end();)
            {
                if (!gInventory.getCategory(*it) || gInventory.isObjectDescendentOf(*it, trash)
                    || !gInventory.isObjectDescendentOf(*it, my_outfits))
                {
                    it = ids.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        }
    }

    LLUUID myOutfitsId()
    {
        return gInventory.findCategoryUUIDForType(LLFolderType::FT_MY_OUTFITS);
    }

    LLUUID parentFolder(const LLUUID& cat_id, const LLUUID& my_outfits)
    {
        LLViewerInventoryCategory* cat = gInventory.getCategory(cat_id);
        if (!cat)
        {
            return LLUUID::null;
        }
        const LLUUID& parent = cat->getParentUUID();
        if (parent == my_outfits)
        {
            return LLUUID::null;
        }
        LLViewerInventoryCategory* parent_cat = gInventory.getCategory(parent);
        return (!parent_cat || isOutfitFolder(parent_cat)) ? LLUUID::null : parent;
    }

    bool folderPath(const LLUUID& cat_id, const LLUUID& my_outfits, LLUUID& parent_id, std::vector<std::string>& path,
                    std::vector<LLUUID>& ids)
    {
        path.clear();
        ids.clear();
        parent_id.setNull();

        LLUUID cur = cat_id;
        for (S32 guard = 0; guard < 32; ++guard)
        {
            LLViewerInventoryCategory* cat = gInventory.getCategory(cur);
            if (!cat)
            {
                return false;
            }
            path.push_back(cat->getName());
            ids.push_back(cur);
            const LLUUID parent = cat->getParentUUID();
            if (cur == cat_id && parent != my_outfits)
            {
                parent_id = parent;
            }
            if (parent == my_outfits)
            {
                std::reverse(path.begin(), path.end());
                std::reverse(ids.begin(), ids.end());
                return true;
            }
            LLViewerInventoryCategory* parent_cat = gInventory.getCategory(parent);
            if (!parent_cat || isOutfitFolder(parent_cat))
            {
                return false;
            }
            cur = parent;
        }
        return false;
    }

    bool rowShownIn(const LLUUID& cat_id, const LLUUID& my_outfits, const std::set<LLUUID>& open_folders)
    {
        return rowShown(cat_id, open_folders, [&my_outfits](const LLUUID& id) { return parentFolder(id, my_outfits); });
    }

    OpenFolders::OpenFolders()
    :   mAlive(std::make_shared<bool>(true))
    {
    }

    OpenFolders::~OpenFolders()
    {
        *mAlive = false;
        flush();
    }

    void OpenFolders::setByUser(const LLUUID& id, bool open)
    {
        if (open)
        {
            mOpen.insert(id);
        }
        else
        {
            mOpen.erase(id);
        }
        mTemp.erase(id);    // the user decided this one
    }

    bool OpenFolders::openByProgram(const LLUUID& id)
    {
        if (mOpen.insert(id).second)
        {
            mTemp.insert(id);   // opened by the program: not saved
            return true;
        }
        return false;
    }

    void OpenFolders::setAll(const std::set<LLUUID>& folders, bool open)
    {
        if (open)
        {
            mOpen.insert(folders.begin(), folders.end());
        }
        else
        {
            mOpen.clear();  // also the ones without a row yet (still loading) or not folders any more
        }
        mTemp.clear();      // all of them were decided by the user
    }

    void OpenFolders::forget(const LLUUID& id)
    {
        mOpen.erase(id);
        mTemp.erase(id);
    }

    void OpenFolders::restore(const LLUUID& my_outfits)
    {
        if (mRestored || !gSavedPerAccountSettings.controlExists(OPEN_FOLDERS_SETTING))
        {
            return;
        }
        mRestored = true;

        const LLSD saved = gSavedPerAccountSettings.getLLSD(OPEN_FOLDERS_SETTING);
        for (LLSD::array_const_iterator it = saved.beginArray(); it != saved.endArray(); ++it)
        {
            const LLUUID id = it->asUUID();
            if (id.notNull())
            {
                mOpen.insert(id);
            }
        }
        pruneOpenFolders(mOpen, my_outfits);    // before any cap: old ids must not take the places of live ones
    }

    void OpenFolders::store(const LLUUID& my_outfits)
    {
        if (!mRestored || !gSavedPerAccountSettings.controlExists(OPEN_FOLDERS_SETTING))
        {
            return; // not restored yet: storing now would overwrite the saved folders
        }
        std::set<LLUUID> ids;
        for (const LLUUID& id : mOpen)
        {
            if (mTemp.count(id) == 0)
            {
                ids.insert(id);
            }
        }
        pruneOpenFolders(ids, my_outfits);

        LLSD array = LLSD::emptyArray();
        for (const LLUUID& id : ids)
        {
            if (array.size() >= (LLSD::Integer)MAX_SAVED_OPEN_FOLDERS)
            {
                break;
            }
            array.append(id);
        }
        gSavedPerAccountSettings.setLLSD(OPEN_FOLDERS_SETTING, array);

        // The file is written a few seconds after the last click (a key held down on a folder row must not write it for
        // every repeat); logout writes it too.
        mDirty = true;
        if (!mFlushQueued)
        {
            mFlushQueued = true;
            std::shared_ptr<bool> alive = mAlive;
            doAfterInterval([this, alive]()
            {
                if (*alive)
                {
                    mFlushQueued = false;
                    flush();
                }
            }, FLUSH_DELAY);
        }
    }

    void OpenFolders::flush()
    {
        if (!mDirty)
        {
            return;
        }
        mDirty = false;
        if (LLStartUp::getStartupState() == STATE_STARTED)
        {
            plus::saveSettingsFile(gSavedPerAccountSettings, gSavedSettings.getString("PerAccountSettingsFile"), true);
        }
    }
}
