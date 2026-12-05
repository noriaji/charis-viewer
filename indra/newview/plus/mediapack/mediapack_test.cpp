// Standalone test of the media pack's checks (not part of the viewer build). Build and run with run_test.bat, or:
//   cl /nologo /EHsc /std:c++17 /utf-8 mediapack_test.cpp && mediapack_test.exe
// It covers packspec.h (paths, SHA-256 text, pack.ok), packstate.h (the table of research/415 4.2, row by row) and
// packzip.h (the zip the pack comes in: what it accepts and every way it is refused).
#include "packspec.h"
#include "packstate.h"
#include "packzip.h"
#include "mediapackplan.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

using namespace plus::mediapack;
namespace fs = std::filesystem;

static int sFailed = 0;
#define CHECK(c)                                                              \
    do                                                                        \
    {                                                                         \
        if (!(c))                                                             \
        {                                                                     \
            printf("FAIL line %d: %s\n", __LINE__, #c);                       \
            ++sFailed;                                                        \
        }                                                                     \
    } while (0)

// ------------------------------------------------------------------ paths and text
static void paths()
{
    CHECK(validRelPath("llplugin/libcef.dll"));
    CHECK(validRelPath("llplugin/plugins/access/libfoo_plugin.dll"));
    CHECK(validRelPath("pack.ok"));
    CHECK(!validRelPath(""));
    CHECK(!validRelPath("/etc/passwd"));
    CHECK(!validRelPath("../x"));
    CHECK(!validRelPath("a/../b"));
    CHECK(!validRelPath("a/./b"));
    CHECK(!validRelPath("a/"));
    CHECK(!validRelPath("a//b"));
    CHECK(!validRelPath("a\\b"));
    CHECK(!validRelPath("C:/x"));
    CHECK(!validRelPath("C:x"));
    CHECK(!validRelPath("a.dll:stream"));   // an alternate data stream
    CHECK(!validRelPath("a/con"));
    CHECK(!validRelPath("a/CON.txt"));
    CHECK(!validRelPath("a/Nul "));
    CHECK(!validRelPath("a/com1"));
    CHECK(!validRelPath("a/LPT9.dll"));
    CHECK(validRelPath("a/com10"));   // not a device
    CHECK(validRelPath("a/console.dll"));
    CHECK(!validRelPath("a/con .txt"));   // spaces before the extension
    CHECK(!validRelPath("a/AUX  .dll"));
    CHECK(!validRelPath("a/b."));
    CHECK(!validRelPath("a/b "));
    CHECK(!validRelPath(std::string("a\x01") + "b"));
    CHECK(!validRelPath("a/\xc3\xa9"));    // non-ASCII
    CHECK(!validRelPath("a/b*c"));
    CHECK(validRelPath(std::string(240, 'a')));   // the limit
    CHECK(!validRelPath(std::string(241, 'a')));

    CHECK(validSha256(std::string(64, 'a')));
    CHECK(!validSha256(std::string(63, 'a')));
    CHECK(!validSha256(std::string(65, 'a')));
    CHECK(!validSha256(std::string(63, 'a') + "A"));   // upper case
    CHECK(!validSha256(std::string(63, 'a') + "g"));
    CHECK(packId(Kind::Browser, 1) == "browser-abi1" && packId(Kind::Stream, 12) == "stream-abi12");

    CHECK(plainHttpsUrl("https://github.com/x/y/releases/download/media-1/a.zip"));
    CHECK(!plainHttpsUrl("http://github.com/x"));
    CHECK(!plainHttpsUrl("https://a.example/x\" y"));   // a quote could end curl's argument
    CHECK(!plainHttpsUrl("https://a.example/x y"));
    CHECK(!plainHttpsUrl("https://a.example/x\\y"));
    CHECK(!plainHttpsUrl("https://"));
}

static void ids()
{
    const std::string sha = "1a2b3c4d" + std::string(56, 'e');
    const PackFile files[] = { { "llplugin/a.dll", 5 } };
    PackSpec cur = { Kind::Browser, 2, "https://example.invalid/x.zip", "x.zip", 100, sha.c_str(), files, 1, 148 };
    CHECK(packId(cur) == "browser-abi2-1a2b3c4d");
    PackSpec bare = cur;
    const std::string none;
    bare.sha256 = none.c_str();
    CHECK(packId(bare) == "browser-abi2");

    Kind k;
    int abi = 0;
    std::string h;
    CHECK(parsePackId("browser-abi2-1a2b3c4d", k, abi, h) && k == Kind::Browser && abi == 2 && h == "1a2b3c4d");
    CHECK(parsePackId("stream-abi11", k, abi, h) && k == Kind::Stream && abi == 11 && h.empty());
    CHECK(!parsePackId("stream-abi", k, abi, h));
    CHECK(!parsePackId("stream-abix", k, abi, h));
    CHECK(!parsePackId("other-abi1", k, abi, h));
    CHECK(!parsePackId("browser-abi2-1A2B3C4D", k, abi, h));   // upper case
    CHECK(!parsePackId("browser-abi2-1a2b3c4", k, abi, h));    // 7 digits
    CHECK(!parsePackId("browser-abi2-1a2b3c4d0", k, abi, h));  // 9 digits
    CHECK(!parsePackId("browser-abi2~1a2b3c4d", k, abi, h));
    CHECK(!parsePackId("browser-abi1234567", k, abi, h));      // abi of 7 digits

    // how names in the folder read (the cleaner acts on these forms only)
    std::string id;
    CHECK(entryForm("browser-abi2-1a2b3c4d", id) == EntryForm::Pack && id == "browser-abi2-1a2b3c4d");
    CHECK(entryForm(".tmp-browser-abi2-1a2b3c4d~5f-3", id) == EntryForm::Tmp && id == "browser-abi2-1a2b3c4d");
    CHECK(entryForm(".old-stream-abi1~9-0", id) == EntryForm::Old && id == "stream-abi1");
    CHECK(entryForm("browser-abi2-1a2b3c4d.zip", id) == EntryForm::Zip && id == "browser-abi2-1a2b3c4d");
    CHECK(entryForm("browser-abi2-1a2b3c4d.zip.part", id) == EntryForm::Part && id == "browser-abi2-1a2b3c4d");
    CHECK(entryForm(".lock-browser-abi2-1a2b3c4d", id) == EntryForm::None && id.empty());
    CHECK(entryForm("notes.txt", id) == EntryForm::None);
    CHECK(entryForm(".tmp-browser-abi2-1a2b3c4d", id) == EntryForm::None);   // no "~"
    CHECK(entryForm(".tmp-browser-abi2-1a2b3c4d~", id) == EntryForm::None);  // nothing after it
    CHECK(entryForm(".tmp-?-abi2~1", id) == EntryForm::None);               // a name with non-ASCII characters (read as '?')

    // current / stale / other hash / newer: only an OLDER abi is stale (a newer viewer's pack is not ours)
    CHECK(roleOfId("browser-abi2-1a2b3c4d", cur) == IdRole::Current);
    CHECK(roleOfId("browser-abi2-ffffffff", cur) == IdRole::OtherHash);   // the same abi made again: an update, never auto-removed
    CHECK(roleOfId("browser-abi1-1a2b3c4d", cur) == IdRole::Stale);
    CHECK(roleOfId("browser-abi1", cur) == IdRole::Stale);
    CHECK(roleOfId("browser-abi3-1a2b3c4d", cur) == IdRole::Newer);
    CHECK(roleOfId("browser-abi3", cur) == IdRole::Newer);
    CHECK(roleOfId("stream-abi1", cur) == IdRole::Other);   // the other kind
    CHECK(roleOfId("junk", cur) == IdRole::Other);

    // a table row that is not sound is not published
    CHECK(published(cur));
    PackSpec bad = cur;
    bad.url = "http://example.invalid/x.zip";
    CHECK(!published(bad));
    bad = cur;
    bad.fileCount = 4097;
    CHECK(!published(bad));
    bad = cur;
    bad.size = uint64_t(1) << 32;
    CHECK(!published(bad));
    const PackFile outside[] = { { "other/a.dll", 5 } };
    bad = cur;
    bad.files = outside;
    CHECK(!published(bad));   // not below llplugin/
    const PackFile twice[] = { { "llplugin/a.dll", 5 }, { "llplugin/A.dll", 5 } };
    bad = cur;
    bad.files = twice;
    bad.fileCount = 2;
    CHECK(!published(bad));   // two names Windows folds into one
    const PackFile dotdot[] = { { "llplugin/../a.dll", 5 } };
    bad = cur;
    bad.files = dotdot;
    CHECK(!published(bad));
}

static const PackFile kFiles[] = { { "llplugin/media_plugin_cef.dll", 11 }, { "llplugin/sub/libcef.dll", 5000 }, { "llplugin/empty.bin", 0 } };

static PackSpec specOf(const PackFile* files, size_t n, const std::string* sha, uint64_t size = 1234)
{
    return PackSpec{ Kind::Browser, 1, "https://example.invalid/x.zip", "x.zip", size, sha->c_str(), files, n, 148 };
}

static void packOk()
{
    const std::string sha(64, 'b');
    const PackSpec spec = specOf(kFiles, 3, &sha);
    CHECK(published(spec));
    const std::string text = writePackOk(spec);
    PackOk ok;
    CHECK(parsePackOk(text, ok));
    CHECK(packOkMatches(ok, spec));
    CHECK(ok.files.size() == 3 && ok.files[1].first == 5000);

    // another abi, kind, hash, size, name or count is not this pack
    PackOk other = ok;
    other.abi = 2;
    CHECK(!packOkMatches(other, spec));
    other = ok;
    other.kind = Kind::Stream;
    CHECK(!packOkMatches(other, spec));
    other = ok;
    other.sha256 = std::string(64, 'c');
    CHECK(!packOkMatches(other, spec));
    other = ok;
    other.files[0].first = 12;
    CHECK(!packOkMatches(other, spec));
    other = ok;
    other.files[2].second = "llplugin/other.bin";
    CHECK(!packOkMatches(other, spec));
    other = ok;
    other.files.pop_back();
    CHECK(!packOkMatches(other, spec));

    // text that is not exactly what writePackOk makes
    auto bad = [&](const std::string& t) { PackOk o; return !parsePackOk(t, o); };
    CHECK(bad(""));
    CHECK(bad(text.substr(0, text.size() - 1)));                       // the last line has no "\n"
    CHECK(bad(text + "1 llplugin/more.bin\n"));                        // more than the count
    CHECK(bad(text + "\n"));
    {
        std::string t = text;
        t.replace(t.find("files 3"), 7, "files 4");                     // count above the lines
        CHECK(bad(t));
        t = text;
        t.replace(t.find("files 3"), 7, "files 2");                    // count below the lines
        CHECK(bad(t));
        t = text;
        t.replace(t.find("abi 1"), 5, "abi 0");
        CHECK(bad(t));
        t = text;
        t.replace(t.find("CHARIS-MEDIAPACK 1"), 18, "CHARIS-MEDIAPACK 2");
        CHECK(bad(t));
        t = text;
        t.replace(t.find(std::string(64, 'b')), 64, std::string(63, 'b') + "B");
        CHECK(bad(t));
        t = text;
        t.replace(t.find("llplugin/empty.bin"), 18, "llplugin/../e.bin");   // a path out
        CHECK(bad(t));
        t = text;
        t.replace(t.find("kind browser"), 12, "kind browsex");
        CHECK(bad(t));
    }
    // a pack that is not published
    const std::string none;
    CHECK(!published(specOf(nullptr, 0, &none, 0)));
    CHECK(!published(specOf(kFiles, 3, &none)));   // no sha
}

// ------------------------------------------------------------------ the state table (research/415 4.2)
struct Row
{
    State from;
    Event event;
    State to;
    Context ctx;
};

static void stateTable()
{
    Context idle;                                  // nothing else going on, the lock is free
    Context busy;  busy.anotherActive = true;      // another pack is Downloading ...
    Context locked; locked.lockFree = false;       // another Charis holds the lock
    Context file;  file.file = true;
    Context fileLocked; fileLocked.file = true; fileLocked.lockFree = false;
    Context fileBusy; fileBusy.file = true; fileBusy.anotherActive = true;
    Context none;  none.reinstallsLeft = 0;

    const std::vector<Row> rows = {
        { State::NotInstalled, Event::UserInstall, State::Downloading, idle },
        { State::NotInstalled, Event::UserInstall, State::Queued, busy },
        { State::NotInstalled, Event::UserInstall, State::WaitingOther, locked },
        { State::NotInstalled, Event::UserInstallFile, State::Verifying, file },
        { State::NotInstalled, Event::UserInstallFile, State::Queued, fileBusy },
        { State::NotInstalled, Event::UserInstallFile, State::WaitingOther, fileLocked },
        { State::Failed, Event::UserInstall, State::Downloading, idle },
        { State::Failed, Event::UserInstallFile, State::Verifying, file },
        { State::Failed, Event::UserInstall, State::Queued, busy },
        { State::Failed, Event::UserInstall, State::WaitingOther, locked },
        { State::Failed, Event::UserInstallFile, State::Queued, fileBusy },
        { State::Failed, Event::UserInstallFile, State::WaitingOther, fileLocked },
        { State::Corrupt, Event::UserInstall, State::Queued, busy },
        { State::Corrupt, Event::UserInstall, State::WaitingOther, locked },
        { State::Corrupt, Event::UserInstallFile, State::Queued, fileBusy },
        { State::Corrupt, Event::UserInstallFile, State::WaitingOther, fileLocked },
        { State::Corrupt, Event::UserInstall, State::Downloading, idle },
        { State::Corrupt, Event::UserInstallFile, State::Verifying, file },
        { State::Corrupt, Event::UserRemove, State::Removing, idle },
        { State::Failed, Event::UserRemove, State::Removing, idle },
        { State::NotInstalled, Event::OtherInstalled, State::Ready, idle },
        { State::Failed, Event::OtherInstalled, State::Ready, idle },
        { State::Queued, Event::OtherInstalled, State::Ready, idle },
        { State::Removing, Event::RemoveDone, State::NotInstalled, idle },
        { State::Removing, Event::RemoveFailed, State::Failed, idle },
        { State::Removing, Event::RemoveRestored, State::Ready, idle },
        { State::Queued, Event::QueueTurn, State::Downloading, idle },
        { State::Queued, Event::QueueTurn, State::Verifying, file },
        { State::Queued, Event::QueueTurn, State::WaitingOther, locked },
        { State::Queued, Event::Cancel, State::NotInstalled, idle },
        { State::Queued, Event::LockError, State::Failed, idle },
        { State::WaitingOther, Event::LockAcquired, State::Downloading, idle },
        { State::WaitingOther, Event::LockAcquired, State::Verifying, file },
        { State::WaitingOther, Event::OtherInstalled, State::Ready, idle },
        { State::WaitingOther, Event::Cancel, State::NotInstalled, idle },
        { State::WaitingOther, Event::LockError, State::Failed, idle },
        { State::Downloading, Event::DownloadFinished, State::Verifying, idle },
        { State::Downloading, Event::DownloadFailed, State::Failed, idle },
        { State::Downloading, Event::Cancel, State::NotInstalled, idle },
        { State::Verifying, Event::HashOk, State::Extracting, idle },
        { State::Verifying, Event::HashBad, State::Failed, idle },
        { State::Verifying, Event::Cancel, State::NotInstalled, idle },
        { State::Extracting, Event::ExtractOk, State::Ready, idle },
        { State::Extracting, Event::ExtractFailed, State::Failed, idle },
        { State::Extracting, Event::Cancel, State::NotInstalled, idle },
        { State::Ready, Event::LightCheckFailed, State::Corrupt, idle },
        { State::Ready, Event::UserRemove, State::Removing, idle },
    };
    for (const Row& r : rows)
    {
        const Next n = nextState(r.from, r.event, r.ctx);
        CHECK(n.valid && n.state == r.to);
    }

    // every other (state, event) is ignored: the state stays (a double click, a late finish after a cancel)
    const State states[] = { State::Unavailable, State::NotInstalled, State::Queued, State::WaitingOther, State::Downloading,
                             State::Verifying, State::Extracting, State::Ready, State::Failed, State::Corrupt, State::Removing };
    const Event events[] = { Event::UserInstall, Event::UserInstallFile, Event::QueueTurn, Event::LockAcquired, Event::OtherInstalled,
                             Event::DownloadFinished, Event::DownloadFailed, Event::HashOk, Event::HashBad, Event::ExtractOk,
                             Event::ExtractFailed, Event::Cancel, Event::LightCheckFailed, Event::UserRemove, Event::LockError,
                             Event::RemoveDone, Event::RemoveFailed, Event::RemoveRestored };
    const Context contexts[] = { idle, busy, locked, file, fileLocked, fileBusy };
    for (const State s : states)
    {
        for (const Event e : events)
        {
            bool listed = false;
            for (const Context& c : contexts)
            {
                const Next n = nextState(s, e, c);
                bool inRows = false;
                for (const Row& r : rows)
                {
                    inRows = inRows || (r.from == s && r.event == e && n.valid && n.state == r.to);
                }
                bool anyRow = false;
                for (const Row& r : rows)
                {
                    anyRow = anyRow || (r.from == s && r.event == e);
                }
                listed = listed || anyRow;
                if (!(n.valid == anyRow && (!n.valid || inRows)))
                {
                    printf("table: state %d event %d context %d -> valid %d state %d (row listed %d)\n", int(s), int(e), int(&c - contexts), int(n.valid), int(n.state), int(anyRow));
                }
                CHECK(n.valid == anyRow && (!n.valid || inRows));
            }
            (void)listed;
        }
    }
    // Failed and Corrupt take an install again only while the session's tries last; a first install (NotInstalled) always
    CHECK(!nextState(State::Corrupt, Event::UserInstall, none).valid);
    CHECK(!nextState(State::Corrupt, Event::UserInstallFile, none).valid);
    CHECK(!nextState(State::Failed, Event::UserInstall, none).valid);
    CHECK(!nextState(State::Failed, Event::UserInstallFile, none).valid);
    CHECK(nextState(State::NotInstalled, Event::UserInstall, none).valid);
    // a removal takes no install, no cancel
    CHECK(!nextState(State::Removing, Event::UserInstall).valid && !nextState(State::Removing, Event::Cancel).valid);
    CHECK(isChanging(State::Removing) && !isInProgress(State::Removing) && !isBusy(State::Removing));
    // Unavailable takes nothing; Ready takes no install
    for (const Event e : events)
    {
        CHECK(!nextState(State::Unavailable, e).valid);
    }
    CHECK(!nextState(State::Ready, Event::UserInstall).valid);
    CHECK(isBusy(State::Downloading) && isBusy(State::Verifying) && isBusy(State::Extracting) && !isBusy(State::Queued));
    CHECK(isInProgress(State::Queued) && isInProgress(State::WaitingOther) && !isInProgress(State::Ready) && !isInProgress(State::Failed));
}

// ------------------------------------------------------------------ zip
struct Item
{
    std::string name;
    std::string data;
    uint16_t method = 0;                 // 0 stored, 8: data is a deflate "stored block" (the stand-in inflater reads it)
    int64_t crcDelta = 0;                // added to the true CRC-32
    std::string localName;               // "" = the same as name
    uint16_t flags = 0;
    bool overlapPrevious = false;        // the local header offset is the previous entry's
    uint32_t declaredRawDelta = 0;       // added to the raw size in the central directory
};

// What the cleaner does with every (form, role, pack.ok, kind ready) -- the rules of research/415 4.2 and the review of 2b841246c6
static void cleaning()
{
    const EntryForm forms[] = { EntryForm::None, EntryForm::Pack, EntryForm::Tmp, EntryForm::Old, EntryForm::Zip, EntryForm::Part };
    const IdRole roles[] = { IdRole::Current, IdRole::Stale, IdRole::OtherHash, IdRole::Newer, IdRole::Other };
    for (const EntryForm f : forms)
    {
        for (const IdRole r : roles)
        {
            for (int ok = 0; ok < 2; ++ok)
            {
                for (int ready = 0; ready < 2; ++ready)
                {
                    CleanAction want;
                    if (f == EntryForm::None || r == IdRole::Newer || r == IdRole::Other)
                    {
                        want = CleanAction::Keep;
                    }
                    else if (f != EntryForm::Pack)
                    {
                        want = CleanAction::Delete;
                    }
                    else if (r == IdRole::Current)
                    {
                        want = ok ? CleanAction::Keep : CleanAction::PutAside;
                    }
                    else if (r == IdRole::Stale)
                    {
                        want = ready ? CleanAction::PutAside : CleanAction::Keep;
                    }
                    else
                    {
                        want = CleanAction::Keep;   // OtherHash
                    }
                    CleanFacts facts;
                    facts.hasPackOk = ok != 0;
                    facts.kindReady = ready != 0;
                    CHECK(cleanActionFor(f, r, facts) == want);
                }
            }
        }
    }
    // a newer viewer's leftovers and zips are never touched, an update (other hash) is never removed on its own
    CleanFacts all;
    all.hasPackOk = true;
    all.kindReady = true;
    CleanFacts none;
    CHECK(cleanActionFor(EntryForm::Pack, IdRole::Newer, all) == CleanAction::Keep);
    CHECK(cleanActionFor(EntryForm::Pack, IdRole::OtherHash, all) == CleanAction::Keep);
    CHECK(cleanActionFor(EntryForm::Zip, IdRole::Newer, none) == CleanAction::Keep);
}

static void put16(std::string& s, uint16_t v) { s += char(v & 0xff); s += char(v >> 8); }
static void put32(std::string& s, uint32_t v) { put16(s, uint16_t(v & 0xffff)); put16(s, uint16_t(v >> 16)); }

static uint32_t crcOf(const std::string& d)
{
    return plus::mediapack::zipdetail::crcUpdate(0, reinterpret_cast<const uint8_t*>(d.data()), d.size());
}

// method 8 body: one stored deflate block holding the data
static std::string storedBlock(const std::string& data)
{
    std::string b;
    b += char(1);
    put16(b, uint16_t(data.size()));
    put16(b, uint16_t(~uint16_t(data.size())));
    return b + data;
}

struct ZipOptions
{
    uint16_t commentLen = 0;       // stated in the end record
    std::string trailingBytes;     // after the end record (more than the comment says)
    bool zip64Marker = false;
    uint16_t diskStart = 0;
};

static std::string makeZip(const std::vector<Item>& items, const ZipOptions& opt = ZipOptions())
{
    std::string out, cd;
    uint32_t prevOffset = 0;
    for (size_t i = 0; i < items.size(); ++i)
    {
        const Item& it = items[i];
        const std::string body = it.method == 8 ? storedBlock(it.data) : it.data;
        const uint32_t offset = uint32_t(out.size());
        const std::string lname = it.localName.empty() ? it.name : it.localName;
        const uint32_t crc = uint32_t(int64_t(crcOf(it.data)) + it.crcDelta);
        put32(out, 0x04034b50u);
        put16(out, 20);
        put16(out, it.flags);
        put16(out, it.method);
        put32(out, 0);
        put32(out, crc);
        put32(out, uint32_t(body.size()));
        put32(out, uint32_t(it.data.size()));
        put16(out, uint16_t(lname.size()));
        put16(out, 0);
        out += lname;
        out += body;

        put32(cd, 0x02014b50u);
        put16(cd, 20);
        put16(cd, 20);
        put16(cd, it.flags);
        put16(cd, it.method);
        put32(cd, 0);
        put32(cd, crc);
        put32(cd, uint32_t(body.size()));
        put32(cd, opt.zip64Marker ? 0xFFFFFFFFu : uint32_t(it.data.size()) + it.declaredRawDelta);
        put16(cd, uint16_t(it.name.size()));
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, opt.diskStart);
        put16(cd, 0);
        put32(cd, 0);
        put32(cd, it.overlapPrevious ? prevOffset : offset);
        cd += it.name;
        prevOffset = offset;
    }
    const uint32_t cdOffset = uint32_t(out.size());
    out += cd;
    put32(out, 0x06054b50u);
    put16(out, 0);
    put16(out, 0);
    put16(out, uint16_t(items.size()));
    put16(out, uint16_t(items.size()));
    put32(out, uint32_t(cd.size()));
    put32(out, cdOffset);
    put16(out, opt.commentLen);
    out += std::string(opt.commentLen, 'c');
    out += opt.trailingBytes;
    return out;
}

// The stand-in for zlib: reads the stored block of makeZip() (the viewer's own inflater is zlib's).
static bool fakeInflate(const ZipRead& in, uint64_t compSize, uint64_t rawSize, const ZipSink& out, std::string& err)
{
    std::string all(size_t(compSize), '\0');
    size_t got = 0;
    while (got < all.size())
    {
        const size_t n = in(reinterpret_cast<uint8_t*>(&all[got]), all.size() - got);
        if (n == 0)
        {
            break;
        }
        got += n;
    }
    if (got != all.size() || all.size() < 5 || all[0] != 1)
    {
        err = "bad block";
        return false;
    }
    const size_t len = uint8_t(all[1]) | (uint8_t(all[2]) << 8);
    if (all.size() != 5 + len || len != rawSize)
    {
        err = "bad length";
        return false;
    }
    return out(reinterpret_cast<const uint8_t*>(all.data() + 5), len);
}

struct Result
{
    bool ok = false;
    std::string err;
    std::set<std::string> written;   // the files below the folder after the run
};

static fs::path sTemp;

static std::set<std::string> listFiles(const fs::path& root)
{
    std::set<std::string> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    {
        if (it->is_regular_file())
        {
            out.insert(fs::relative(it->path(), root).generic_string());
        }
    }
    return out;
}

// Writes the zip, reads it as the viewer does (directory, list check, unpack into a fresh folder).
static Result run(const std::string& zip, const std::vector<PackFile>& list, const std::atomic<bool>* stop = nullptr)
{
    static int n = 0;
    const fs::path zipPath = sTemp / ("t" + std::to_string(++n) + ".zip");
    const fs::path dest = sTemp / ("out" + std::to_string(n));
    {
        std::FILE* f = std::fopen(zipPath.string().c_str(), "wb");
        std::fwrite(zip.data(), 1, zip.size(), f);
        std::fclose(f);
    }
    fs::create_directories(dest);
    Result r;
    std::FILE* f = std::fopen(zipPath.string().c_str(), "rb");
    std::vector<ZipEntry> entries;
    uint64_t dirOffset = 0;
    if (readZipDirectory(f, zip.size(), entries, dirOffset, r.err)
        && checkEntriesAgainstFiles(entries, list.data(), list.size(), r.err))
    {
        r.ok = extractZip(f, dirOffset, entries, dest, fakeInflate, stop, nullptr, r.err);
    }
    std::fclose(f);
    r.written = listFiles(dest);
    return r;
}

static std::string content(const std::string& name, size_t n)
{
    std::string s;
    for (size_t i = 0; i < n; ++i)
    {
        s += char('a' + (i * 7 + name.size()) % 26);
    }
    return s;
}

static void zips()
{
    const std::vector<PackFile> list = { { "llplugin/a.dll", 100 }, { "llplugin/sub/b.dll", 3000 }, { "llplugin/empty.bin", 0 } };
    auto items = [&] {
        std::vector<Item> v(3);
        v[0].name = "llplugin/a.dll";
        v[0].data = content(v[0].name, 100);
        v[0].method = 8;
        v[1].name = "llplugin/sub/b.dll";
        v[1].data = content(v[1].name, 3000);
        v[2].name = "llplugin/empty.bin";
        return v;
    };

    // the good zip: stored and deflate entries, an empty file, a sub folder; exactly the listed files appear
    {
        const Result r = run(makeZip(items()), list);
        CHECK(r.ok);
        CHECK((r.written == std::set<std::string>{ "llplugin/a.dll", "llplugin/sub/b.dll", "llplugin/empty.bin" }));
        std::FILE* f = std::fopen((sTemp / "out1" / "llplugin" / "sub" / "b.dll").string().c_str(), "rb");
        std::string got(3000, '\0');
        CHECK(f && std::fread(&got[0], 1, 3000, f) == 3000 && got == content("llplugin/sub/b.dll", 3000));
        if (f) std::fclose(f);
    }
    // a folder entry is ignored
    {
        auto v = items();
        Item d;
        d.name = "llplugin/sub/";
        v.insert(v.begin(), d);
        CHECK(run(makeZip(v), list).ok);
    }
    // a file that is not on the list; a file missing; a size that differs; a name twice; a name that differs in case
    {
        auto v = items();
        Item extra;
        extra.name = "llplugin/evil.dll";
        extra.data = "x";
        v.push_back(extra);
        const Result r = run(makeZip(v), list);
        CHECK(!r.ok && r.written.empty());
    }
    {
        auto v = items();
        v.pop_back();
        CHECK(!run(makeZip(v), list).ok);
    }
    {
        auto v = items();
        v[1].data += "x";
        CHECK(!run(makeZip(v), list).ok);
    }
    {
        auto v = items();
        v.push_back(v[0]);
        CHECK(!run(makeZip(v), list).ok);
    }
    {
        auto v = items();
        v[0].name = "llplugin/A.dll";
        v[0].localName = "llplugin/A.dll";
        CHECK(!run(makeZip(v), list).ok);   // not the listed spelling
    }
    // the list itself must not name two files that Windows folds into one (the zip holds both spellings, so that only the
    // check of the list can refuse it)
    {
        std::vector<Item> v(2);
        v[0].name = "llplugin/x.dll";
        v[0].data = "1";
        v[1].name = "llplugin/X.dll";
        v[1].data = "2";
        const std::vector<PackFile> folded = { { "llplugin/x.dll", 1 }, { "llplugin/X.dll", 1 } };
        const Result r = run(makeZip(v), folded);
        CHECK(!r.ok && r.err.find("file list of the viewer") != std::string::npos && r.written.empty());
    }
    // the data of an entry runs into the central directory (its claimed length takes in the directory's first bytes)
    {
        const std::string name = "llplugin/d.dll";
        const std::string data(20, 'D');
        std::string tail;
        put32(tail, 0x02014b50u);
        put16(tail, 20);
        put16(tail, 20);
        const std::string claimed = data + tail;
        std::string zip;
        put32(zip, 0x04034b50u); put16(zip, 20); put16(zip, 0); put16(zip, 0); put32(zip, 0);
        put32(zip, crcOf(claimed)); put32(zip, uint32_t(claimed.size())); put32(zip, uint32_t(claimed.size()));
        put16(zip, uint16_t(name.size())); put16(zip, 0);
        zip += name + data;
        const uint32_t cdOff = uint32_t(zip.size());
        std::string cd;
        put32(cd, 0x02014b50u); put16(cd, 20); put16(cd, 20); put16(cd, 0); put16(cd, 0); put32(cd, 0);
        put32(cd, crcOf(claimed)); put32(cd, uint32_t(claimed.size())); put32(cd, uint32_t(claimed.size()));
        put16(cd, uint16_t(name.size())); put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0); put32(cd, 0); put32(cd, 0);
        cd += name;
        zip += cd;
        put32(zip, 0x06054b50u); put16(zip, 0); put16(zip, 0); put16(zip, 1); put16(zip, 1);
        put32(zip, uint32_t(cd.size())); put32(zip, cdOff); put16(zip, 0);
        const Result r = run(zip, { { name.c_str(), claimed.size() } });
        CHECK(!r.ok && r.err.find("central directory") != std::string::npos);
    }
    // a local header of one entry hidden in the stored data of another (overlap; names differ and match their own headers)
    {
        const std::string nameA = "llplugin/a.dll", nameB = "llplugin/b.dll";
        const std::string dataB(50, 'B');
        auto header = [&](const std::string& n, const std::string& d) {
            std::string h;
            put32(h, 0x04034b50u); put16(h, 20); put16(h, 0); put16(h, 0); put32(h, 0);
            put32(h, crcOf(d)); put32(h, uint32_t(d.size())); put32(h, uint32_t(d.size()));
            put16(h, uint16_t(n.size())); put16(h, 0);
            return h + n;
        };
        const std::string dataA = header(nameB, dataB) + dataB;
        std::string zip = header(nameA, dataA) + dataA;
        const uint32_t offB = uint32_t(30 + nameA.size());
        const uint32_t cdOff = uint32_t(zip.size());
        std::string cd;
        auto central = [&](const std::string& n, const std::string& d, uint32_t off) {
            put32(cd, 0x02014b50u); put16(cd, 20); put16(cd, 20); put16(cd, 0); put16(cd, 0); put32(cd, 0);
            put32(cd, crcOf(d)); put32(cd, uint32_t(d.size())); put32(cd, uint32_t(d.size()));
            put16(cd, uint16_t(n.size())); put16(cd, 0); put16(cd, 0); put16(cd, 0); put16(cd, 0); put32(cd, 0); put32(cd, off);
            cd += n;
        };
        central(nameA, dataA, 0);
        central(nameB, dataB, offB);
        zip += cd;
        put32(zip, 0x06054b50u); put16(zip, 0); put16(zip, 0); put16(zip, 2); put16(zip, 2);
        put32(zip, uint32_t(cd.size())); put32(zip, cdOff); put16(zip, 0);
        const Result r = run(zip, { { nameA.c_str(), dataA.size() }, { nameB.c_str(), dataB.size() } });
        CHECK(!r.ok && r.err.find("local header") != std::string::npos);
    }
    // a central directory that does not end where the end record starts (bytes between them)
    {
        std::string zip = makeZip(items());
        const size_t eocd = zip.size() - 22;
        zip.insert(eocd, "XX");   // two bytes of padding before the end record: the directory no longer ends at it
        CHECK(!run(zip, list).ok);
    }
    // names that climb out, drive letters, streams, absolute, devices: refused before anything is written
    for (const char* bad : { "../evil.dll", "llplugin/../../evil.dll", "/abs.dll", "C:/x.dll", "llplugin/a.dll:ads", "llplugin\\b.dll", "llplugin/nul.txt" })
    {
        auto v = items();
        v[0].name = bad;
        v[0].localName = bad;
        const Result r = run(makeZip(v), list);
        CHECK(!r.ok && r.written.empty());
    }
    // encrypted, an unsupported method, zip64 markers, a disk start
    {
        auto v = items();
        v[0].flags = 1;
        CHECK(!run(makeZip(v), list).ok);
    }
    {
        auto v = items();
        v[1].method = 12;
        CHECK(!run(makeZip(v), list).ok);
    }
    {
        ZipOptions o;
        o.zip64Marker = true;
        CHECK(!run(makeZip(items(), o), list).ok);
    }
    {
        ZipOptions o;
        o.diskStart = 1;
        CHECK(!run(makeZip(items(), o), list).ok);
    }
    // bytes after the end record that the comment length does not account for; a comment that does
    {
        ZipOptions o;
        o.trailingBytes = "garbage";
        CHECK(!run(makeZip(items(), o), list).ok);
        ZipOptions c;
        c.commentLen = 10;
        CHECK(run(makeZip(items(), c), list).ok);
    }
    // a wrong CRC, a local name that is not the central one, a local header that overlaps the previous entry, a data run
    // that is longer than the stated raw length
    {
        auto v = items();
        v[1].crcDelta = 1;
        const Result r = run(makeZip(v), list);
        CHECK(!r.ok);
    }
    {
        auto v = items();
        v[1].localName = "llplugin/sub/c.dll";
        CHECK(!run(makeZip(v), list).ok);
    }
    {
        auto v = items();
        v[1].overlapPrevious = true;
        CHECK(!run(makeZip(v), list).ok);
    }
    {
        // the central directory claims 4 bytes more than the entry holds: the length and the list differ
        auto v = items();
        v[0].declaredRawDelta = 4;
        CHECK(!run(makeZip(v), list).ok);
    }
    // not a zip at all, empty, too short
    CHECK(!run(std::string(100, 'x'), list).ok);
    CHECK(!run(std::string(), list).ok);
    // a cancel between two files
    {
        std::atomic<bool> stop{ true };
        const Result r = run(makeZip(items()), list, &stop);
        CHECK(!r.ok && r.err == "cancelled");
    }
}


// ---- the UI's decisions (mediapackplan.h): every row of the tables at the top of mediapackui.cpp ----
static void uiPlan()
{
    using namespace plus::mediapack;
    using namespace plus::mediapack::ui::plan;
    Facts f;
    f.pack[0].wanted = f.pack[1].wanted = true;
    f.pack[0].state = f.pack[1].state = State::NotInstalled;
    // nothing to say before the world is up, and nothing at all when consent does not ask
    CHECK(chooseChip(f).mode == Mode::Hidden);
    f.worldUp = true;
    CHECK(chooseChip(f).mode == Mode::Hidden);
    f.offerAsk = true;
    CHECK(chooseChip(f).mode == Mode::Offer);
    f.reminderDone = true;
    CHECK(chooseChip(f).mode == Mode::Hidden);
    f.pack[1].needed = true;
    CHECK(chooseChip(f).mode == Mode::Need && chooseChip(f).kind == int(Kind::Stream));
    f.consentNever = true;
    CHECK(chooseChip(f).mode == Mode::Hidden);
    f.consentNever = false;
    f.needDone = true;
    CHECK(chooseChip(f).mode == Mode::Hidden);
    f.needDone = false;
    f.pack[1].state = State::Ready;
    CHECK(chooseChip(f).mode == Mode::Hidden);
    f.pack[1].state = State::NotInstalled;
    f.pack[1].wanted = false;
    CHECK(chooseChip(f).mode == Mode::Hidden);
    f.pack[1].wanted = true;
    // a pack going wins over everything; a busy one wins over one only waiting
    f.pack[0].state = State::Queued;
    f.pack[1].state = State::Downloading;
    CHECK(chooseChip(f).mode == Mode::Progress && chooseChip(f).kind == 1);
    f.pack[1].state = State::Queued;
    CHECK(chooseChip(f).mode == Mode::Progress && chooseChip(f).kind == 0);
    f.pack[0].state = State::Removing;
    CHECK(chooseChip(f).mode == Mode::Progress && chooseChip(f).kind == 0);
    // a failure comes before the reminders, and x hides it
    f.pack[0].state = State::Failed;
    f.pack[1].state = State::NotInstalled;
    f.reminderDone = false;
    CHECK(chooseChip(f).mode == Mode::Problem && chooseChip(f).kind == 0);
    f.pack[0].state = State::Corrupt;
    CHECK(chooseChip(f).mode == Mode::Problem);
    f.pack[0].dismissed = true;
    CHECK(chooseChip(f).mode == Mode::Offer);
    f.pack[0].dismissed = false;
    // a pack that is not wanted (shipped, or not published) is never the chip's business
    f.pack[0].wanted = false;
    CHECK(chooseChip(f).mode != Mode::Problem);
    // the world not up yet: nothing is offered even when consent asks
    {
        Facts g;
        g.pack[0].wanted = g.pack[1].wanted = true;
        g.pack[0].state = g.pack[1].state = State::NotInstalled;
        g.worldUp = false;
        g.offerAsk = true;
        CHECK(chooseChip(g).mode == Mode::Hidden);
        // one pack Corrupt with x pressed, the other Ready: the dismissed failure does not hide the offer for the Corrupt one
        g.worldUp = true;
        g.pack[0].state = State::Corrupt;
        g.pack[0].dismissed = true;
        g.pack[1].state = State::Ready;
        CHECK(chooseChip(g).mode == Mode::Offer);
    }
    // the band
    CHECK(bandWanted(true, false, true));
    CHECK(!bandWanted(false, false, true));
    CHECK(!bandWanted(true, true, true));
    CHECK(!bandWanted(true, false, false));
    // getting without asking: only when consent was that at the start
    CHECK(autoWanted(true, true, false, true));
    CHECK(!autoWanted(false, true, false, true));
    CHECK(!autoWanted(true, false, false, true));
    CHECK(!autoWanted(true, true, true, true));
    CHECK(!autoWanted(true, true, false, false));
}

int main()
{
    sTemp = fs::temp_directory_path() / "mediapack_test_out";
    std::error_code ec;
    fs::remove_all(sTemp, ec);
    fs::create_directories(sTemp);
    paths();
    ids();
    packOk();
    stateTable();
    cleaning();
    zips();
    uiPlan();
    fs::remove_all(sTemp, ec);
    if (sFailed)
    {
        printf("%d check(s) FAILED\n", sFailed);
        return 1;
    }
    printf("mediapack_test: all checks passed\n");
    return 0;
}
