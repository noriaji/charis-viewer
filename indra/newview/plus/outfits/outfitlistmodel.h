/**
 * @file outfitlistmodel.h
 * @brief Outfit list: the model of My Outfits for a window (the RmlUi window): the outfit and folder rows, their order,
 *        which folders and outfits are open, the filter, and the contents of the open outfits (research/398 4).
 *        The model owns no widget; the window shows what it says whenever version() changes.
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

#ifndef PLUS_OUTFITLISTMODEL_H
#define PLUS_OUTFITLISTMODEL_H

#include "outfitcontents.h"
#include "outfitfolders.h"
#include "outfitlistlogic.h"

#include "llinventoryobserver.h"
#include "llinventorymodel.h"
#include "lluuid.h"

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace plus::outfits
{
    class OutfitListModel
    {
    public:
        // One row of My Outfits: an outfit, or a folder of outfits (hierarchical view only).
        struct Entry
        {
            LLUUID id;
            std::string name;
            std::string key;                // the name in one case, made once (the search compares it)
            bool folder = false;
            bool favorite = false;
            std::vector<std::string> path;  // names from the top folder to this row (empty: the flat view)
            std::vector<LLUUID> ids;        // the id of every name in path
            LLUUID parent;                  // the folder row above (null at the top level)
            LLUUID inv_parent;              // the inventory folder it is in (a change of it makes the rows again)
        };

        OutfitListModel();
        ~OutfitListModel();
        OutfitListModel(const OutfitListModel&) = delete;
        OutfitListModel& operator=(const OutfitListModel&) = delete;

        // Once a frame (cheap when nothing is going on): the inventory's changes, requests, timeouts.
        void pump();
        // Bumped at every change a window has to show (rows, order, open state, contents, filter).
        unsigned version() const { return mVersion; }

        // The view settings (OutfitListShowFolders, OutfitListSortOrder). Rows are made again when they change.
        void setOptions(bool hierarchy, bool favorites_first);

        // The rows, in order. The filter and the open folders decide which are shown (isShown).
        const std::vector<Entry>& entries() const { return mEntries; }
        const Entry* find(const LLUUID& id) const;
        bool isShown(const Entry& entry) const;
        bool isOpen(const LLUUID& id) const;
        // Folders: the user opens or closes it (kept per account). Outfits: opening builds the contents from the data and
        // asks for them when they are not there (one request); closing drops them.
        void setOpen(const LLUUID& id, bool open, OpenBy by = OpenBy::User);
        // The outfit is selected without being opened: its data is asked for (see ContentLoader::fetchOnly).
        void touch(const LLUUID& id) { mLoader.fetchOnly(id); }
        // "Expand all" / "Collapse all" (the requests of the outfits it opens wait in the pool).
        void setAllOpen(bool open);
        // The folders above an outfit are opened so that it is shown (not saved).
        void openAncestors(const LLUUID& id);

        // The contents of an outfit that is open or shown by the filter, in order. Null: not built (an outfit that is
        // only looked into by the filter keeps its names, not its items).
        const LLInventoryModel::item_array_t* items(const LLUUID& id) const;
        // With a filter applied: is the index-th item of items(outfit_id) shown (all of them when the whole outfit is
        // asked for or its name matches; otherwise the items that match).
        bool itemShown(const LLUUID& outfit_id, std::size_t index) const;
        View view(const LLUUID& id) const { return mLoader.view(id); }
        View contentView(const LLUUID& id) const { return mLoader.contentView(id); }

        // The filter text (case does not matter), as typed: it is applied when the typing has stopped (about 150 ms; at
        // once when it is cleared or only "show the whole outfit" changed). While one is applied the folder rows are
        // hidden and an outfit is shown when its name or one of its items matches, decided from the inventory's data
        // (the outfits that are not there are asked for in the background, at most four requests out). Only the first
        // kMaxSearchResults matches are shown; searchMore() counts the rest.
        void setFilter(const std::string& text, bool show_whole_outfit);
        const std::string& filter() const { return mFilter; }       // the applied one
        bool showWhole() const { return mShowWhole; }
        std::size_t searchMore() const { return mMore; }

        // The outfit the window has selected. When the data of that outfit becomes all there (it was asked for without
        // opening it), takeSelectedFetched() is true once: the window works out its buttons again. The version is not
        // raised for it (nothing in the rows changed).
        void setSelected(const LLUUID& id)
        {
            if (id != mSelected)
            {
                mSelected = id;
                mSelectedFetched = false;
            }
        }
        bool takeSelectedFetched()
        {
            const bool fetched = mSelectedFetched;
            mSelectedFetched = false;
            return fetched;
        }

        std::size_t requestCount() const { return mLoader.requestCount(); }

    private:
        class Watcher : public LLInventoryObserver
        {
        public:
            explicit Watcher(OutfitListModel& model) : mModel(model) {}
            void changed(U32 mask) override { mModel.onInventoryChanged(mask); }

        private:
            OutfitListModel& mModel;
        };

        void onInventoryChanged(U32 mask);
        void refresh();
        void rebuildContents(const LLUUID& id, const LLInventoryModel::item_array_t& items);
        void releaseContents(const LLUUID& id);
        void applyFilter();
        void updateMatches(bool applied = false);
        void checkChangedId(const LLUUID& id, U32 mask);
        void bump() { ++mVersion; }

        std::vector<Entry> mEntries;
        std::map<LLUUID, std::size_t> mIndex;           // id -> place in mEntries
        std::map<LLUUID, LLInventoryModel::item_array_t> mContents;   // the open outfits' items (sorted), all of them
        LLUUID mMyOutfits;
        OpenFolders mFolders;
        Watcher mWatcher;
        ContentLoader mLoader;
        std::string mFilter;            // applied
        std::string mFilterUpper;
        std::string mTyped;             // as typed (applied after a pause)
        bool mTypedWhole = true;
        Debounce mDebounce;
        std::map<LLUUID, SearchKeys> mKeys;     // while a filter is applied: every outfit's folded names (items in the order of mContents)
        std::set<LLUUID> mMatchDirty;           // outfits whose match is worked out again (once a frame)
        std::set<LLUUID> mMatched;
        std::set<LLUUID> mShownIds;             // the first kMaxSearchResults matches
        std::size_t mMore = 0;
        std::size_t mSearchUpdates = 0;     // updates of the matches by arrivals (counted for the log)
        LLUUID mSelected;
        bool mSelectedFetched = false;
        bool mShowWhole = true;
        bool mHierarchy = true;
        bool mFavoritesFirst = false;
        bool mStructureDirty = true;
        bool mWatching = false;
        unsigned mVersion = 1;
    };
}

#endif // PLUS_OUTFITLISTMODEL_H
