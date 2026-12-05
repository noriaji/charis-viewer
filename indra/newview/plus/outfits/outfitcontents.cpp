/**
 * @file outfitcontents.cpp
 * @brief Outfit list: the contents of outfits built from the inventory's data when they are wanted (research/398 4).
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

#include "outfitcontents.h"

#include "llaisapi.h"
#include "llagent.h"
#include "llapp.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llviewerinventory.h"
#include "llviewerregion.h"
#include "llwearableitemslist.h"

#include <vector>

namespace plus::outfits
{
    namespace
    {
        // The loaders alive, by number: a request's callback finds its loader here or is dropped (a pointer in the
        // callback would dangle when the window went). Leaked on purpose (callbacks may run during shutdown).
        std::map<std::uint64_t, ContentLoader*>& loaders()
        {
            static std::map<std::uint64_t, ContentLoader*>* map = new std::map<std::uint64_t, ContentLoader*>();
            return *map;
        }
        std::uint64_t sNextNumber = 1;

        // LLFindOutfitItems that also counts the links whose target is not loaded (a link's type is its target's: a
        // link without its target is "a link", not clothing, and is left out of the rows).
        class CountingCollector : public LLFindOutfitItems
        {
        public:
            bool operator()(LLInventoryCategory* cat, LLInventoryItem* item) override
            {
                if (LLFindOutfitItems::operator()(cat, item))
                {
                    return true;
                }
                if (item && item->getActualType() == LLAssetType::AT_LINK && item->getType() == LLAssetType::AT_LINK)
                {
                    ++unresolved;
                    unresolvedTargets.push_back(item->getLinkedUUID());
                }
                return false;
            }
            std::size_t unresolved = 0;
            std::vector<LLUUID> unresolvedTargets;
        };
    }

    bool isOutfitFolder(const LLViewerInventoryCategory* cat)
    {
        if (!cat)
        {
            return false;
        }
        if (cat->getPreferredType() == LLFolderType::FT_OUTFIT)
        {
            return true;
        }
        // assumes that the folder is somewhere inside My Outfits
        if (cat->getPreferredType() == LLFolderType::FT_NONE && cat->getDescendentCount() > 3)
        {
            LLInventoryModel::cat_array_t* cats;
            LLInventoryModel::item_array_t* items;
            gInventory.getDirectDescendentsOf(cat->getUUID(), cats, items);
            if (cats && items && cats->empty() // protection against outfits inside
                && items->size() > 3)          // arbitrary: without at least the base parts it is not an outfit
            {
                // An old style outfit, not a subfolder (ideally none is left in My Outfits)
                return true;
            }
        }
        return false;
    }

    DataProbe collectOutfitItems(const LLUUID& cat_id, LLInventoryModel::item_array_t& items,
                                 std::vector<LLUUID>* unresolved_targets)
    {
        items.clear();
        LLInventoryModel::cat_array_t cats;
        CountingCollector collector;
        gInventory.collectDescendentsIf(cat_id, cats, items, LLInventoryModel::EXCLUDE_TRASH, collector);

        DataProbe probe;
        probe.rows = items.size();
        probe.unresolved = collector.unresolved;
        if (unresolved_targets)
        {
            *unresolved_targets = std::move(collector.unresolvedTargets);
        }
        LLViewerInventoryCategory* cat = gInventory.getCategory(cat_id);
        probe.version_known = cat && cat->getVersion() != LLViewerInventoryCategory::VERSION_UNKNOWN;
        probe.complete = gInventory.isCategoryComplete(cat_id);
        return probe;
    }

    ContentLoader::ContentLoader(Owner owner)
    :   mOwner(std::move(owner)),
        mNumber(sNextNumber++),
        mPool(kMaxSearchRequests)
    {
        loaders()[mNumber] = this;
    }

    ContentLoader::~ContentLoader()
    {
        loaders().erase(mNumber);
        if (mObserving && gInventory.containsObserver(this))
        {
            gInventory.removeObserver(this);
        }
    }

    double ContentLoader::now() const
    {
        return LLTimer::getTotalSeconds();
    }

    ContentLoader::Entry* ContentLoader::find(const LLUUID& id)
    {
        std::map<LLUUID, Entry>::iterator it = mCells.find(id);
        return it == mCells.end() ? nullptr : &it->second;
    }

    const ContentLoader::Entry* ContentLoader::find(const LLUUID& id) const
    {
        std::map<LLUUID, Entry>::const_iterator it = mCells.find(id);
        return it == mCells.end() ? nullptr : &it->second;
    }

    void ContentLoader::track(const LLUUID& id)
    {
        if (id.isNull() || mCells.count(id) > 0)
        {
            return;
        }
        Entry& entry = mCells[id];
        entry.serial = mNextSerial++;
        if (!mObserving)
        {
            gInventory.addObserver(this);
            mObserving = true;
        }
        if (mSearching)
        {
            // an outfit that appears while searching is looked into too (built in pump(): the owner is busy adding it)
            LLInventoryModel::item_array_t items;
            entry.probe = collectOutfitItems(id, items);
            if (entry.cell.onSearch(true, entry.probe, now()) & kRequest)
            {
                mPool.want(id);
            }
            noteWanted(id, entry);
            mDirty.insert(id);
        }
    }

    void ContentLoader::noteWanted(const LLUUID& id, const Entry& entry)
    {
        if (entry.cell.wanted())
        {
            mWanted.insert(id);
        }
        else
        {
            mWanted.erase(id);
        }
    }

    void ContentLoader::forget(const LLUUID& id)
    {
        std::map<LLUUID, Entry>::iterator it = mCells.find(id);
        if (it == mCells.end())
        {
            return;
        }
        const bool built = it->second.built;
        mPool.unwant(id);
        if (it->second.pooled)
        {
            mPool.done(id);     // its place in the pool is free now: a late answer finds no entry and is dropped
        }
        mDirty.erase(id);
        mPending.erase(id);
        mWanted.erase(id);
        mRetry.erase(id);
        mClosedRetry.erase(id);
        unwatchTargets(id, it->second);
        mCells.erase(it);
        if (built && mOwner.release)
        {
            mOwner.release(id);
        }
    }

    bool ContentLoader::isOpen(const LLUUID& id) const
    {
        const Entry* entry = find(id);
        return entry && entry->cell.isOpen();
    }

    bool ContentLoader::wanted(const LLUUID& id) const
    {
        const Entry* entry = find(id);
        return entry && entry->cell.wanted();
    }

    View ContentLoader::view(const LLUUID& id) const
    {
        const Entry* entry = find(id);
        return entry ? entry->cell.view(entry->probe) : View::Header;
    }

    View ContentLoader::contentView(const LLUUID& id) const
    {
        const Entry* entry = find(id);
        return entry ? entry->cell.contentView(entry->probe) : View::Header;
    }

    std::size_t ContentLoader::openCount() const
    {
        std::size_t count = 0;
        for (const std::pair<const LLUUID, Entry>& entry : mCells)
        {
            if (entry.second.cell.isOpen())
            {
                ++count;
            }
        }
        return count;
    }

    void ContentLoader::setOpen(const LLUUID& id, bool open, OpenBy by)
    {
        Entry* entry = find(id);
        if (!entry)
        {
            return;
        }
        if (!open)
        {
            entry->cell.onClose();
            if (mRetry.erase(id) > 0)
            {
                mClosedRetry.insert(id);    // it was waiting for the capability: it still needs its data (for the buttons)
            }
            entry->waitSince = -1.0;
            noteWanted(id, *entry);
            releaseIfUnwanted(id, *entry);
            return;
        }
        LLInventoryModel::item_array_t items;
        entry->probe = collectOutfitItems(id, items);
        mClosedRetry.erase(id);     // an open outfit asks for itself
        const unsigned action = entry->cell.onOpen(entry->probe, now());
        noteWanted(id, *entry);
        apply(id, *entry, action, by == OpenBy::User);
    }

    void ContentLoader::fetchOnly(const LLUUID& id)
    {
        Entry* entry = find(id);
        if (!entry || entry->cell.isOpen())
        {
            return;     // an open outfit asks for itself
        }
        LLInventoryModel::item_array_t items;
        entry->probe = collectOutfitItems(id, items);
        if (entry->probe.fetched())
        {
            return;
        }
        // Nothing can be asked yet (after a teleport, before the folder capability): the cell is not touched (opening it
        // would clear a failure and send nothing). Every outfit without a request out waits in mClosedRetry (searched or
        // not, failed or not); pump() calls this again once it can, and the cell decides then whether to ask (a failed
        // one asks again; one that is settled with the folder complete (broken links only) does not).
        if (!requestsPossible())
        {
            if (!entry->cell.pending())
            {
                mClosedRetry.insert(id);
            }
            return;
        }
        // opening is what asks (once: a request that is out is not asked again, and one that came back with broken
        // links is not asked again either); the outfit stays closed
        const bool searched = entry->cell.isSearched();
        const unsigned action = entry->cell.onOpen(entry->probe, now());
        entry->cell.onClose();
        if (searched)
        {
            noteWanted(id, *entry);
        }
        if (action & kRequest)
        {
            send(id, *entry, false);
        }
    }

    void ContentLoader::setSearch(bool on)
    {
        if (mSearching == on)
        {
            return;
        }
        mSearching = on;
        // The cells are walked by id: rebuild() may add or remove outfits of the owner
        std::vector<LLUUID> ids;
        ids.reserve(mCells.size());
        for (const std::pair<const LLUUID, Entry>& entry : mCells)
        {
            ids.push_back(entry.first);
        }
        for (const LLUUID& id : ids)
        {
            Entry* entry = find(id);
            if (!entry)
            {
                continue;
            }
            if (on)
            {
                LLInventoryModel::item_array_t items;
                entry->probe = collectOutfitItems(id, items);
                const unsigned action = entry->cell.onSearch(true, entry->probe, now());
                noteWanted(id, *entry);
                apply(id, *entry, action);
            }
            else
            {
                entry->cell.onSearch(false, entry->probe, now());
                noteWanted(id, *entry);
                if (dropFromQueueOnSearchEnd(entry->cell.isOpen()))
                {
                    mPool.unwant(id);   // an open outfit (a batch "expand all") keeps its place in the queue
                }
                releaseIfUnwanted(id, *entry);
            }
        }
    }

    void ContentLoader::rebuildNow(const LLUUID& id)
    {
        Entry* entry = find(id);
        if (entry && entry->cell.wanted())
        {
            build(id, *entry);
        }
    }

    // Runs what an event asked for. A request for an outfit that is open goes out at once; for one that only the search
    // wants it waits in the pool (at most kMaxSearchRequests out).
    void ContentLoader::apply(const LLUUID& id, Entry& entry, unsigned action, bool immediate)
    {
        if (action & kRebuild)
        {
            build(id, entry);
        }
        if (action & kRequest)
        {
            Entry* now_entry = find(id);    // the owner's rebuild may have removed it
            if (!now_entry)
            {
                return;
            }
            if (now_entry->cell.isOpen() && immediate)
            {
                send(id, *now_entry, false);
            }
            else
            {
                mPool.want(id);
            }
        }
    }

    void ContentLoader::build(const LLUUID& id, Entry& entry)
    {
        LLInventoryModel::item_array_t items;
        std::vector<LLUUID> unresolved;
        entry.probe = collectOutfitItems(id, items, &unresolved);
        LLViewerInventoryCategory* cat = gInventory.getCategory(id);
        entry.version = cat ? cat->getVersion() : 0;
        entry.known = cat ? cat->getViewerDescendentCount() : -1;
        entry.built = true;
        watchTargets(id, entry, items, unresolved);
        mDirty.erase(id);
        if (mOwner.rebuild)
        {
            mOwner.rebuild(id, items);     // the owner may call back into this loader (it is by id: find() again)
        }
    }

    void ContentLoader::releaseIfUnwanted(const LLUUID& id, Entry& entry)
    {
        if (entry.cell.wanted() || !entry.built)
        {
            return;
        }
        entry.built = false;
        mLinks.unwatchLoaded(id);   // (the links that are not loaded stay watched: the data is not all there until they arrive)
        mDirty.erase(id);
        if (mOwner.release)
        {
            mOwner.release(id);
        }
    }

    // The request is registered before it is sent: the answer may come inside the call (no inventory capability)
    bool ContentLoader::send(const LLUUID& id, Entry& entry, bool pooled)
    {
        LLViewerInventoryCategory* cat = gInventory.getCategory(id);
        if (!cat)
        {
            if (pooled)
            {
                mPool.done(id);
            }
            else if (entry.cell.isOpen())
            {
                mRetry.insert(id);      // the folder is not there yet: pump() tries again
            }
            return true;    // (nothing to send: not a reason to stop)
        }
        mRetry.erase(id);
        if (!requestsPossible())
        {
            // Neither the inventory API nor the folder capability is there (after a teleport, until the region's
            // capabilities arrive; they may never): the fetch would ask for nothing and still say it did, leaving a 60 s
            // "loading". Nothing is sent: pump() asks again once it can (an open outfit gives up after 60 s of waiting).
            if (pooled)
            {
                mPool.done(id);
                mPool.want(id);
            }
            else if (entry.cell.isOpen())
            {
                if (entry.waitSince < 0.0)
                {
                    entry.waitSince = now();
                }
                mRetry.insert(id);
            }
            else
            {
                mClosedRetry.insert(id);
            }
            return false;
        }
        entry.waitSince = -1.0;
        const bool ais = AISAPI::isAvailable();
        const std::uint32_t generation = entry.cell.beginRequest(now(), !ais);
        if (entry.pooled && !pooled)
        {
            mPool.done(id);     // the user's request replaces the search's: its place in the pool is free
        }
        entry.pooled = pooled;
        mPending.insert(id);
        ++mRequests;
        if (mRequests <= 8 || mRequests % 20 == 0)      // a measure, not a chat: the first few, then every 20th
        {
            LL_INFOS("PlusOutfits") << "outfit contents request #" << mRequests << " (" << (pooled ? "search" : "open")
                                    << "), out now " << mPending.size() << ", queued " << mPool.queued()
                                    << ", open outfits " << openCount() << LL_ENDL;
        }
        if (ais)
        {
            const std::uint64_t number = mNumber;
            const std::uint64_t serial = entry.serial;
            LLInventoryModelBackgroundFetch::instance().fetchFolderAndLinks(id, [number, id, generation, serial]()
            {
                onRequestCallback(number, id, generation, serial);
            });
        }
        else
        {
            // No inventory API (and the folder capability is there: requestsPossible() above): the folder fetch of the
            // time before it. Nothing calls back: the folder's version becoming known (looked at in pump(): the reply
            // gives no notice when it holds no item) or the timeout (pump()) ends the request. fetch() asks only for a
            // folder whose version is unknown, so a folder with a known version and items missing is made unknown first
            // (the way the inventory fetches it again), and not within 10 s of this loader's last fetch of it. fetch()
            // has a timer of its own in the folder (10 s; the background fetch without the inventory API keeps 30 s),
            // shared by every caller. When it refuses nothing was asked: a version that was made unknown is given back,
            // and then, when the version is known, the request ends at once with what the data says (failed if nothing is
            // there). A refusal with the version still unknown means the folder's fetch is going on (another window, the
            // inventory's own fetch, our earlier request): the request stays out (callbackless) and ends with that
            // data's version, or after 60 s.
            const double t = now();
            const S32 old_version = cat->getVersion();
            const bool reset = shouldResetVersion(old_version != LLViewerInventoryCategory::VERSION_UNKNOWN,
                                                  entry.probe.complete, t, entry.lastFetch);
            if (reset)
            {
                cat->setVersion(LLViewerInventoryCategory::VERSION_UNKNOWN);
            }
            const bool asked = cat->fetch();
            if (asked)
            {
                entry.lastFetch = t;
            }
            else
            {
                if (giveVersionBack(asked, reset))
                {
                    cat->setVersion(old_version);
                }
                ++mRefused;
                if (mRefused <= 3 || mRefused % 20 == 0)
                {
                    LL_INFOS("PlusOutfits") << "outfit contents request #" << mRequests << ": the folder fetch is refused ("
                                            << mRefused << " so far; the version is known, or the folder's fetch timer is running)"
                                            << LL_ENDL;
                }
                if (requestEndsAtOnce(asked, cat->getVersion() != LLViewerInventoryCategory::VERSION_UNKNOWN))
                {
                    LLInventoryModel::item_array_t items;
                    entry.probe = collectOutfitItems(id, items);
                    entry.cell.onRequestDone(generation, entry.probe);
                    endRequestOf(id, entry);
                    mDirty.insert(id);
                }
            }
        }
        return true;
    }

    // static
    bool ContentLoader::requestsPossible()
    {
        // (the getters below warn on every call while the region's capabilities are not there: not asked before that)
        LLViewerRegion* region = gAgent.getRegion();
        if (!region || !region->capabilitiesReceived())
        {
            return false;
        }
        const bool ais = AISAPI::isAvailable();
        return folderFetchPossible(ais, !ais && region->isCapabilityAvailable("FetchInventoryDescendents2"));
    }

    // static
    void ContentLoader::onRequestCallback(std::uint64_t loader, const LLUUID& id, std::uint32_t generation,
                                          std::uint64_t serial)
    {
        std::map<std::uint64_t, ContentLoader*>::iterator it = loaders().find(loader);
        if (it != loaders().end() && it->second)
        {
            it->second->requestDone(id, generation, serial);
        }
    }

    // The request of the entry is over: nothing is out any more, and its place in the pool is free.
    void ContentLoader::endRequestOf(const LLUUID& id, Entry& entry)
    {
        mPending.erase(id);
        if (entry.pooled)
        {
            entry.pooled = false;
            mPool.done(id);
        }
    }

    void ContentLoader::requestDone(const LLUUID& id, std::uint32_t generation, std::uint64_t serial)
    {
        Entry* entry = find(id);
        if (!entry || entry->serial != serial)
        {
            return;     // the outfit was forgotten (and its pool place freed there), maybe tracked again: not this one's
        }
        LLInventoryModel::item_array_t items;
        entry->probe = collectOutfitItems(id, items);
        entry->cell.onRequestDone(generation, entry->probe);
        if (generation != entry->cell.generation())
        {
            return;     // an older request's answer: nothing changed, and the newer one owns the pool's place
        }
        endRequestOf(id, *entry);
        mDirty.insert(id);     // looked at in pump() (this may be inside the call that sent the request): rebuilt when wanted,
                               // told to the owner when a closed outfit's data is all there
    }

    // The items the links of the build point to (loaded: a rename changes the row; not loaded: the arrival makes one):
    // a change of one of them rebuilds the outfit, nothing else does.
    void ContentLoader::watchTargets(const LLUUID& id, Entry& entry, const LLInventoryModel::item_array_t& items,
                                     const std::vector<LLUUID>& unresolved)
    {
        std::set<LLUUID> targets;
        for (const LLPointer<LLViewerInventoryItem>& item : items)
        {
            if (item.notNull() && item->getIsLinkType())
            {
                targets.insert(item->getLinkedUUID());
            }
        }
        mLinks.watch(id, targets, std::set<LLUUID>(unresolved.begin(), unresolved.end()));
    }

    void ContentLoader::unwatchTargets(const LLUUID& id, Entry&)
    {
        mLinks.unwatch(id);
    }

    void ContentLoader::changed(U32 mask)
    {
        if (mCells.empty() || (mask & (LABEL | INTERNAL | ADD | REMOVE | STRUCTURE)) == 0)
        {
            return;
        }
        // The ids the inventory says changed: an outfit itself, or an item whose parent is an outfit
        for (const LLUUID& id : gInventory.getChangedIDs())
        {
            if (mCells.count(id) > 0)
            {
                mDirty.insert(id);
                continue;
            }
            const LLViewerInventoryItem* item = gInventory.getItem(id);
            if (item)
            {
                if (mCells.count(item->getParentUUID()) > 0)
                {
                    mDirty.insert(item->getParentUUID());
                }
            }
            else if ((mask & REMOVE) != 0 && gInventory.getCategory(id) == nullptr)
            {
                mAnyRemoved = true;     // an item that is gone: its parent is not known any more
            }
            // an item that a link points to: renamed (a built outfit's row name: LABEL only, not every change of a worn
            // body part), or arrived (a link that had no target: ADD or STRUCTURE)
            mLinks.collectDirty(id, (mask & LABEL) != 0, (mask & (ADD | STRUCTURE)) != 0, mDirty);
        }
        // The wanted outfits whose version or count of known descendents differ from the build's (the data arrives
        // in steps while a fetch runs: the same test as the old categories observer, only for the wanted ones)
        for (const LLUUID& id : mWanted)
        {
            const std::map<LLUUID, Entry>::const_iterator at = mCells.find(id);
            if (at == mCells.end() || mDirty.count(id) > 0)
            {
                continue;
            }
            const Entry& entry = at->second;
            LLViewerInventoryCategory* cat = gInventory.getCategory(id);
            const S32 version = cat ? cat->getVersion() : 0;
            const S32 known = cat ? cat->getViewerDescendentCount() : -1;
            if (version != entry.version || known != entry.known)
            {
                mDirty.insert(id);
            }
        }
    }

    void ContentLoader::pump()
    {
        if (idle() && !mAnyRemoved)
        {
            return;
        }
        if (LLApp::isExiting())
        {
            return;
        }
        const double t = now();

        // timeouts of the requests that are out
        if (!mPending.empty())
        {
            std::vector<LLUUID> timed_out;
            for (const LLUUID& id : mPending)
            {
                const Entry* entry = find(id);
                if (!entry)
                {
                    continue;
                }
                if (entry->cell.timedOut(t))
                {
                    timed_out.push_back(id);
                    continue;
                }
                // no callback in this mode, and the reply writes the version with no notice of change when it holds no
                // item: the folder's version is looked at here (only the requests that are out)
                const LLViewerInventoryCategory* cat = gInventory.getCategory(id);
                if (replyByVersion(entry->cell.waitsForVersion(),
                                   cat && cat->getVersion() != LLViewerInventoryCategory::VERSION_UNKNOWN))
                {
                    mDirty.insert(id);
                }
            }
            for (const LLUUID& id : timed_out)
            {
                Entry* entry = find(id);
                if (!entry)
                {
                    continue;
                }
                LLInventoryModel::item_array_t items;
                entry->probe = collectOutfitItems(id, items);
                entry->cell.onTimeout(entry->probe);
                endRequestOf(id, *entry);
                mDirty.insert(id);
            }
        }

        // a removal of something unknown: the wanted outfits look again
        if (mAnyRemoved)
        {
            mAnyRemoved = false;
            mDirty.insert(mWanted.begin(), mWanted.end());
        }

        // the changed ones, built again (the owner's rebuild may change mDirty and mCells: by id, one at a time)
        while (!mDirty.empty())
        {
            const LLUUID id = *mDirty.begin();
            mDirty.erase(mDirty.begin());
            Entry* entry = find(id);
            if (!entry)
            {
                continue;
            }
            LLInventoryModel::item_array_t items;
            std::vector<LLUUID> unresolved;
            const DataProbe probe = collectOutfitItems(id, items, &unresolved);
            entry->probe = probe;
            const unsigned action = entry->cell.onChanged(probe);
            if (!entry->cell.pending())
            {
                endRequestOf(id, *entry);
            }
            // The data became all there (once per time it does, open or not): the buttons and the menu of the outfit can
            // be worked out. Decided before build(): the owner may remove the outfit in it.
            const bool tell = shouldTellFetched(probe.fetched(), entry->fetchedTold);
            entry->fetchedTold = probe.fetched();
            if (action & kRebuild)
            {
                build(id, *entry);     // (watches the link targets of what it built)
            }
            else if (!entry->built)
            {
                // not built (a closed outfit asked by fetchOnly, or whose rows were dropped): only the targets of its links that are not loaded are
                // watched, until the data is all there (then the owner is told)
                if (probe.unresolved > 0)
                {
                    mLinks.watchMissing(id, std::set<LLUUID>(unresolved.begin(), unresolved.end()));
                }
                else
                {
                    mLinks.unwatchMissing(id);
                }
            }
            if (tell && mOwner.fetched)
            {
                mOwner.fetched(id);
            }
        }

        // Requests that wait: an open outfit that needs one and has none (no folder yet, or no folder capability: after a
        // teleport), the closed outfits asked by a selection, then the search's queue. Whether anything can be asked is
        // worked out once, and only when something waits (it is not asked of the region while its capabilities are not
        // there). An open outfit that waited 60 s for the capability fails (they may never come).
        const bool possible = (!mRetry.empty() || !mClosedRetry.empty() || mPool.queued() > 0) && requestsPossible();
        if (!mRetry.empty())
        {
            const std::vector<LLUUID> retry(mRetry.begin(), mRetry.end());
            for (const LLUUID& id : retry)
            {
                Entry* entry = find(id);
                if (!entry || !entry->cell.keepsWaitingForRequest(entry->probe))     // (not needsRequest: see Cell)
                {
                    mRetry.erase(id);
                    if (entry)
                    {
                        entry->waitSince = -1.0;    // (a later request must not find an old waiting time)
                    }
                    continue;
                }
                if (possible)
                {
                    send(id, *entry, false);
                }
                else if (waitedTooLong(entry->waitSince, t))
                {
                    entry->cell.failWithoutRequest();
                    entry->waitSince = -1.0;
                    mRetry.erase(id);
                    mDirty.insert(id);
                }
            }
        }
        if (possible && !mClosedRetry.empty())
        {
            const std::vector<LLUUID> closed(mClosedRetry.begin(), mClosedRetry.end());
            mClosedRetry.clear();
            for (const LLUUID& id : closed)
            {
                fetchOnly(id);      // (asks now, or waits again if the situation changed meanwhile)
            }
        }
        LLUUID next;
        while (possible && mPool.next(next))
        {
            Entry* entry = find(next);
            if (!entry || !entry->cell.wanted() || entry->cell.pending() || !entry->cell.needsRequest(entry->probe))
            {
                mPool.done(next);   // not needed any more
                continue;
            }
            if (!send(next, *entry, true))
            {
                break;      // nothing can be asked after all: the outfit is queued again, asked on a later frame
            }
        }
    }
}
