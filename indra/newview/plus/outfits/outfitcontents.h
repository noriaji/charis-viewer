/**
 * @file outfitcontents.h
 * @brief Outfit list: the contents of outfits built from the inventory's data when they are wanted (an outfit is
 *        opened, or the search looks inside), and asked for with one request (research/398 4).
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

#ifndef PLUS_OUTFITCONTENTS_H
#define PLUS_OUTFITCONTENTS_H

#include "outfitlistlogic.h"

#include "llinventoryobserver.h"
#include "llinventorymodel.h"
#include "lluuid.h"

#include <functional>
#include <map>
#include <set>
#include <vector>

class LLViewerInventoryCategory;

namespace plus::outfits
{
    // Is the folder an outfit (not a folder of outfits): a folder of type "outfit", or an old style outfit (no type,
    // no subfolder, more than three items). Was LLOutfitListBase::isOutfitFolder.
    bool isOutfitFolder(const LLViewerInventoryCategory* cat);

    // The items of the folder that belong in the list (clothing, body parts, objects, gestures, links to them, the
    // filter LLWearableItemsList::updateList always had); the probe says how much of the folder is there.
    // unresolved_targets (optional): the targets of the links that are not loaded yet (their arrival makes the link a row).
    DataProbe collectOutfitItems(const LLUUID& cat_id, LLInventoryModel::item_array_t& items,
                                 std::vector<LLUUID>* unresolved_targets = nullptr);

    // Who opens an outfit: the user (its request goes out at once), or a window that opens many at once ("expand all":
    // the requests wait in the pool with the search's, at most kMaxSearchRequests out at a time).
    enum class OpenBy
    {
        User,
        Batch,
    };

    // The state of the outfits' contents of one window (XUI or RmlUi). One request route: fetchFolderAndLinks (the
    // ordinary folder fetch only on a grid without the inventory API, where that cannot work). Nothing is asked for a
    // closed outfit. The window builds an outfit's rows in rebuild(), drops them in release(); both are called only from
    // pump() (never inside the inventory's notification) or from setOpen() / setSearch() (the user's own action).
    // Callbacks of requests carry (the loader's number, the outfit's id, the request's generation), never a pointer.
    class ContentLoader : public LLInventoryObserver
    {
    public:
        struct Owner
        {
            // The rows of outfit id from the data (items: only what belongs in the list).
            std::function<void(const LLUUID& id, const LLInventoryModel::item_array_t& items)> rebuild;
            // The outfit is not wanted any more: drop its rows.
            std::function<void(const LLUUID& id)> release;
            // The data of an outfit became all there (each time it does, open or not; the common case is a closed outfit
            // asked by fetchOnly()): its buttons and menu can be worked out now. Optional.
            std::function<void(const LLUUID& id)> fetched;
        };
        // At most this many search requests are out at a time.
        static constexpr std::size_t kMaxSearchRequests = 4;

        explicit ContentLoader(Owner owner);
        ~ContentLoader() override;
        ContentLoader(const ContentLoader&) = delete;
        ContentLoader& operator=(const ContentLoader&) = delete;

        // The outfits of the window: tracked from when they get a row, until they are gone.
        void track(const LLUUID& id);
        void forget(const LLUUID& id);
        bool tracked(const LLUUID& id) const { return mCells.count(id) > 0; }

        // The user opens or closes an outfit. Opening builds the rows from the data now and asks if the data is not all
        // there; closing drops the rows (unless the search wants them).
        void setOpen(const LLUUID& id, bool open, OpenBy by = OpenBy::User);
        bool isOpen(const LLUUID& id) const;
        // The outfit is selected or right-clicked without being opened: its data is asked for (when it is not all there) so
        // that "wear", "add" and "take off" can tell whether the outfit has anything to wear (they look at the inventory's
        // data). No rows are built; nothing is asked for twice.
        void fetchOnly(const LLUUID& id);
        // The search starts or ends: every tracked outfit is looked into (rows built from the data, asked in the
        // background with a cap when not there).
        void setSearch(bool on);
        bool searching() const { return mSearching; }
        // The outfit's rows are built (wanted: open or searched).
        bool wanted(const LLUUID& id) const;
        // What an open outfit shows (the header only when it is closed).
        View view(const LLUUID& id) const;
        // What the contents are (empty, loading, failed ...), open or not: the text of a list the search looks into.
        View contentView(const LLUUID& id) const;
        // The outfit's data again, at once (the window changed something it knows of: a worn mark does not need it).
        void rebuildNow(const LLUUID& id);

        // Once a frame (cheap when nothing is going on): changes noted by the inventory, timeouts, queued search requests.
        void pump();
        // Nothing waits in pump() (a window may stop drawing then).
        bool idle() const
        {
            return mDirty.empty() && mPending.empty() && mRetry.empty() && mClosedRetry.empty() && mPool.queued() == 0;
        }

        // LLInventoryObserver
        void changed(U32 mask) override;

        // How many requests were sent, for the log (a measure: open outfits, requests).
        std::size_t requestCount() const { return mRequests; }
        std::size_t openCount() const;

    private:
        struct Entry
        {
            Cell cell;
            DataProbe probe;            // from the last build
            bool built = false;         // the owner has rows for it
            S32 version = 0;            // the signature the last build was made at
            S32 known = -1;
            bool pooled = false;        // its request was handed out by the pool (done() when it comes back)
            std::uint64_t serial = 0;   // told apart from an outfit of the same id that was forgotten and tracked again
            bool fetchedTold = false;   // Owner::fetched was called for the data as it is now
            double waitSince = -1.0;    // an open outfit has waited for the folder capability since then (-1: not waiting)
            double lastFetch = -1e9;    // the last time the folder fetch (no inventory API) was really started
        };

        double now() const;
        Entry* find(const LLUUID& id);
        const Entry* find(const LLUUID& id) const;
        void apply(const LLUUID& id, Entry& entry, unsigned action, bool immediate = true);
        void build(const LLUUID& id, Entry& entry);
        bool send(const LLUUID& id, Entry& entry, bool pooled);     // false: nothing can be asked yet (nothing was sent)
        void requestDone(const LLUUID& id, std::uint32_t generation, std::uint64_t serial);
        void releaseIfUnwanted(const LLUUID& id, Entry& entry);
        void watchTargets(const LLUUID& id, Entry& entry, const LLInventoryModel::item_array_t& items,
                          const std::vector<LLUUID>& unresolved);
        void unwatchTargets(const LLUUID& id, Entry& entry);
        void noteWanted(const LLUUID& id, const Entry& entry);
        static bool requestsPossible();
        void endRequestOf(const LLUUID& id, Entry& entry);
        static void onRequestCallback(std::uint64_t loader, const LLUUID& id, std::uint32_t generation,
                                      std::uint64_t serial);

        Owner mOwner;
        std::uint64_t mNumber;
        std::map<LLUUID, Entry> mCells;
        std::set<LLUUID> mDirty;        // changed, not built again yet
        std::set<LLUUID> mPending;      // a request is out
        std::set<LLUUID> mWanted;       // the outfits that are open or searched (changed() looks only at these)
        // link targets -> the outfits that link to them: a loaded target's rename changes a built outfit's row; the arrival
        // of a target that was not loaded makes a row, or makes the data all there (a closed outfit asked by fetchOnly:
        // only its missing targets are watched)
        LinkWatch<LLUUID> mLinks;
        std::set<LLUUID> mRetry;        // open, a request is needed and could not go out (no folder yet, or the folder capability
                                        // has not arrived: after a teleport): pump() tries again; after 60 s of waiting: failed
        std::set<LLUUID> mClosedRetry;  // closed outfits asked by fetchOnly() while nothing could be asked (also an open one that
                                        // was waiting in mRetry and was closed): pump() asks once it can
        std::uint64_t mNextSerial = 1;
        RequestPool<LLUUID> mPool;
        bool mSearching = false;
        bool mObserving = false;
        bool mAnyRemoved = false;       // something unknown was removed: the wanted outfits look again
        std::size_t mRequests = 0;
        std::size_t mRefused = 0;       // folder fetches that were refused (for the log)
    };
}

#endif // PLUS_OUTFITCONTENTS_H
