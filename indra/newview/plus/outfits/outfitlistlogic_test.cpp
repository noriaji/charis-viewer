// Stand-alone test of outfitlistlogic.h (not part of the viewer build):
//   cl /nologo /EHsc /std:c++17 /W4 /WX outfitlistlogic_test.cpp && outfitlistlogic_test.exe
// research/398 4: the state of one outfit's contents (every row of the table), the cap on background requests and the
// order of the rows.
#include "outfitlistlogic.h"

#include <cstdio>
#include <string>

using namespace plus::outfits;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); ++failures; } } while (0)

static DataProbe probe(bool version, bool complete, size_t rows, size_t unresolved = 0)
{
    DataProbe d;
    d.version_known = version;
    d.complete = complete;
    d.rows = rows;
    d.unresolved = unresolved;
    return d;
}

static const DataProbe NOTHING = probe(false, false, 0);
static const DataProbe ALL_3 = probe(true, true, 3);
static const DataProbe ALL_0 = probe(true, true, 0);

static bool capIsReasonable(std::size_t cap) { return cap >= 100 && cap <= 1000; }

static int nameCompare(const std::string& a, const std::string& b) { return a < b ? -1 : (b < a ? 1 : 0); }

int main()
{
    // closed: only the header, nothing to do for changes
    {
        Cell c;
        CHECK(!c.wanted() && c.view(ALL_3) == View::Header);
        CHECK(c.onChanged(ALL_3) == kNone);
        CHECK(!c.needsRequest(NOTHING));
    }
    // open, data complete: built at once, no request, rows
    {
        Cell c;
        CHECK(c.onOpen(ALL_3, 0) == kRebuild);
        CHECK(c.view(ALL_3) == View::Rows && !c.pending());
    }
    // open, data complete and empty: "empty" at once (nothing is waited for), still no request
    {
        Cell c;
        CHECK(c.onOpen(ALL_0, 0) == kRebuild);
        CHECK(c.view(ALL_0) == View::Empty);
    }
    // open, data missing: a request; loading only once the request is really sent
    {
        Cell c;
        CHECK(c.onOpen(NOTHING, 0) == (kRebuild | kRequest));
        CHECK(c.view(NOTHING) == View::Header);     // not sent yet: no "loading"
        CHECK(c.needsRequest(NOTHING));
        const auto gen = c.beginRequest(1.0, false);
        CHECK(c.pending() && c.view(NOTHING) == View::Loading && !c.needsRequest(NOTHING));
        // rows arriving while the request is out are shown (built from what came)
        CHECK(c.onChanged(probe(true, false, 2)) == kRebuild);
        CHECK(c.view(probe(true, false, 2)) == View::Rows);
        // the answer: complete
        CHECK(c.onRequestDone(gen, ALL_3) == kRebuild);
        CHECK(!c.pending() && c.view(ALL_3) == View::Rows);
    }
    // the answer comes and the folder is empty: empty, not loading (the stuck "loading" of the report)
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        const auto gen = c.beginRequest(0, false);
        CHECK(c.onRequestDone(gen, ALL_0) == kRebuild);
        CHECK(c.view(ALL_0) == View::Empty);
    }
    // the answer comes, the count does not match and nothing is in it (cause B): not "empty" (empty only when fetched)
    {
        Cell c;
        c.onOpen(probe(true, false, 0), 0);
        const auto gen = c.beginRequest(0, false);
        CHECK(c.view(probe(true, false, 0)) == View::Loading);
        c.onRequestDone(gen, probe(true, false, 0));
        CHECK(c.view(probe(true, false, 0)) == View::Failed && !c.pending());
        // the same for the timeout (one rule): version known, count differs, no rows
        Cell t;
        t.onOpen(probe(true, false, 0), 0);
        t.beginRequest(0, false);
        t.onTimeout(probe(true, false, 0));
        CHECK(t.view(probe(true, false, 0)) == View::Failed);
        // the data gets there by another way: the failure goes
        CHECK(c.onChanged(ALL_0) == kRebuild && !c.failed() && c.view(ALL_0) == View::Empty);
    }
    // a failure goes by the same rule that made it: complete with only broken links (no rows) is not a failure
    {
        Cell c;
        c.onOpen(probe(true, false, 0), 0);
        const auto gen = c.beginRequest(0, false);
        c.onRequestDone(gen, probe(true, false, 0));
        CHECK(c.failed());
        c.onChanged(probe(true, false, 0));
        CHECK(c.failed());                          // still nothing and not complete
        c.onChanged(probe(true, true, 0, 2));       // complete, two links without targets
        CHECK(!c.failed() && c.view(probe(true, true, 0, 2)) == View::Empty);
        Cell r;
        r.onOpen(probe(true, false, 0), 0);
        r.onRequestDone(r.beginRequest(0, false), probe(true, false, 0));
        r.onChanged(probe(true, false, 1));         // rows came by themselves
        CHECK(!r.failed());
    }
    // a complete folder whose links have no target: settled after one answer, not asked for again by an open
    {
        Cell c;
        const DataProbe broken = probe(true, true, 0, 2);
        c.onOpen(broken, 0);
        const auto gen = c.beginRequest(0, false);
        c.onRequestDone(gen, broken);
        CHECK(c.settled() && c.view(broken) == View::Empty);
        c.onClose();
        CHECK(c.onOpen(broken, 100) == kRebuild);       // no new request
    }
    // a link whose target is not loaded is not a row: complete but not "fetched", so not empty, and a request
    {
        Cell c;
        const DataProbe broken = probe(true, true, 0, 2);
        CHECK(!broken.fetched());
        CHECK(c.onOpen(broken, 0) == (kRebuild | kRequest));
        CHECK(c.view(broken) == View::Header);
        const auto gen = c.beginRequest(0, false);
        CHECK(c.view(broken) == View::Loading);
        // the targets come: rows
        c.onRequestDone(gen, probe(true, true, 2));
        CHECK(c.view(probe(true, true, 2)) == View::Rows);
    }
    // the same but the targets never come (deleted): after the answer it is empty, not loading
    {
        Cell c;
        const DataProbe broken = probe(true, true, 0, 2);
        c.onOpen(broken, 0);
        const auto gen = c.beginRequest(0, false);
        c.onRequestDone(gen, broken);
        CHECK(c.view(broken) == View::Empty && !c.needsRequest(broken));
    }
    // the answer comes and nothing is there at all (not even the version): failed; opening again asks again
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        const auto gen = c.beginRequest(0, false);
        CHECK(c.onRequestDone(gen, NOTHING) == kRebuild);
        CHECK(c.failed() && c.view(NOTHING) == View::Failed && !c.pending());
        c.onClose();
        CHECK(c.onOpen(NOTHING, 5) == (kRebuild | kRequest));
        CHECK(!c.failed());
    }
    // the timeout: loading turns into failed, a late answer of the same request still counts
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        const auto gen = c.beginRequest(10.0, false);
        CHECK(!c.timedOut(10.0 + Cell::kRequestTimeout - 0.1));
        CHECK(c.timedOut(10.0 + Cell::kRequestTimeout));
        CHECK(c.onTimeout(NOTHING) == kRebuild);
        CHECK(c.failed() && c.view(NOTHING) == View::Failed);
        CHECK(c.onRequestDone(gen, ALL_3) == kRebuild);
        CHECK(!c.failed() && c.view(ALL_3) == View::Rows);
    }
    // the timeout with rows there: the rows stay, not a failure
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        c.beginRequest(0.0, false);
        CHECK(c.onTimeout(probe(true, false, 2)) == kRebuild);
        CHECK(!c.failed() && c.view(probe(true, false, 2)) == View::Rows);
    }
    // an answer of an old generation is dropped (reopened while the first was out for long, asked again)
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        const auto g1 = c.beginRequest(0.0, false);
        c.onClose();
        CHECK(c.onOpen(NOTHING, 2.0) == kRebuild);                      // a young request is not asked again
        c.onClose();
        CHECK(c.onOpen(NOTHING, Cell::kReopenRetry) == (kRebuild | kRequest));   // an old one is
        const auto g2 = c.beginRequest(Cell::kReopenRetry, false);
        CHECK(g2 != g1);
        CHECK(c.onRequestDone(g1, ALL_3) == kNone && c.pending());      // dropped
        CHECK(c.onRequestDone(g2, ALL_3) == kRebuild && !c.pending());
    }
    // closing while the request is out: the answer is taken, nothing is built for a closed one, opening later builds
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        const auto gen = c.beginRequest(0, false);
        c.onClose();
        CHECK(c.view(NOTHING) == View::Header);
        CHECK(c.onRequestDone(gen, ALL_3) == kNone && !c.pending());
        CHECK(c.onOpen(ALL_3, 1) == kRebuild && c.view(ALL_3) == View::Rows);
    }
    // a change of an open outfit builds again; of a closed one does nothing
    {
        Cell c;
        c.onOpen(ALL_3, 0);
        CHECK(c.onChanged(probe(true, true, 4)) == kRebuild);
        c.onClose();
        CHECK(c.onChanged(probe(true, true, 5)) == kNone);
        CHECK(c.onOpen(probe(true, true, 5), 9) == kRebuild);
    }
    // no AIS: no callback, the data becoming complete ends the request; the timeout too
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        c.beginRequest(0, true);
        CHECK(c.onChanged(probe(false, false, 1)) == kRebuild && c.pending());     // items without a version: not the reply
        CHECK(c.onChanged(probe(true, true, 3)) == kRebuild && !c.pending());
        CHECK(c.view(ALL_3) == View::Rows);
    }
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        c.beginRequest(0, true);
        c.onChanged(ALL_0);
        CHECK(!c.pending() && c.view(ALL_0) == View::Empty);
    }
    // no AIS: the version becoming known is the reply (the fetch asks only for an unknown version); a count that still
    // does not match with nothing in it is a failure now, not after 60 s of "loading"
    {
        Cell c;
        c.onOpen(probe(true, false, 0), 0);
        c.beginRequest(0, true);
        c.onChanged(probe(true, false, 0));
        CHECK(!c.pending() && c.failed() && c.view(probe(true, false, 0)) == View::Failed);
        Cell r;
        r.onOpen(probe(true, false, 2), 0);
        r.beginRequest(0, true);
        r.onChanged(probe(true, false, 2));          // rows there: settled with the rows
        CHECK(!r.pending() && !r.failed() && r.view(probe(true, false, 2)) == View::Rows);
    }
    // no AIS, the fetch refused with the version still unknown (the folder's fetch is going on): the request stays out,
    // "loading", and ends with that fetch's data, or at 60 s
    {
        Cell c;
        c.onOpen(NOTHING, 0);
        c.beginRequest(0, true);
        c.onChanged(NOTHING);                        // nothing new
        CHECK(c.pending() && c.view(NOTHING) == View::Loading && !c.timedOut(30.0));
        CHECK(c.timedOut(60.0));
        c.onTimeout(NOTHING);
        CHECK(c.failed());
        Cell d;
        d.onOpen(NOTHING, 0);
        d.beginRequest(0, true);
        d.onChanged(ALL_3);                          // the other fetch's data arrives
        CHECK(!d.pending() && d.view(ALL_3) == View::Rows);
    }
    // the search wants the contents of a closed outfit (built from the data, asked when missing) and ends
    {
        Cell c;
        CHECK(c.onSearch(true, ALL_3, 0) == kRebuild && c.wanted() && !c.isOpen());
        CHECK(c.view(ALL_3) == View::Header);               // a closed outfit still shows the header
        CHECK(c.onChanged(ALL_3) == kRebuild);
        CHECK(c.onSearch(false, ALL_3, 0) == kNone && !c.wanted());
        CHECK(c.onChanged(ALL_3) == kNone);
        Cell d;
        CHECK(d.onSearch(true, NOTHING, 0) == (kRebuild | kRequest));
        const auto gen = d.beginRequest(0, false);
        CHECK(d.onRequestDone(gen, ALL_3) == kRebuild);
    }
    // an open outfit stays wanted when the search ends
    {
        Cell c;
        c.onOpen(ALL_3, 0);
        c.onSearch(true, ALL_3, 0);
        c.onSearch(false, ALL_3, 0);
        CHECK(c.wanted() && c.isOpen());
    }
    // loading is shown only while a request is out: every state with an open cell and no rows
    {
        const DataProbe cases[] = { NOTHING, probe(true, false, 0), ALL_0, probe(true, true, 0, 1) };
        for (const DataProbe& d : cases)
        {
            Cell c;
            c.onOpen(d, 0);
            CHECK((c.view(d) == View::Loading) == c.pending());
            if (c.needsRequest(d))
            {
                c.beginRequest(0, false);
                CHECK((c.view(d) == View::Loading) == c.pending() && c.pending());
            }
            c.onRequestDone(c.generation(), d);
            CHECK((c.view(d) == View::Loading) == c.pending() && !c.pending());
        }
    }

    // request pool: at most 2 out, in the order wanted, no doubles, unwant, done frees a place
    {
        RequestPool<int> pool(2);
        pool.want(1); pool.want(2); pool.want(3); pool.want(2);
        CHECK(pool.queued() == 3 && pool.isQueued(2) && !pool.isQueued(9));
        int id = 0;
        CHECK(pool.next(id) && id == 1);
        CHECK(pool.next(id) && id == 2);
        CHECK(!pool.next(id) && pool.inFlight() == 2 && pool.queued() == 1);
        pool.want(1);                                   // already out: not queued again
        CHECK(pool.queued() == 1);
        pool.done(1);
        pool.want(4);
        pool.unwant(3);
        CHECK(pool.next(id) && id == 4);
        CHECK(!pool.next(id));
        pool.done(2); pool.done(4);
        CHECK(pool.inFlight() == 0 && pool.queued() == 0 && !pool.next(id));
        pool.want(5); pool.want(6);
        pool.clearQueue();
        CHECK(pool.queued() == 0 && !pool.next(id));
        pool.unwant(99);                                // not queued: nothing
    }

    // row order: flat view by title (ids break ties); favorites first only with fav_first
    {
        std::vector<std::string> none;
        std::vector<int> no_ids;
        std::string ta = "b", tb = "a", tc = "a";
        int ia = 1, ib = 2, ic = 3;
        RowView<int> a{ &none, &no_ids, &ta, &ia, true, false };
        RowView<int> b{ &none, &no_ids, &tb, &ib, false, false };
        RowView<int> c{ &none, &no_ids, &tc, &ic, false, false };
        CHECK(rowLess(b, a, false, nameCompare) && !rowLess(a, b, false, nameCompare));
        CHECK(rowLess(b, c, false, nameCompare) && !rowLess(c, b, false, nameCompare));   // same title: id 2 < 3
        CHECK(rowLess(a, b, true, nameCompare) && !rowLess(b, a, true, nameCompare));     // favorite first
        CHECK(!rowLess(a, a, true, nameCompare));
    }
    // hierarchy: a folder row is followed by its contents; an outfit named like a folder stays out of it
    {
        std::vector<std::string> p_f = { "Folder" };
        std::vector<int> i_f = { 10 };
        std::vector<std::string> p_fo = { "Folder", "Outfit" };
        std::vector<int> i_fo = { 10, 11 };
        std::vector<std::string> p_g = { "Zed" };
        std::vector<int> i_g = { 20 };
        std::vector<std::string> p_top = { "Folder2" };     // a top level outfit sorted after "Folder" and its contents
        std::vector<int> i_top = { 30 };
        std::string t_f = "Folder", t_fo = "Outfit", t_g = "Zed", t_top = "Folder2";
        int id_f = 10, id_fo = 11, id_g = 20, id_top = 30;
        RowView<int> f{ &p_f, &i_f, &t_f, &id_f, false, true };
        RowView<int> fo{ &p_fo, &i_fo, &t_fo, &id_fo, false, false };
        RowView<int> g{ &p_g, &i_g, &t_g, &id_g, false, false };
        RowView<int> top{ &p_top, &i_top, &t_top, &id_top, false, false };
        CHECK(rowLess(f, fo, false, nameCompare) && !rowLess(fo, f, false, nameCompare));
        CHECK(rowLess(fo, top, false, nameCompare) && rowLess(top, g, false, nameCompare));
        CHECK(rowLess(f, g, false, nameCompare));
        // a favorite outfit inside the folder comes before the folder's other outfit but after the folder row
        std::vector<std::string> p_fo2 = { "Folder", "Another" };
        std::vector<int> i_fo2 = { 10, 12 };
        std::string t_fo2 = "Another";
        int id_fo2 = 12;
        RowView<int> fo2{ &p_fo2, &i_fo2, &t_fo2, &id_fo2, false, false };
        fo.favorite = true;
        CHECK(rowLess(fo, fo2, true, nameCompare) && !rowLess(fo2, fo, true, nameCompare));
        CHECK(rowLess(fo2, fo, false, nameCompare));
        CHECK(rowLess(f, fo, true, nameCompare));
    }

    // rowShown: every folder above must be open
    {
        // 3 -> 2 -> 1 -> top; 0 is the top
        auto parent_of = [](int id) { return id <= 1 ? 0 : id - 1; };
        std::set<int> open;
        CHECK(rowShown(1, open, parent_of));            // top level folder row: shown
        CHECK(!rowShown(2, open, parent_of));
        open.insert(1);
        CHECK(rowShown(2, open, parent_of) && !rowShown(3, open, parent_of));
        open.insert(2);
        CHECK(rowShown(3, open, parent_of));
    }

    // the answer and the timeout are one rule: for every state of the data they end in the same view
    {
        const DataProbe probes[] = { NOTHING, ALL_0, ALL_3, probe(true, false, 0), probe(true, false, 2),
                                     probe(true, true, 0, 2), probe(false, false, 1) };
        for (const DataProbe& p : probes)
        {
            Cell a;
            Cell b;
            a.onOpen(NOTHING, 0);
            b.onOpen(NOTHING, 0);
            const auto ga = a.beginRequest(1.0, false);
            b.beginRequest(1.0, false);
            a.onRequestDone(ga, p);
            b.onTimeout(p);
            CHECK(a.view(p) == b.view(p));
            CHECK(a.failed() == b.failed() && a.settled() == b.settled() && a.pending() == b.pending());
            // the same folder asked again (open again): the same decision
            CHECK(a.needsRequest(p) == b.needsRequest(p));
        }
    }
    // a closed outfit asked by a selection (fetchOnly): the answer settles it though nothing is built
    {
        Cell c;
        CHECK((c.onOpen(NOTHING, 0) & kRequest) != 0);
        c.onClose();
        const auto g = c.beginRequest(1.0, false);
        CHECK(c.onRequestDone(g, ALL_3) == kNone && !c.pending() && c.settled());
        CHECK(c.view(ALL_3) == View::Header);       // closed: the header only
    }

    // search keys: name or any item, one case; an empty needle matches nothing
    {
        SearchKeys k;
        k.name = "BEACH DAY";
        k.items = { "RED HAT", "BLUE SHOES" };
        CHECK(k.matches("BEACH") && k.nameMatches("DAY"));
        CHECK(k.matches("SHOES") && !k.nameMatches("SHOES"));
        CHECK(!k.matches("GREEN") && !k.matches(""));
        SearchKeys none;
        CHECK(!none.matches("A"));
    }
    // search results: the first cap in the order of (name, id), the rest counted; the same on every call
    {
        std::vector<std::pair<std::string, int>> m = { { "D", 4 }, { "B", 2 }, { "A", 1 }, { "C", 3 }, { "B", 1 } };
        const SearchResult<int> r = pickShown(m, 3);
        CHECK(r.shown.size() == 3 && r.shown[0] == 1 && r.shown[1] == 1 && r.shown[2] == 2 && r.more == 2);
        const SearchResult<int> all = pickShown(m, 10);
        CHECK(all.shown.size() == 5 && all.more == 0 && all.shown.back() == 4);
        CHECK(pickShown(m, 3).shown == r.shown);
        CHECK(pickShown(std::vector<std::pair<std::string, int>>(), 3).shown.empty());
        CHECK(capIsReasonable(kMaxSearchResults));
    }
    // typing: every keystroke moves the time back; the filter is applied once, after the pause
    {
        Debounce d;
        CHECK(!d.pending() && !d.due(100.0));
        d.touch(0.0);
        d.touch(0.10);
        d.touch(0.20);      // a burst of keystrokes (an IME commit or a paste is one touch)
        CHECK(d.pending() && !d.due(0.30) && !d.due(0.34));
        CHECK(d.due(0.20 + Debounce::kDelay));
        d.clear();
        CHECK(!d.pending() && !d.due(10.0));
        d.touch(5.0);
        CHECK(!d.due(5.0) && d.due(5.0 + Debounce::kDelay));
    }
    // the pool when an outfit is forgotten while its request is out: done() frees the place at once, a late answer
    // (done() again) changes nothing, and the next outfit goes out (no leak: the search never stops at 4 stuck places)
    {
        RequestPool<int> pool(4);
        for (int i = 1; i <= 6; ++i)
        {
            pool.want(i);
        }
        int id = 0;
        for (int i = 1; i <= 4; ++i)
        {
            CHECK(pool.next(id) && id == i);
        }
        CHECK(!pool.next(id) && pool.inFlight() == 4 && pool.queued() == 2);
        pool.done(1);                           // forget() of outfit 1 frees its place
        CHECK(pool.inFlight() == 3 && pool.next(id) && id == 5);
        pool.done(1);                           // its late answer: no entry, nothing to free, no double count
        CHECK(pool.inFlight() == 4 && !pool.next(id));
        pool.want(1);                           // tracked again and wanted: waits its turn like any other
        CHECK(pool.queued() == 2 && pool.isQueued(1));
        pool.done(2);
        pool.done(3);
        CHECK(pool.next(id) && id == 6 && pool.next(id) && id == 1);
        for (int i : { 4, 5, 6, 1 })
        {
            pool.done(i);
        }
        CHECK(pool.inFlight() == 0 && pool.queued() == 0);
    }

    // a new filter: the outfits shown before and now stay, the others go or come
    {
        const std::set<int> before = { 1, 2, 3 };
        const std::set<int> now = { 2, 3, 4 };
        const ShownDiff<int> diff = diffShown(before, now);
        CHECK(diff.hide == std::vector<int>({ 1 }) && diff.show == std::vector<int>({ 4 }) &&
              diff.keep == std::vector<int>({ 2, 3 }));
        const ShownDiff<int> none = diffShown(before, std::set<int>());
        CHECK(none.hide.size() == 3 && none.show.empty() && none.keep.empty());
        const ShownDiff<int> first = diffShown(std::set<int>(), now);
        CHECK(first.show.size() == 3 && first.hide.empty() && first.keep.empty());
    }
    // the items that the links of an outfit point to (rename, arrival of a missing one): the outfits to rebuild
    {
        TargetIndex<int> index;
        CHECK(index.ownersOf(7) == nullptr);
        index.watch(1, { 7, 8 });
        index.watch(2, { 8 });
        CHECK(index.ownersOf(7) && index.ownersOf(7)->size() == 1 && index.ownersOf(8)->size() == 2);
        index.watch(1, { 9 });                   // a new build replaces what the outfit watched
        CHECK(index.ownersOf(7) == nullptr && index.ownersOf(8)->size() == 1 && index.ownersOf(9)->count(1) == 1);
        index.unwatch(2);
        CHECK(index.ownersOf(8) == nullptr && index.size() == 1);
        index.unwatch(1);
        index.unwatch(1);                        // twice: nothing
        CHECK(index.size() == 0 && index.ownersOf(9) == nullptr);
        index.watch(3, std::set<int>());         // nothing to watch: nothing kept
        CHECK(index.size() == 0);
    }
    // the folder fetch without the inventory API: the version is reset only for a folder with items missing, and not
    // while the last fetch's timer runs
    {
        CHECK(shouldResetVersion(true, false, 100.0, -1e9));
        CHECK(!shouldResetVersion(false, false, 100.0, -1e9));     // unknown already: fetch() asks by itself
        CHECK(!shouldResetVersion(true, true, 100.0, -1e9));       // complete: nothing missing
        CHECK(!shouldResetVersion(true, false, 105.0, 100.0));     // this loader's last fetch is recent
        CHECK(shouldResetVersion(true, false, 110.0, 100.0));
        // folders can be asked for with the inventory API or a region capability; with neither a request waits
        CHECK(folderFetchPossible(true, false) && folderFetchPossible(false, true) && folderFetchPossible(true, true));
        CHECK(!folderFetchPossible(false, false));
        // an open outfit waiting for the capability gives up after the request timeout (the capabilities failed)
        CHECK(!waitedTooLong(-1.0, 1e6) && !waitedTooLong(100.0, 159.0) && waitedTooLong(100.0, 160.0));
        {
            Cell c;
            c.onOpen(NOTHING, 0);
            CHECK(c.needsRequest(NOTHING));
            c.failWithoutRequest();
            CHECK(c.failed() && !c.pending() && !c.needsRequest(NOTHING) && c.view(NOTHING) == View::Failed);
            CHECK(!c.settled());                                     // nothing was asked: nothing came back
            CHECK((c.onOpen(NOTHING, 200.0) & kRequest) != 0);       // opening it again asks again
            CHECK(!c.failed());
        }
        // a folder that is complete with links that have no target yet (no rows): giving up is still a failure after the
        // next change, and opening it again asks (a request that never went out does not settle anything)
        {
            Cell c;
            c.onOpen(probe(true, true, 0, 2), 0);
            c.failWithoutRequest();
            c.onChanged(probe(true, true, 0, 2));
            CHECK(c.failed() && !c.settled() && c.view(probe(true, true, 0, 2)) == View::Failed);
            c.onChanged(probe(true, true, 3));                       // everything is there now (the links got targets)
            CHECK(!c.failed());
            Cell r;
            r.onOpen(probe(true, true, 0, 2), 0);
            r.failWithoutRequest();
            r.onChanged(probe(true, true, 0, 2));
            CHECK((r.onOpen(probe(true, true, 0, 2), 200.0) & kRequest) != 0 && !r.failed());
            // with rows (some links resolved) it is the same: not settled, and opening it again asks
            Cell w;
            w.onOpen(probe(true, true, 1, 1), 0);
            w.failWithoutRequest();
            w.onChanged(probe(true, true, 1, 1));
            CHECK(w.failed() && !w.settled());
            CHECK((w.onOpen(probe(true, true, 1, 1), 200.0) & kRequest) != 0 && !w.failed());
        }
        // a request without a callback is looked at again when the version became known (a reply with no item gives
        // no notice), nothing else
        CHECK(replyByVersion(true, true) && !replyByVersion(true, false) && !replyByVersion(false, true));
        {
            Cell c;
            c.onOpen(NOTHING, 0);
            CHECK(!c.waitsForVersion());
            c.beginRequest(0, true);
            CHECK(c.waitsForVersion());
            c.onChanged(probe(true, true, 0));       // the empty reply: the version is known
            CHECK(!c.waitsForVersion() && c.view(ALL_0) == View::Empty);
            Cell a;
            a.onOpen(NOTHING, 0);
            a.beginRequest(0, false);
            CHECK(!a.waitsForVersion());             // a callback comes: nothing to look at
        }
    }
    // the owner is told once per time the data gets all there (open or not); again after it was not
    {
        CHECK(shouldTellFetched(true, false) && !shouldTellFetched(true, true) && !shouldTellFetched(false, false));
    }
    // the search ends: an open outfit keeps its place in the queue ("expand all" asked for it)
    {
        CHECK(dropFromQueueOnSearchEnd(false) && !dropFromQueueOnSearchEnd(true));
    }
    // "and N more" once when the filter is applied; not for arrivals, not with nothing more
    {
        CHECK(tellSearchMore(false, 5) && !tellSearchMore(true, 5) && !tellSearchMore(false, 0));
    }

    // link targets: a rename reaches the built outfits that link to a loaded target, an arrival the ones that waited for
    // it (built or only asked by fetchOnly); a change of the other kind reaches nobody
    {
        LinkWatch<int> links;
        links.watch(1, { 10, 11 }, { 20 });            // a built outfit
        links.watchMissing(2, { 20, 21 });             // a closed one asked by fetchOnly: only what is missing
        CHECK(links.dirtyFor(10, true, false) == std::set<int>({ 1 }));
        CHECK(links.dirtyFor(10, false, true).empty());            // a loaded target is not "arriving"
        CHECK(links.dirtyFor(20, true, false).empty());            // a missing target is not "renamed"
        CHECK(links.dirtyFor(20, false, true) == std::set<int>({ 1, 2 }));
        CHECK(links.dirtyFor(21, false, true) == std::set<int>({ 2 }));
        CHECK(links.dirtyFor(99, true, true).empty());
        links.watchMissing(2, std::set<int>());                    // all there: nothing is watched
        CHECK(links.dirtyFor(21, false, true).empty() && links.dirtyFor(20, false, true) == std::set<int>({ 1 }));
        // a built outfit that also asks for the missing ones keeps what it watches loaded
        links.watchMissing(1, { 22 });
        CHECK(links.dirtyFor(10, true, false) == std::set<int>({ 1 }) && links.dirtyFor(22, false, true) == std::set<int>({ 1 }));
        // its rows are dropped: the loaded targets go, the missing ones stay (the data is not all there until they arrive)
        links.unwatchLoaded(1);
        CHECK(links.dirtyFor(10, true, false).empty() && links.dirtyFor(22, false, true) == std::set<int>({ 1 }));
        links.unwatchMissing(1);
        CHECK(links.dirtyFor(22, false, true).empty());
        links.watch(1, { 10 }, { 22 });
        links.unwatch(1);
        CHECK(links.dirtyFor(10, true, true).empty() && links.dirtyFor(22, true, true).empty());
        // collecting adds to what is there (no allocation for an item nobody watches)
        links.watch(4, { 30 }, std::set<int>());
        std::set<int> out = { 99 };
        links.collectDirty(31, true, true, out);
        CHECK(out == std::set<int>({ 99 }));
        links.collectDirty(30, true, false, out);
        CHECK(out == std::set<int>({ 4, 99 }));
    }
    // an open outfit whose request could not go out (nothing can be asked): it keeps waiting while a request is wanted
    // (the decision wantContents made at the opening), also when it is settled with rows but the folder is incomplete
    // (an earlier answer): a teleport, then opening it, must ask once the capability is there
    {
        const DataProbe partial = probe(true, false, 2);              // an earlier answer: rows, the count does not match
        Cell c;
        c.onOpen(NOTHING, 0);
        c.onRequestDone(c.beginRequest(0, false), partial);       // settled, with rows, the folder not complete
        c.onClose();
        CHECK(!c.keepsWaitingForRequest(partial));                 // closed
        CHECK((c.onOpen(partial, 100.0) & kRequest) != 0);          // opened again: a request is wanted
        CHECK(c.keepsWaitingForRequest(partial) && !c.needsRequest(partial));   // it keeps waiting (needsRequest refuses it)
        CHECK(!c.keepsWaitingForRequest(ALL_3));                    // all there
        CHECK(!c.keepsWaitingForRequest(probe(true, true, 0, 2)));  // settled, complete, only broken links: not asked
        c.beginRequest(100.0, false);
        CHECK(!c.keepsWaitingForRequest(partial));                 // a request is out
        Cell f;
        f.onOpen(NOTHING, 0);
        f.failWithoutRequest();
        CHECK(!f.keepsWaitingForRequest(NOTHING));                 // gave up: waits no more
        Cell n;
        n.onOpen(NOTHING, 0);
        CHECK(n.keepsWaitingForRequest(NOTHING));                  // never asked: waits
        CHECK(!n.keepsWaitingForRequest(ALL_3));                   // never asked, and the data is all there: nothing to ask
    }
    // the folder fetch refused: the version is given back, and the request ends at once when the version is then known
    {
        CHECK(giveVersionBack(false, true) && !giveVersionBack(true, true) && !giveVersionBack(false, false));
        // refused: ends at once only when the version is known after giving it back (nothing is going on); refused
        // with the version still unknown the folder's fetch is going on: the request stays out
        CHECK(requestEndsAtOnce(false, true) && !requestEndsAtOnce(false, false));
        CHECK(!requestEndsAtOnce(true, true) && !requestEndsAtOnce(true, false));
    }
    // an update by arrivals leaves the tabs that stay and arranges; an apply sets the highlight again and leaves the
    // arranging to itself
    {
        CHECK(updateWork(true).rehighlightKept && !updateWork(true).arrange);
        CHECK(!updateWork(false).rehighlightKept && updateWork(false).arrange);
    }

    if (failures == 0)
    {
        std::printf("outfitlistlogic_test: all passed\n");
    }
    return failures == 0 ? 0 : 1;
}
