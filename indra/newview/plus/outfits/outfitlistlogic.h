/**
 * @file outfitlistlogic.h
 * @brief Outfit list: the state of one outfit's contents, the cap on background requests and the row order.
 *        Standard C++ only (no viewer headers), so outfitlistlogic_test.cpp can test it alone (research/398 4).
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

#ifndef PLUS_OUTFITLISTLOGIC_H
#define PLUS_OUTFITLISTLOGIC_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace plus::outfits
{
    // What the inventory says about one outfit right now (the owner fills it from the data it has, never from the
    // state of a window).
    struct DataProbe
    {
        bool version_known = false; // the folder's version is known (it was fetched at least once)
        bool complete = false;      // version known and the server's count equals the viewer's (isCategoryComplete)
        size_t rows = 0;            // the items that belong in the list (clothing, body parts, objects, gestures)
        size_t unresolved = 0;      // links whose target is not loaded yet (an item's type is its target's: such a link
                                    // is not counted in rows, though the folder is complete)
        // Everything is there: the folder is complete and no link waits for its target.
        bool fetched() const { return complete && unresolved == 0; }
    };

    // What the owner has to do after an event. A mask.
    enum Action : unsigned
    {
        kNone = 0,
        kRebuild = 1,   // build the rows again from the data
        kRequest = 2,   // ask for the folder (the owner calls beginRequest() when it really sends the request)
    };

    // What the outfit shows. Loading means a request that has been sent and has not come back, nothing else.
    enum class View
    {
        Header,     // closed (or open and the request is about to be sent): the header only
        Loading,    // a request is outstanding
        Rows,       // rows
        Empty,      // nothing in it, and what we have is all there is
        Failed,     // the request failed or timed out; opening it again asks again
    };

    // One outfit's contents, from the inventory's data (research/398 4). A closed outfit has no rows (the owner drops
    // them when wanted() turns false); opening builds them again from the data, so there is no "stale" mark to keep.
    // "wanted": open, or the search needs its contents (the list is filtered by what is inside).
    class Cell
    {
    public:
        // After this long a request that did not come back is a failure (a late answer still counts, see onRequestDone).
        static constexpr double kRequestTimeout = 60.0;
        // Opening again while a request is outstanding asks again only when the outstanding one is older than this
        // (the older one's answer is dropped by its generation).
        static constexpr double kReopenRetry = 8.0;

        bool isOpen() const { return mOpen; }
        bool isSearched() const { return mSearch; }
        bool wanted() const { return mOpen || mSearch; }
        bool pending() const { return mPending; }
        bool failed() const { return mFailed; }
        // A request without a callback is out: the owner has to look at the folder's version itself (the reply of a
        // grid without AIS writes the version without telling the inventory's observers when it holds no item).
        bool waitsForVersion() const { return mPending && mCallbackless; }
        // An open outfit waited for the folder capability (the region's capabilities never came) as long as a request
        // may stay out: it is a failure. Opening it again, selecting it after it was closed (an open outfit asks for
        // itself: selecting it does nothing), or a search that starts later asks again. Nothing was asked, so nothing
        // came back: not pending and not settled, and only all the data being there clears it (a "complete" folder
        // with links that have no target yet is still not asked).
        void failWithoutRequest()
        {
            mPending = false;
            mFailed = true;
            mGaveUp = true;
            mSettled = false;
        }
        std::uint32_t generation() const { return mGeneration; }

        // The user opens it: build from the data now, and ask when the data is not complete.
        unsigned onOpen(const DataProbe& data, double now)
        {
            mOpen = true;
            return wantContents(data, now) | kRebuild;
        }
        // The user closes it. A request on its way stays (its answer is kept, the rows are not built for a closed one).
        void onClose() { mOpen = false; }

        // The search starts (on) or ends (off). While it runs every outfit's contents are looked at.
        unsigned onSearch(bool on, const DataProbe& data, double now)
        {
            mSearch = on;
            if (!on)
            {
                return kNone;
            }
            return wantContents(data, now) | kRebuild;
        }

        // The inventory changed. Wanted contents are built again at once; the others have nothing to update.
        unsigned onChanged(const DataProbe& data)
        {
            unsigned action = kNone;
            if (mPending && mCallbackless && data.version_known)
            {
                // No callback comes in that mode (no AIS): the folder's version becoming known is the answer (the fetch is
                // only asked for a folder whose version is unknown, so a version after it is the reply). The same rule as
                // an answer: complete or rows is settled, nothing in it and not complete is a failure now (not after 60 s).
                mPending = false;
                settle(data);
            }
            // settle()'s failure, reversed (a request that was never sent is cleared only by all the data being there)
            else if (mFailed && (mGaveUp ? data.fetched() : (data.rows > 0 || data.complete)))
            {
                mFailed = false;        // the data got there by another way (a fetch of the whole inventory): not a failure
                mGaveUp = false;
                mSettled = true;
            }
            if (wanted())
            {
                action |= kRebuild;
            }
            return action;
        }

        // The owner really sends the request now. callbackless: nothing will say it is done (the ordinary folder
        // fetch of a grid without AIS): the folder's version becoming known (see onChanged), or the timeout, ends it.
        // Returns the generation to give the callback (an old one is dropped).
        std::uint32_t beginRequest(double now, bool callbackless)
        {
            ++mGeneration;
            mPending = true;
            mFailed = false;
            mGaveUp = false;
            mSettled = false;
            mCallbackless = callbackless;
            mRequestedAt = now;
            return mGeneration;
        }

        // The request of this generation came back (it says nothing of success: the data tells). Dropped (kNone) when
        // a newer request was sent. A late answer after the timeout still counts. The same rule as onTimeout(): with no
        // rows and the folder not complete (no version, or the server's count differs) it is a failure, not "empty";
        // a complete folder whose links have no targets is empty (settled).
        unsigned onRequestDone(std::uint32_t generation, const DataProbe& data)
        {
            if (generation != mGeneration)
            {
                return kNone;
            }
            mPending = false;
            settle(data);
            return wanted() ? kRebuild : kNone;
        }
        // Did the last request come back (so a broken link is not asked for again)?
        bool settled() const { return mSettled; }

        // Called often and cheap; when it is true the owner probes the data and calls onTimeout().
        bool timedOut(double now) const { return mPending && now - mRequestedAt >= kRequestTimeout; }
        // The request stayed out too long: what is there now is shown; with nothing in it and not everything fetched
        // it is a failure.
        unsigned onTimeout(const DataProbe& data)
        {
            mPending = false;
            settle(data);
            return wanted() ? kRebuild : kNone;
        }

        // An open outfit whose request could not go out (nothing could be asked yet) keeps waiting for it: the same
        // decision as wantContents() made when it was opened (a request is wanted), not needsRequest(), which also
        // refuses an outfit that came back once and is only incomplete (the search's queue must not ask those again
        // and again). It stops waiting when it is closed, a request is out, it failed (the 60 s give-up), the data is
        // all there, or it is settled with the folder complete (broken links only).
        bool keepsWaitingForRequest(const DataProbe& data) const
        {
            return mOpen && !mPending && !mFailed && !data.fetched() && !(mSettled && data.complete);
        }

        // Is a request needed and not sent (the owner sends it)? Not while one is out.
        bool needsRequest(const DataProbe& data) const
        {
            return wanted() && !mPending && !mFailed && !data.fetched() && !mSettled;
        }

        // What an open outfit shows (the header only when it is closed). data.rows is the rows that are built now.
        View view(const DataProbe& data) const
        {
            return mOpen ? contentView(data) : View::Header;
        }
        // What the outfit's contents are, open or not (the search looks into closed outfits too).
        View contentView(const DataProbe& data) const
        {
            if (data.rows > 0)
            {
                return View::Rows;
            }
            if (mPending)
            {
                return View::Loading;
            }
            if (mFailed)
            {
                return View::Failed;
            }
            if (data.fetched() || mSettled)
            {
                return View::Empty;
            }
            return View::Header;    // the request is about to be sent (needsRequest)
        }

    private:
        // After the answer or the timeout (one rule for both): nothing in it and the folder not complete is a failure.
        void settle(const DataProbe& data)
        {
            mFailed = data.rows == 0 && !data.complete;
            mGaveUp = false;
            mSettled = !mFailed;
        }

        unsigned wantContents(const DataProbe& data, double now)
        {
            const bool retry = mFailed || (mPending && now - mRequestedAt >= kReopenRetry);
            if (data.fetched() || (mSettled && data.complete))     // a complete folder with broken links is not asked again
            {
                return kNone;
            }
            if (mPending && !retry)
            {
                return kNone;
            }
            mFailed = false;    // opening a failed one again is the retry
            mGaveUp = false;
            return kRequest;
        }

        bool mOpen = false;
        bool mSearch = false;
        bool mPending = false;
        bool mFailed = false;
        bool mGaveUp = false;           // the failure is of a request that was never sent (see failWithoutRequest)
        bool mSettled = false;          // the last request came back
        bool mCallbackless = false;
        double mRequestedAt = 0.0;
        std::uint32_t mGeneration = 0;
    };

    // The requests the search sends in the background: at most max_in_flight at a time, the rest wait their turn.
    // (An outfit the user opens is asked for at once, outside this.) Id needs operator<.
    template <class Id>
    class RequestPool
    {
    public:
        explicit RequestPool(std::size_t max_in_flight) : mMax(max_in_flight) {}

        // Queues it unless it is queued or out already.
        void want(const Id& id)
        {
            if (mQueued.count(id) == 0 && mInFlight.count(id) == 0)
            {
                mQueued.insert(id);
                mOrder.push_back(id);
            }
        }
        // It is not needed any more (the search ended): leaves the queue. One that is out stays out until done().
        void unwant(const Id& id)
        {
            if (mQueued.erase(id) > 0)
            {
                for (auto it = mOrder.begin(); it != mOrder.end(); ++it)
                {
                    if (!(*it < id) && !(id < *it))
                    {
                        mOrder.erase(it);
                        break;
                    }
                }
            }
        }
        void clearQueue()
        {
            mQueued.clear();
            mOrder.clear();
        }
        // The next one to send, when there is room; it counts as out until done().
        bool next(Id& out)
        {
            if (mInFlight.size() >= mMax || mOrder.empty())
            {
                return false;
            }
            out = mOrder.front();
            mOrder.pop_front();
            mQueued.erase(out);
            mInFlight.insert(out);
            return true;
        }
        void done(const Id& id) { mInFlight.erase(id); }
        bool isQueued(const Id& id) const { return mQueued.count(id) > 0; }
        std::size_t inFlight() const { return mInFlight.size(); }
        std::size_t queued() const { return mOrder.size(); }

    private:
        std::size_t mMax;
        std::deque<Id> mOrder;
        std::set<Id> mQueued;
        std::set<Id> mInFlight;
    };

    // One row for ordering: pointers into the owner's data (no copies: a sort asks many times).
    template <class Id>
    struct RowView
    {
        const std::vector<std::string>* path = nullptr;     // names from the top folder to this row; empty: the flat list
        const std::vector<Id>* ids = nullptr;               // the id of every name in path
        const std::string* title = nullptr;
        const Id* id = nullptr;
        bool favorite = false;
        bool folder = false;                                // a folder row (not an outfit)
    };

    // Strict weak order of the rows. In the hierarchical view a folder row is followed by its contents (every level
    // of the path is compared by (rank, name, id); the key of a level depends only on the row that level stands for).
    // With fav_first, a favorite outfit comes first among the rows of its folder. name_compare(a, b) < 0 is "a first".
    template <class Id, class NameCompare>
    bool rowLess(const RowView<Id>& a, const RowView<Id>& b, bool fav_first, NameCompare name_compare)
    {
        const bool flat_a = a.path->empty();
        const bool flat_b = b.path->empty();
        const std::size_t size_a = flat_a ? 1 : a.path->size();
        const std::size_t size_b = flat_b ? 1 : b.path->size();
        const std::size_t common = size_a < size_b ? size_a : size_b;

        for (std::size_t i = 0; i < common; ++i)
        {
            const bool last_a = (i + 1 == size_a);
            const bool last_b = (i + 1 == size_b);
            const int rank_a = (fav_first && last_a && !a.folder && a.favorite) ? 0 : 1;
            const int rank_b = (fav_first && last_b && !b.folder && b.favorite) ? 0 : 1;
            if (rank_a != rank_b)
            {
                return rank_a < rank_b;
            }
            const int c = name_compare(flat_a ? *a.title : (*a.path)[i], flat_b ? *b.title : (*b.path)[i]);
            if (c != 0)
            {
                return c < 0;
            }
            const Id& id_a = flat_a ? *a.id : (*a.ids)[i];
            const Id& id_b = flat_b ? *b.id : (*b.ids)[i];
            if (id_a < id_b)
            {
                return true;
            }
            if (id_b < id_a)
            {
                return false;
            }
        }
        return size_a < size_b;
    }

    // Is a row shown: every folder above it is open (open_folders is the one place that remembers it).
    // parent_of(id) gives the folder row above id, or Id() at the top level. Stops after 32 levels.
    template <class Id, class ParentOf>
    bool rowShown(const Id& id, const std::set<Id>& open_folders, ParentOf parent_of)
    {
        Id parent = parent_of(id);
        for (int guard = 0; !(parent == Id()) && guard < 32; ++guard)
        {
            if (open_folders.count(parent) == 0)
            {
                return false;
            }
            parent = parent_of(parent);
        }
        return true;
    }

    // ---- search (research/398 4, review round) ---------------------------------------------------------------------
    // The text the search looks at for one outfit: its name and its items' names, each folded to one case once (when
    // the outfit is built from the inventory's data), so a typed letter compares strings and nothing else. The
    // needle is folded the same way by the caller.
    struct SearchKeys
    {
        std::string name;
        std::vector<std::string> items;

        bool nameMatches(const std::string& needle) const { return name.find(needle) != std::string::npos; }
        bool matches(const std::string& needle) const
        {
            if (needle.empty())
            {
                return false;       // no filter: nothing is "matched" (the list shows everything by itself)
            }
            if (nameMatches(needle))
            {
                return true;
            }
            for (const std::string& item : items)
            {
                if (item.find(needle) != std::string::npos)
                {
                    return true;
                }
            }
            return false;
        }
    };

    // More matches than this: the first ones are built, the rest are counted ("and N more").
    constexpr std::size_t kMaxSearchResults = 300;

    template <class Id>
    struct SearchResult
    {
        std::vector<Id> shown;      // the first `cap` matches, in the order of the list
        std::size_t more = 0;       // the matches that are not shown
    };

    // matched: (name key, id) of every outfit that matches. The order is (name key, id), the same on every call.
    template <class Id>
    SearchResult<Id> pickShown(std::vector<std::pair<std::string, Id>> matched, std::size_t cap)
    {
        std::sort(matched.begin(), matched.end(),
                  [](const std::pair<std::string, Id>& a, const std::pair<std::string, Id>& b)
                  {
                      if (a.first != b.first)
                      {
                          return a.first < b.first;
                      }
                      return a.second < b.second;
                  });
        SearchResult<Id> result;
        const std::size_t count = matched.size() < cap ? matched.size() : cap;
        result.shown.reserve(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            result.shown.push_back(matched[i].second);
        }
        result.more = matched.size() - count;
        return result;
    }

    // A typed filter is applied when the typing has stopped (not per keystroke): every keystroke pushes the time back.
    class Debounce
    {
    public:
        static constexpr double kDelay = 0.15;
        void touch(double now)
        {
            mPending = true;
            mDue = now + kDelay;
        }
        bool pending() const { return mPending; }
        bool due(double now) const { return mPending && now >= mDue; }
        void clear() { mPending = false; }

    private:
        bool mPending = false;
        double mDue = 0.0;
    };

    // The outfits shown by the last filter and by the new one: the ones that go (their widgets are dropped), the ones
    // that come (built), and the ones that stay (kept; only their highlight is set again).
    template <class Id>
    struct ShownDiff
    {
        std::vector<Id> hide;
        std::vector<Id> show;
        std::vector<Id> keep;
    };

    template <class Id>
    ShownDiff<Id> diffShown(const std::set<Id>& old_shown, const std::set<Id>& new_shown)
    {
        ShownDiff<Id> diff;
        for (const Id& id : old_shown)
        {
            (new_shown.count(id) > 0 ? diff.keep : diff.hide).push_back(id);
        }
        for (const Id& id : new_shown)
        {
            if (old_shown.count(id) == 0)
            {
                diff.show.push_back(id);
            }
        }
        return diff;
    }

    // Which outfits have a link to an item: a change of the item (a rename, or its arrival when the link had no target
    // yet) is a change of the outfit's rows. watch() replaces what an outfit watched before.
    template <class Id>
    class TargetIndex
    {
    public:
        void watch(const Id& owner, const std::set<Id>& targets)
        {
            unwatch(owner);
            if (targets.empty())
            {
                return;
            }
            mTargetsOf[owner] = targets;
            for (const Id& target : targets)
            {
                mOwnersOf[target].insert(owner);
            }
        }
        void unwatch(const Id& owner)
        {
            const typename std::map<Id, std::set<Id>>::iterator at = mTargetsOf.find(owner);
            if (at == mTargetsOf.end())
            {
                return;
            }
            for (const Id& target : at->second)
            {
                const typename std::map<Id, std::set<Id>>::iterator owners = mOwnersOf.find(target);
                if (owners != mOwnersOf.end())
                {
                    owners->second.erase(owner);
                    if (owners->second.empty())
                    {
                        mOwnersOf.erase(owners);
                    }
                }
            }
            mTargetsOf.erase(at);
        }
        // The outfits that watch this item (empty: none).
        const std::set<Id>* ownersOf(const Id& target) const
        {
            const typename std::map<Id, std::set<Id>>::const_iterator at = mOwnersOf.find(target);
            return at == mOwnersOf.end() ? nullptr : &at->second;
        }
        std::size_t size() const { return mTargetsOf.size(); }

    private:
        std::map<Id, std::set<Id>> mTargetsOf;
        std::map<Id, std::set<Id>> mOwnersOf;
    };

    // A folder with a known version and items missing is made "unknown" first, so that the folder fetch (which asks only
    // for an unknown version) really asks, and not within 10 s of this loader's own last fetch of the folder (a guard of
    // this loader; the folder has a timer of its own for fetch(): 10 s, and 30 s for the inventory's background fetch
    // without the inventory API; both belong to the folder and are shared by every caller). Whether the fetch can ask at
    // all (the region's capabilities, the folder capability) is decided before a request is sent, by the owner
    // (requestsPossible, folderFetchPossible): nothing is sent, and no version is touched, until it can.
    inline bool shouldResetVersion(bool version_known, bool complete, double now, double last_fetch)
    {
        return version_known && !complete && now - last_fetch >= 10.0;
    }

    // The owner looks again at an outfit whose request has no callback when its folder's version became known: the reply
    // of a grid without AIS sets the version and the count directly, with no notice of change when it holds no item
    // (an empty folder, or a folder of what the viewer drops), so waiting for the observers would take the 60 s.
    inline bool replyByVersion(bool waits_for_version, bool version_known) { return waits_for_version && version_known; }

    // Folders can be asked for: the inventory API, or a region with the folder capability (before either has arrived the
    // fetch would ask for nothing and still say it did). Until then a request waits (the owner's retry), it is not sent.
    inline bool folderFetchPossible(bool ais_available, bool region_has_capability)
    {
        return ais_available || region_has_capability;
    }

    // An open outfit that waits for the folder capability (after a teleport, or when the region's capabilities failed
    // and never come) gives up after as long as a request may stay out. since < 0: not waiting.
    inline bool waitedTooLong(double since, double now) { return since >= 0.0 && now - since >= Cell::kRequestTimeout; }

    // The data became all there: the owner is told once per time it does (open or not).
    inline bool shouldTellFetched(bool fetched_now, bool told_before) { return fetched_now && !told_before; }

    // When the search ends, an outfit that is open (a batch "expand all") keeps its place in the request queue.
    inline bool dropFromQueueOnSearchEnd(bool open) { return !open; }

    // "and N more" is told once while the same filter text is applied: when the count goes from 0 to more (also when
    // the data arrives later and the count passes the limit); a change of the count does not tell again. A new filter
    // text starts again (the caller clears already_told).
    inline bool tellSearchMore(bool already_told, std::size_t more) { return !already_told && more > 0; }

    // The two kinds of link targets an outfit watches: a loaded target (its rename changes the row; a change of a worn
    // body part's other fields does not) and a target that is not loaded (its arrival makes a row, or makes the data
    // all there). A built outfit watches both; a closed one asked by fetchOnly (or whose rows were dropped) only the
    // missing ones.
    template <class Id>
    class LinkWatch
    {
    public:
        void watch(const Id& owner, const std::set<Id>& loaded, const std::set<Id>& missing)
        {
            mLoaded.watch(owner, loaded);
            mMissing.watch(owner, missing);
        }
        void watchMissing(const Id& owner, const std::set<Id>& missing) { mMissing.watch(owner, missing); }
        void unwatchMissing(const Id& owner) { mMissing.unwatch(owner); }
        // The rows are dropped: the loaded targets are not watched any more; the missing ones still are (the outfit's
        // data is not all there until they arrive).
        void unwatchLoaded(const Id& owner) { mLoaded.unwatch(owner); }
        void unwatch(const Id& owner)
        {
            mLoaded.unwatch(owner);
            mMissing.unwatch(owner);
        }
        // Adds to `out` the outfits to look at again when `target` changed: renamed (loaded targets) and/or arrived
        // (missing ones). Nothing is allocated when nobody watches it (it is asked for every changed id).
        void collectDirty(const Id& target, bool renamed, bool arrived, std::set<Id>& out) const
        {
            if (renamed)
            {
                if (const std::set<Id>* owners = mLoaded.ownersOf(target))
                {
                    out.insert(owners->begin(), owners->end());
                }
            }
            if (arrived)
            {
                if (const std::set<Id>* owners = mMissing.ownersOf(target))
                {
                    out.insert(owners->begin(), owners->end());
                }
            }
        }
        std::set<Id> dirtyFor(const Id& target, bool renamed, bool arrived) const
        {
            std::set<Id> out;
            collectDirty(target, renamed, arrived, out);
            return out;
        }

    private:
        TargetIndex<Id> mLoaded;
        TargetIndex<Id> mMissing;
    };

    // The folder fetch without the inventory API refused (the version is known, or the folder's own timer is running):
    // nothing was asked, so the version that was made unknown is given back, and, when the version is then known, the
    // request ends at once (it must not show "loading" for a minute). A refusal with the version still unknown means
    // the folder's fetch is going on (its own timer, or the background
    // fetch): the request stays out, callbackless, and ends with that fetch's data or the 60 s timeout.
    inline bool giveVersionBack(bool fetch_asked, bool version_was_reset) { return !fetch_asked && version_was_reset; }
    inline bool requestEndsAtOnce(bool fetch_asked, bool version_known_after_giveback)
    {
        return !fetch_asked && version_known_after_giveback;
    }

    // What an update of the search's matches does beyond the matches themselves: the tabs that stay get their highlight
    // again, and the list is arranged, only when the filter was just applied (the apply arranges once itself).
    struct UpdateWork
    {
        bool rehighlightKept;
        bool arrange;
    };
    inline UpdateWork updateWork(bool filter_just_applied) { return UpdateWork{ filter_just_applied, !filter_just_applied }; }
}

#endif // PLUS_OUTFITLISTLOGIC_H
