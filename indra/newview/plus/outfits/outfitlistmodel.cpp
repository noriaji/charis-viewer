/**
 * @file outfitlistmodel.cpp
 * @brief Outfit list: the model of My Outfits for a window (research/398 4).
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

#include "outfitlistmodel.h"

#include "llapp.h"
#include "llinventoryfunctions.h"
#include "llviewerinventory.h"

#include <algorithm>

namespace plus::outfits
{
    OutfitListModel::OutfitListModel()
    :   mWatcher(*this),
        mLoader(ContentLoader::Owner{
            [this](const LLUUID& id, const LLInventoryModel::item_array_t& items) { rebuildContents(id, items); },
            [this](const LLUUID& id) { releaseContents(id); },
            [this](const LLUUID& id) { if (id == mSelected) { mSelectedFetched = true; } } })     // its buttons may change
    {
        gInventory.addObserver(&mWatcher);
        mWatching = true;
    }

    OutfitListModel::~OutfitListModel()
    {
        if (mWatching && gInventory.containsObserver(&mWatcher))
        {
            gInventory.removeObserver(&mWatcher);
        }
    }

    const OutfitListModel::Entry* OutfitListModel::find(const LLUUID& id) const
    {
        std::map<LLUUID, std::size_t>::const_iterator it = mIndex.find(id);
        return it == mIndex.end() ? nullptr : &mEntries[it->second];
    }

    void OutfitListModel::setOptions(bool hierarchy, bool favorites_first)
    {
        if (hierarchy != mHierarchy || favorites_first != mFavoritesFirst)
        {
            mHierarchy = hierarchy;
            mFavoritesFirst = favorites_first;
            mStructureDirty = true;
        }
    }

    // Marks the rows to be made again when something that decides them changed. Called inside the inventory's
    // notification: only notes, nothing is built here.
    void OutfitListModel::onInventoryChanged(U32 mask)
    {
        if (mStructureDirty || LLApp::isExiting())
        {
            return;
        }
        for (const LLUUID& id : gInventory.getChangedIDs())
        {
            checkChangedId(id, mask);
            if (mStructureDirty)
            {
                return;
            }
        }
    }

    void OutfitListModel::checkChangedId(const LLUUID& id, U32 mask)
    {
        const bool structural = (mask & (LLInventoryObserver::ADD | LLInventoryObserver::REMOVE |
                                         LLInventoryObserver::STRUCTURE | LLInventoryObserver::LABEL)) != 0;
        std::map<LLUUID, std::size_t>::const_iterator it = mIndex.find(id);
        LLViewerInventoryCategory* cat = gInventory.getCategory(id);
        if (it != mIndex.end())
        {
            // a row of the list changed: its name, its place, or only its favorite mark
            Entry& entry = mEntries[it->second];
            if (!cat || cat->getName() != entry.name || cat->getParentUUID() != entry.inv_parent ||
                isOutfitFolder(cat) == entry.folder)
            {
                mStructureDirty = true;
            }
            else if (cat->getIsFavorite() != entry.favorite)
            {
                entry.favorite = cat->getIsFavorite();
                if (mFavoritesFirst)
                {
                    mStructureDirty = true;     // the order changes
                }
                bump();
            }
            return;
        }
        if (cat)
        {
            // a folder that is new under My Outfits (or moved there)
            if (structural && mMyOutfits.notNull() && gInventory.isObjectDescendentOf(id, mMyOutfits))
            {
                mStructureDirty = true;
            }
            return;
        }
        // an item put into a folder row can turn an old style outfit folder into an outfit
        const LLViewerInventoryItem* item = gInventory.getItem(id);
        if (item)
        {
            const Entry* parent = find(item->getParentUUID());
            if (parent && parent->folder)
            {
                mStructureDirty = true;
            }
        }
    }

    // The rows from the inventory: every outfit, and in the hierarchical view every folder of outfits, in order.
    void OutfitListModel::refresh()
    {
        mStructureDirty = false;
        mMyOutfits = myOutfitsId();
        mFolders.restore(mMyOutfits);

        std::vector<Entry> entries;
        if (mMyOutfits.notNull())
        {
            LLInventoryModel::cat_array_t cats;
            LLInventoryModel::item_array_t items;
            LLIsType is_category(LLAssetType::AT_CATEGORY);
            gInventory.collectDescendentsIf(mMyOutfits, cats, items, LLInventoryModel::EXCLUDE_TRASH, is_category);
            entries.reserve(cats.size());
            for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
            {
                const bool outfit = isOutfitFolder(cat.get());
                if (!outfit && !mHierarchy)
                {
                    continue;
                }
                Entry entry;
                entry.id = cat->getUUID();
                entry.name = cat->getName();
                entry.key = entry.name;
                LLStringUtil::toUpper(entry.key);
                entry.folder = !outfit;
                entry.favorite = cat->getIsFavorite();
                entry.inv_parent = cat->getParentUUID();
                if (mHierarchy)
                {
                    const bool in_folders = folderPath(entry.id, mMyOutfits, entry.parent, entry.path, entry.ids);
                    if (!in_folders)
                    {
                        if (entry.folder)
                        {
                            continue;   // a folder inside an outfit: no row (as the XUI list)
                        }
                        entry.path.assign(1, entry.name);   // an outfit that stands alone at the top
                        entry.ids.assign(1, entry.id);
                        entry.parent.setNull();
                    }
                }
                entries.push_back(std::move(entry));
            }
        }

        const bool favorites_first = mFavoritesFirst;
        std::sort(entries.begin(), entries.end(), [favorites_first](const Entry& a, const Entry& b)
        {
            const RowView<LLUUID> view_a{ &a.path, &a.ids, &a.name, &a.id, a.favorite, a.folder };
            const RowView<LLUUID> view_b{ &b.path, &b.ids, &b.name, &b.id, b.favorite, b.folder };
            return rowLess(view_a, view_b, favorites_first, [](const std::string& x, const std::string& y)
            {
                return LLStringUtil::compareDict(x, y);
            });
        });

        // the contents loader follows the outfits (not the folder rows)
        std::set<LLUUID> now_outfits;
        for (const Entry& entry : entries)
        {
            if (!entry.folder)
            {
                now_outfits.insert(entry.id);
            }
        }
        std::vector<LLUUID> gone;
        for (const Entry& entry : mEntries)
        {
            if (!entry.folder && now_outfits.count(entry.id) == 0)
            {
                gone.push_back(entry.id);
            }
        }
        mEntries = std::move(entries);
        mIndex.clear();
        for (std::size_t i = 0; i < mEntries.size(); ++i)
        {
            mIndex[mEntries[i].id] = i;
            // an outfit that was renamed while a filter is applied: its search name follows
            const std::map<LLUUID, SearchKeys>::iterator keys = mKeys.find(mEntries[i].id);
            if (keys != mKeys.end() && keys->second.name != mEntries[i].key)
            {
                keys->second.name = mEntries[i].key;
                mMatchDirty.insert(mEntries[i].id);
            }
        }
        for (const LLUUID& id : gone)
        {
            mLoader.forget(id);
            mKeys.erase(id);
            mMatchDirty.erase(id);
            mMatched.erase(id);
            mShownIds.erase(id);
        }
        for (const LLUUID& id : now_outfits)
        {
            mLoader.track(id);
        }
        bump();
    }

    void OutfitListModel::pump()
    {
        if (mDebounce.due(LLTimer::getTotalSeconds()))
        {
            applyFilter();
        }
        mLoader.pump();
        if (mStructureDirty)
        {
            refresh();
        }
        if (!mDebounce.pending())
        {
            updateMatches();
        }
    }

    bool OutfitListModel::isOpen(const LLUUID& id) const
    {
        const Entry* entry = find(id);
        if (!entry)
        {
            return false;
        }
        return entry->folder ? mFolders.isOpen(id) : mLoader.isOpen(id);
    }

    bool OutfitListModel::isShown(const Entry& entry) const
    {
        if (!mFilter.empty())
        {
            return !entry.folder && mShownIds.count(entry.id) > 0;
        }
        return !mHierarchy || rowShownIn(entry.id, mMyOutfits, mFolders.open());
    }

    void OutfitListModel::setOpen(const LLUUID& id, bool open, OpenBy by)
    {
        const Entry* entry = find(id);
        if (!entry)
        {
            return;
        }
        if (entry->folder)
        {
            mFolders.setByUser(id, open);
            mFolders.store(mMyOutfits);
        }
        else
        {
            mLoader.setOpen(id, open, by);
        }
        bump();
    }

    void OutfitListModel::setAllOpen(bool open)
    {
        std::set<LLUUID> folders;
        std::vector<LLUUID> outfits;
        for (const Entry& entry : mEntries)
        {
            if (entry.folder)
            {
                folders.insert(entry.id);
            }
            else
            {
                outfits.push_back(entry.id);
            }
        }
        mFolders.setAll(folders, open);
        mFolders.store(mMyOutfits);
        for (const LLUUID& id : outfits)
        {
            if (mLoader.isOpen(id) != open)
            {
                mLoader.setOpen(id, open, OpenBy::Batch);   // the requests wait in the pool
            }
        }
        bump();
    }

    void OutfitListModel::openAncestors(const LLUUID& id)
    {
        bool changed = false;
        LLUUID parent = parentFolder(id, mMyOutfits);
        for (int guard = 0; parent.notNull() && guard < 32; ++guard)
        {
            changed = mFolders.openByProgram(parent) || changed;
            parent = parentFolder(parent, mMyOutfits);
        }
        if (changed)
        {
            bump();
        }
    }

    const LLInventoryModel::item_array_t* OutfitListModel::items(const LLUUID& id) const
    {
        std::map<LLUUID, LLInventoryModel::item_array_t>::const_iterator it = mContents.find(id);
        return it == mContents.end() ? nullptr : &it->second;
    }

    void OutfitListModel::rebuildContents(const LLUUID& id, const LLInventoryModel::item_array_t& items)
    {
        const bool searching = mLoader.searching();
        // Only an outfit that is open or shown by the filter keeps its items; the filter's other outfits keep names only
        const bool keep = mLoader.isOpen(id) || mShownIds.count(id) > 0;
        if (!keep && !searching)
        {
            releaseContents(id);
            return;
        }
        LLInventoryModel::item_array_t sorted = items;
        std::sort(sorted.begin(), sorted.end(),
                  [](const LLPointer<LLViewerInventoryItem>& a, const LLPointer<LLViewerInventoryItem>& b)
        {
            const int c = LLStringUtil::compareDict(a->getName(), b->getName());
            return c != 0 ? c < 0 : a->getUUID() < b->getUUID();
        });
        if (searching)
        {
            // the match is decided from these, once per build (the keys are in the order of the sorted items)
            SearchKeys keys;
            const Entry* entry = find(id);
            keys.name = entry ? entry->key : std::string();
            keys.items.reserve(sorted.size());
            for (const LLPointer<LLViewerInventoryItem>& item : sorted)
            {
                keys.items.push_back(item->getName());
                LLStringUtil::toUpper(keys.items.back());
            }
            mKeys[id] = std::move(keys);
            mMatchDirty.insert(id);
        }
        if (keep)
        {
            mContents[id] = std::move(sorted);
            bump();
        }
        else
        {
            releaseContents(id);
        }
    }

    void OutfitListModel::releaseContents(const LLUUID& id)
    {
        if (mContents.erase(id) > 0)
        {
            bump();
        }
    }

    bool OutfitListModel::itemShown(const LLUUID& outfit_id, std::size_t index) const
    {
        if (mFilter.empty() || mShowWhole)
        {
            return true;
        }
        std::map<LLUUID, SearchKeys>::const_iterator keys = mKeys.find(outfit_id);
        if (keys == mKeys.end())
        {
            return true;
        }
        return keys->second.nameMatches(mFilterUpper) ||
               (index < keys->second.items.size() && keys->second.items[index].find(mFilterUpper) != std::string::npos);
    }

    void OutfitListModel::setFilter(const std::string& text, bool show_whole_outfit)
    {
        if (text == mTyped && show_whole_outfit == mTypedWhole)
        {
            return;
        }
        const bool only_whole = (text == mTyped);
        mTyped = text;
        mTypedWhole = show_whole_outfit;
        if (text.empty() || only_whole)
        {
            applyFilter();      // a cleared filter or the whole-outfit switch: no waiting
        }
        else
        {
            mDebounce.touch(LLTimer::getTotalSeconds());
        }
    }

    // The typed filter becomes the applied one: every outfit's names are taken from the data (the loader builds them all
    // once), then the matches are worked out.
    void OutfitListModel::applyFilter()
    {
        mDebounce.clear();
        if (mTyped == mFilter && mTypedWhole == mShowWhole)
        {
            return;
        }
        const bool changed_text = mTyped != mFilter;
        mFilter = mTyped;
        mFilterUpper = mFilter;
        LLStringUtil::toUpper(mFilterUpper);
        mShowWhole = mTypedWhole;
        if (changed_text)
        {
            mMatched.clear();
            mMatchDirty.clear();
            mMore = 0;
            mLoader.setSearch(!mFilter.empty());
            if (mFilter.empty())
            {
                mKeys.clear();
                mShownIds.clear();
            }
            else
            {
                // (the outfits shown by the last filter stay in mShownIds: the new matches are compared with them, so
                // an outfit shown by both keeps its items)
                for (const Entry& entry : mEntries)
                {
                    if (!entry.folder)
                    {
                        mMatchDirty.insert(entry.id);
                    }
                }
                updateMatches(true);
            }
        }
        bump();
    }

    // The matches of the outfits that changed, again; the first kMaxSearchResults are shown (their items kept), the
    // rest counted. Nothing is done when the set of matches stays what it was.
    void OutfitListModel::updateMatches(bool applied)
    {
        if (mMatchDirty.empty())
        {
            return;
        }
        if (mFilter.empty())
        {
            mMatchDirty.clear();
            return;
        }
        const double started = LLTimer::getTotalSeconds();
        bool changed = false;
        for (const LLUUID& id : mMatchDirty)
        {
            const Entry* entry = find(id);
            if (!entry || entry->folder)
            {
                changed |= mMatched.erase(id) > 0;
                continue;
            }
            std::map<LLUUID, SearchKeys>::const_iterator keys = mKeys.find(id);
            const bool matches = keys != mKeys.end() ? keys->second.matches(mFilterUpper)
                                                     : entry->key.find(mFilterUpper) != std::string::npos;
            changed |= matches ? mMatched.insert(id).second : mMatched.erase(id) > 0;
        }
        mMatchDirty.clear();
        if (!changed && !applied)
        {
            return;
        }
        std::vector<std::pair<std::string, LLUUID>> matched;
        matched.reserve(mMatched.size());
        for (const LLUUID& id : mMatched)
        {
            const Entry* entry = find(id);
            matched.emplace_back(entry ? entry->key : std::string(), id);
        }
        const SearchResult<LLUUID> result = pickShown(std::move(matched), kMaxSearchResults);
        const std::set<LLUUID> new_shown(result.shown.begin(), result.shown.end());
        const ShownDiff<LLUUID> diff = diffShown(mShownIds, new_shown);
        std::vector<LLUUID> changed_ids = diff.hide;
        changed_ids.insert(changed_ids.end(), diff.show.begin(), diff.show.end());
        mShownIds = new_shown;
        mMore = result.more;
        for (const LLUUID& id : changed_ids)
        {
            mLoader.rebuildNow(id);     // builds the items of a match that is shown now, drops the ones of the others
        }
        bump();
        // One line each time the filter is applied; the updates that arrivals make are only counted (told every 20th)
        ++mSearchUpdates;
        if (applied || mSearchUpdates % 20 == 0)
        {
            LL_INFOS("PlusOutfits") << "outfit search (" << mFilter.size() << " chars): " << mMatched.size()
                                    << " matches (" << mShownIds.size() << " shown, " << mMore << " more), "
                                    << changed_ids.size() << " built or dropped, " << mEntries.size() << " rows, "
                                    << mLoader.requestCount() << " requests so far, " << mSearchUpdates << " updates, "
                                    << (LLTimer::getTotalSeconds() - started) * 1000.0 << " ms"
                                    << (applied ? " (applied)" : " (arrivals)") << LL_ENDL;
        }
    }
}
