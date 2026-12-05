/**
 * @file mediapack.cpp
 * @brief Media pack (plus/mediapack, research/415): the state of the two packs, their download, check and unpack, their
 *        removal, and the plugin folder the media code starts its plugins from.
 *
 * One manager, main thread. The work that takes time runs elsewhere: curl (plus/subtitle's ModelDownload, which also checks
 * the size and SHA-256), and one worker thread per pack for the hash of a zip the user picked and for the unpack. The
 * worker never touches the state; it sets a phase that the idle callback reads (every 0.25 s while something is in
 * progress, and a comparison of a few flags otherwise). Removing a pack is slow too (the plugin processes need frames to
 * shut down), so it is a state of its own, driven by the idle callback.
 *
 * Where things are (research/415 4.1), below %LOCALAPPDATA%\CharisViewer\media-pack\ (outside the install folder, which
 * an update replaces). <id> is "<kind>-abi<N>-<first 8 digits of the zip's SHA-256>":
 *   <id>\                 a finished pack (pack.ok is the last file written into it and the first one removed)
 *   <id>.zip(.part)       the zip while it is downloaded and checked
 *   .tmp-<id>~<n>\        the unpack, named <id>\ when it is complete
 *   .old-<id>~<n>\        the folder it replaced, or a removed pack, until it is deleted
 *   .lock-<id>            held (opened without sharing, deleted when closed) while a Charis installs or removes the pack
 * The leftovers and the packs of an older abi (once the new one is Ready) are cleaned by whoever can take the lock of their
 * id; a pack of the same abi made again (another hash) is not removed on its own, only by [remove] of that kind.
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

#include "mediapack.h"
#include "packzip.h"
#include "plus.h"
#include "plus/independence/independence.h"
#include "plus/subtitle/subtitledownload.h"
#include "plus/subtitle/subtitlehash.h"

#include "llapp.h"
#include "llaudioengine.h"
#include "llcallbacklist.h"
#include "llevents.h"
#include "llfile.h"
#include "llframetimer.h"
#include "llmimetypes.h"
#include "llstartup.h"
#include "llthread.h"
#include "llviewercontrol.h"
#include "llviewermedia.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#ifdef LL_USESYSTEMLIBS
# include <zlib.h>
#else
# include "zlib-ng/zlib.h"
#endif

#if LL_WINDOWS
#include "llwin32headers.h"
#include <share.h>
#endif

namespace plus
{
    namespace mediapack
    {
        namespace
        {
            namespace fs = std::filesystem;
            using plus::subtitle::ModelDownload;
            using plus::subtitle::ModelSource;

            constexpr int MAX_TRIES_AFTER_FAILURE = 5;        // a Failed install is started again this often in a session
            constexpr int MAX_TRIES_AFTER_CORRUPT = 3;        // ... and a Corrupt one this often
            constexpr double POLL_SECONDS = 0.25;             // the idle callback looks at a running install this often
            constexpr double WAIT_OTHER_SECONDS = 2.0;        // ... and at another Charis' install this often
            constexpr double REMOVE_SECONDS = 20.0;           // how long a removal waits for the plugins to let go of the files
            constexpr uint64_t PACK_OK_MAX_BYTES = 2u << 20;  // pack.ok is a few tens of KB

            enum Phase { PHASE_IDLE = 0, PHASE_VERIFYING = 1, PHASE_EXTRACTING = 2, PHASE_OK = 3, PHASE_FAILED = 4 };

            struct Slot
            {
                Kind kind = Kind::Browser;
                std::string id;              // packId(spec): set once, the manager's constructor
                State state = State::NotInstalled;
                bool checked = false;
                bool lightChecked = false;
                bool needed = false;
                bool needLogged = false;
                bool rechecked = false;      // pack.ok was looked at again when a plugin was wanted and the pack was not there
                bool olderPack = false;
                bool releasePending = false; // the plugins of this kind are to be stopped (done from the idle callback, never inside a media event)
                bool retryPending = false;   // media that failed for want of this pack is to be tried again (the idle callback)
                int shipped = -1;            // the shipped llplugin/ has this kind's DLL: -1 not looked yet
                int tries = 0;               // installs started after a Failed or Corrupt state
                std::string failure;
                FailureKind failureKind = FailureKind::None;
                bool fromFile = false;       // the install in progress (or queued) is from a zip the user picked
                std::string sourceFile;
                std::string rootUtf8;        // the media-pack folder, taken on the main thread for the worker
                void* lock = nullptr;        // HANDLE of the pack's lock file while this process installs or removes it
                double removeStart = 0.0;

                std::thread worker;
                std::atomic<bool> stop{ false };
                std::atomic<int> phase{ PHASE_IDLE };
                std::atomic<uint64_t> doneBytes{ 0 };
                std::atomic<uint64_t> totalBytes{ 0 };
                std::mutex mutex;            // guards workerError, workerKind and replaced
                std::string workerError;
                std::filesystem::path replaced;   // the folder the unpack put aside (under the mutex): the main thread deletes it
                FailureKind workerKind = FailureKind::Other;
                double nextPoll = 0.0;
            };

            struct Manager
            {
                Slot slots[KIND_COUNT];
                ModelDownload download;                 // one curl at a time, for whichever pack is Downloading
                int downloadOwner = -1;
                bool cleanupDue = true;                 // the leftovers and stale packs are to be cleaned (after the login screen is up)
                bool notifyPending = false;             // a change made inside the media code's own loops: told from the idle callback
                bool declinedThisRun = false;
                std::vector<std::pair<int, std::function<void()>>> listeners;
                int nextListenerId = 1;
                // folders put aside (".old-...", ".tmp-...") are deleted here, on a thread of their own: a pack is hundreds of files
                std::mutex deleteMutex;
                std::vector<std::filesystem::path> toDelete;
                std::thread deleter;
                bool deleterRunning = false;
                std::atomic<bool> deleterStop{ false };
                Manager()
                {
                    for (int i = 0; i < KIND_COUNT; ++i)
                    {
                        slots[i].kind = Kind(i);
                        slots[i].id = packId(specOf(Kind(i)));
                    }
                }
            };

            // Never destroyed (the workers and curl must not meet a destroyed manager at the end of the process); the viewer
            // quitting cancels everything.
            Manager& mgr()
            {
                static Manager* const sManager = new Manager;
                return *sManager;
            }

            Slot& slotOf(Kind kind)
            {
                return mgr().slots[int(kind)];
            }

            // Why an install or a removal is not taken in this state (the "why" of install(), installFromFile(), remove()).
            const char* whyNot(State state)
            {
                switch (state)
                {
                case State::Ready: return "the pack is installed";
                case State::Corrupt:
                case State::Failed: return "too many tries in this session";
                case State::Queued: return "the pack is queued behind another";
                case State::WaitingOther: return "another Charis is installing this pack";
                case State::Removing: return "the pack is being removed";
                case State::NotInstalled: return "there is nothing to remove";
                case State::Unavailable: return "this media pack has not been published yet";
                default: return "the pack is being installed";
                }
            }

            // ---------------------------------------------------------------- places
            std::string rootDir()
            {
                const std::string& base = gDirUtilp ? gDirUtilp->getOSCacheDir() : std::string();
                if (base.empty())
                {
                    return std::string();
                }
                return gDirUtilp->add(base, plus::independence::APP_DIR_NAME, "media-pack");
            }

            fs::path rootPath()
            {
                return plus::subtitle::pathOf(rootDir());
            }

            fs::path packPath(const Slot& s)
            {
                return rootPath() / s.id;
            }

            // The file name as plain ASCII, whatever the system's code page: a name with other characters is no name of ours
            // ('?' stands for them) and no conversion can throw.
            std::string asciiName(const fs::path& path)
            {
                std::string out;
                for (const auto c : path.filename().native())
                {
                    out += (c > 0 && c < 128) ? char(c) : '?';
                }
                return out;
            }

            std::string officialPluginDir()
            {
                return gDirUtilp->getLLPluginDir();
            }

            // A name for a folder made now: unique in this process and among processes.
            std::string uniqueSuffix()
            {
                static std::atomic<uint32_t> sCounter{ 0 };
                const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
                char buf[48];
                snprintf(buf, sizeof(buf), "%x-%x", uint32_t(ticks) ^ (uint32_t(ticks >> 32) * 2654435761u), sCounter.fetch_add(1));
                return buf;
            }

            // ---------------------------------------------------------------- listeners
            void notify()
            {
                const auto copy = mgr().listeners;   // a copy: a listener may add or remove listeners
                for (const auto& l : copy)
                {
                    if (l.second)
                    {
                        l.second();
                    }
                }
            }

            // A change made while the media code walks its own list of media (a plugin was wanted, a plugin failed to start)
            // is not told at once (a listener may destroy a window, which destroys media): the idle callback tells it.
            void setState(Slot& s, State next, bool defer = false)
            {
                if (s.state == next)
                {
                    return;
                }
                LL_INFOS("MediaPack") << s.id << ": " << int(s.state) << " -> " << int(next) << LL_ENDL;
                s.state = next;
                if (defer)
                {
                    mgr().notifyPending = true;
                }
                else
                {
                    notify();
                }
            }

            // The Event of the table, applied. False when the state does not take it.
            bool apply(Slot& s, Event event, const Context& ctx = Context(), bool defer = false)
            {
                const Next n = nextState(s.state, event, ctx);
                if (!n.valid)
                {
                    return false;
                }
                setState(s, n.state, defer);
                return true;
            }

            // ---------------------------------------------------------------- the lock between Charis
            // A file in the media-pack folder, opened without sharing and deleted when its handle is closed (by us, or by
            // Windows when the process ends): the one that has it open is the one that installs or removes the pack.
            enum class LockResult { Acquired, Busy, Error };

            LockResult tryLock(const std::string& id, void*& handle)
            {
                handle = nullptr;
#if LL_WINDOWS
                std::error_code ec;
                fs::create_directories(rootPath(), ec);
                const fs::path path = rootPath() / (".lock-" + id);
                HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                                       FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
                if (h == INVALID_HANDLE_VALUE)
                {
                    const DWORD error = GetLastError();
                    // the file is open elsewhere (or a deletion by its holder is pending)
                    return (error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED || error == ERROR_LOCK_VIOLATION)
                               ? LockResult::Busy : LockResult::Error;
                }
                handle = h;
                return LockResult::Acquired;
#else
                (void)id;
                return LockResult::Error;
#endif
            }

            void unlock(void*& handle)
            {
#if LL_WINDOWS
                if (handle)
                {
                    CloseHandle(static_cast<HANDLE>(handle));
                }
#endif
                handle = nullptr;
            }

            // ---------------------------------------------------------------- files
            std::string readSmallFile(const fs::path& path, uint64_t maxBytes)
            {
                std::error_code ec;
                const uint64_t size = fs::file_size(path, ec);
                if (ec || size == 0 || size > maxBytes)
                {
                    return std::string();
                }
                std::FILE* f = plus::subtitle::openFile(path, false);
                if (!f)
                {
                    return std::string();
                }
                std::string text(size_t(size), '\0');
                const size_t got = std::fread(&text[0], 1, text.size(), f);
                std::fclose(f);
                if (got != text.size())
                {
                    return std::string();
                }
                return text;
            }

            // pack.ok of the folder says exactly this table row.
            bool packOkIsCurrent(const Slot& s)
            {
                PackOk ok;
                return parsePackOk(readSmallFile(packPath(s) / "pack.ok", PACK_OK_MAX_BYTES), ok) && packOkMatches(ok, specOf(s.kind));
            }

            // Every file of the pack is there with its size (a few hundred stats; pluginDirFor() does it once per session, the
            // install and removal paths when they must know).
            bool lightCheck(const Slot& s)
            {
                const PackSpec& spec = specOf(s.kind);
                const fs::path root = packPath(s);
                for (size_t i = 0; i < spec.fileCount; ++i)
                {
                    std::error_code ec;
                    if (fs::file_size(root / plus::subtitle::pathOf(spec.files[i].path), ec) != spec.files[i].size || ec)
                    {
                        return false;
                    }
                }
                return true;
            }

            // The pack is there: pack.ok names this table row and every file is present (a Corrupt pack still has its pack.ok).
            bool isInstalled(const Slot& s)
            {
                return packOkIsCurrent(s) && lightCheck(s);
            }

            // Puts a pack folder out of use and out of the way: pack.ok goes first (a folder without it is no pack, for any
            // Charis), then the folder is renamed (which fails while a plugin process still has a file of it open). True when
            // the folder is gone from its place; aside is where it went (empty when there was no folder). False when the
            // rename failed: the folder is still there, without pack.ok (with it when keepPackOk). Deleting what was put aside
            // is the main thread's (deleteLater()); the worker hands the folder it put aside to the main thread (Slot::replaced).
            // keepPackOk: a pack of another hash is put aside as it is: the name ".old-" is no pack for any Charis, and one that
            // is in use (the rename fails) stays a working pack.
            bool putAside(const fs::path& folder, const std::string& id, fs::path& aside, bool keepPackOk = false)
            {
                aside.clear();
                std::error_code ec;
                const fs::file_type type = fs::symlink_status(folder, ec).type();
                if (type == fs::file_type::not_found)
                {
                    return true;
                }
                if (!keepPackOk && type == fs::file_type::directory)   // a link or junction in its place is renamed away as it is
                {
                    fs::remove(folder / "pack.ok", ec);
                }
                const fs::path target = folder.parent_path() / (".old-" + id + "~" + uniqueSuffix());
                fs::rename(folder, target, ec);
                if (ec)
                {
                    return false;
                }
                aside = target;
                return true;
            }

            // Deletes a folder file by file, looking at the stop flag between two files (the quitting viewer does not wait for
            // hundreds of files; what is left is cleaned at the next start). A symbolic link or junction is removed, not entered.
            void deleteTree(const fs::path& path, const std::atomic<bool>& stop)
            {
                std::error_code ec;
                // symlink_status does not follow links: MSVC's is_symlink() is false for a junction, and is_directory() follows it
                if (fs::symlink_status(path, ec).type() != fs::file_type::directory)
                {
                    fs::remove(path, ec);   // a file, a symbolic link or a junction: the link itself goes, never what it points to
                    return;
                }
                std::vector<fs::path> files, dirs;
                for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec))
                {
                    std::error_code e;
                    if (it->symlink_status(e).type() == fs::file_type::directory)
                    {
                        dirs.push_back(it->path());
                    }
                    else
                    {
                        files.push_back(it->path());
                    }
                }
                for (const fs::path& f : files)
                {
                    if (stop.load())
                    {
                        return;
                    }
                    std::error_code e;
                    fs::remove(f, e);
                }
                for (auto it = dirs.rbegin(); it != dirs.rend(); ++it)   // the folders come parent first: the deepest go first
                {
                    std::error_code e;
                    fs::remove(*it, e);
                }
                fs::remove(path, ec);
            }

            void deleterMain()
            {
#if LL_WINDOWS
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
                Manager& m = mgr();
                for (;;)
                {
                    fs::path path;
                    {
                        std::lock_guard<std::mutex> lk(m.deleteMutex);
                        if (m.toDelete.empty() || m.deleterStop.load())
                        {
                            m.deleterRunning = false;
                            return;
                        }
                        path = m.toDelete.back();
                        m.toDelete.pop_back();
                    }
                    try
                    {
                        deleteTree(path, m.deleterStop);   // what stays is cleaned at the next start
                    }
                    catch (...)
                    {
                    }
                }
            }

            // Main thread: deleting a pack's folder takes a while (hundreds of files), so it is done on a thread.
            void deleteLater(const std::vector<fs::path>& paths)
            {
                Manager& m = mgr();
                std::lock_guard<std::mutex> lk(m.deleteMutex);
                m.toDelete.insert(m.toDelete.end(), paths.begin(), paths.end());
                if (!m.deleterRunning && !m.toDelete.empty() && !m.deleterStop.load())
                {
                    if (m.deleter.joinable())
                    {
                        m.deleter.join();   // the previous run has ended (it cleared the flag as its last act under the lock)
                    }
                    m.deleterRunning = true;   // before the thread exists: its last act under the lock clears it
                    try
                    {
                        m.deleter = std::thread(deleterMain);
                    }
                    catch (...)
                    {
                        m.deleterRunning = false;   // no thread: what is queued is cleaned at the next start
                    }
                }
            }

            // ---------------------------------------------------------------- checking at start
            // The folders of other packs of this kind: another abi, or the same abi made again (another hash).
            bool stalePackPresent(Kind kind)
            {
                std::error_code ec;
                std::string id;
                for (fs::directory_iterator it(rootPath(), ec), end; !ec && it != end; it.increment(ec))
                {
                    if (entryForm(asciiName(it->path()), id) == EntryForm::Pack)
                    {
                        const IdRole role = roleOfId(id, specOf(kind));
                        if (role == IdRole::Stale || role == IdRole::OtherHash)
                        {
                            return true;
                        }
                    }
                }
                return false;
            }

            void ensureChecked(Slot& s)
            {
                if (s.checked)
                {
                    return;
                }
                s.checked = true;
                const PackSpec& spec = specOf(s.kind);
                if (!published(spec))
                {
                    s.state = State::Unavailable;
                    return;
                }
                // The local look at start (research/415 6.2): one small file, no network. A pack.ok that does not name this
                // table row is a pack of another build: not ours to run.
                const bool haveRoot = !rootDir().empty();
                s.state = (haveRoot && packOkIsCurrent(s)) ? State::Ready : State::NotInstalled;
                s.olderPack = s.state != State::Ready && haveRoot && stalePackPresent(s.kind);   // false once the pack is there
                LL_INFOS("MediaPack") << s.id << ": " << (s.state == State::Ready ? "installed" : "not installed") << LL_ENDL;
            }

            bool shippedHas(Slot& s)
            {
                if (s.shipped < 0)
                {
                    const std::string base = s.kind == Kind::Browser ? "media_plugin_cef" : "media_plugin_libvlc";
                    s.shipped = LLFile::isfile(gDirUtilp->getLLPluginFilename(base)) ? 1 : 0;
                }
                return s.shipped == 1;
            }

            // ---------------------------------------------------------------- the media code's side
            // The media that runs this kind's plugin is stopped (the plugin process lets go of the files once it has shut
            // down, which takes a few frames); the music of a parcel is held by the streaming audio, not by a media impl.
            void releasePluginFiles(Kind kind)
            {
                if (LLViewerMedia::instanceExists())
                {
                    const LLViewerMedia::impl_list list = LLViewerMedia::getInstance()->getPriorityList();   // a copy: stopping a media may change the list
                    for (LLViewerMediaImpl* impl : list)
                    {
                        Kind k;
                        if (impl && impl->hasMedia() && kindOfPlugin(LLMIMETypes::implType(impl->getMimeType()), k) && k == kind)
                        {
                            // the plugin is stopped but the impl keeps its URL and MIME type (unload() would clear them); it is
                            // marked failed so that the media code does not start it again, and retryFailedMedia() lets it
                            // try again when the pack is there
                            impl->destroyMediaSource();
                            impl->setMediaFailed(true);
                        }
                    }
                }
                if (kind == Kind::Stream && gAudiop)
                {
                    gAudiop->stopInternetStream();
                }
            }

            // The plugins of this kind are to be stopped: done from the idle callback, so that [remove] and [re-get] are safe to
            // call from inside a media event (a link in the browser's own page) and the plugin is never torn down under its caller.
            void requestRelease(Slot& s)
            {
                s.releasePending = true;
            }

            // Media that failed to start for want of the pack (the official code does not try a failed impl again) is let
            // try again.
            void retryFailedMedia(Kind kind)
            {
                if (!LLViewerMedia::instanceExists())
                {
                    return;
                }
                const LLViewerMedia::impl_list list = LLViewerMedia::getInstance()->getPriorityList();
                for (LLViewerMediaImpl* impl : list)
                {
                    Kind k;
                    if (impl && impl->isMediaFailed() && kindOfPlugin(LLMIMETypes::implType(impl->getMimeType()), k) && k == kind)
                    {
                        impl->setMediaFailed(false);
                    }
                }
            }

            // ---------------------------------------------------------------- the worker
            // Inflates a raw deflate stream (zip method 8) to exactly rawSize bytes.
            bool zlibInflate(const ZipRead& in, uint64_t compSize, uint64_t rawSize, const ZipSink& out, std::string& err)
            {
                (void)compSize;
                z_stream zs = {};
                if (inflateInit2(&zs, -15) != Z_OK)
                {
                    err = "inflate cannot start";
                    return false;
                }
                std::vector<uint8_t> inBuf(1 << 16), outBuf(1 << 18);
                uint64_t produced = 0;
                int rc = Z_OK;
                bool ok = true;
                while (ok && rc != Z_STREAM_END)
                {
                    if (zs.avail_in == 0)
                    {
                        const size_t n = in(inBuf.data(), inBuf.size());
                        if (n == 0)
                        {
                            err = "the compressed data ends early";
                            ok = false;
                            break;
                        }
                        zs.next_in = inBuf.data();
                        zs.avail_in = uInt(n);
                    }
                    zs.next_out = outBuf.data();
                    zs.avail_out = uInt(outBuf.size());
                    rc = inflate(&zs, Z_NO_FLUSH);
                    if (rc != Z_OK && rc != Z_STREAM_END)
                    {
                        err = "the compressed data is damaged";
                        ok = false;
                        break;
                    }
                    const size_t have = outBuf.size() - zs.avail_out;
                    produced += have;
                    if (have && !out(outBuf.data(), have))
                    {
                        ok = false;
                        break;
                    }
                }
                inflateEnd(&zs);
                if (ok && produced != rawSize)
                {
                    err = "the unpacked length is not the stated one";
                    ok = false;
                }
                return ok;
            }

            void workerFail(Slot& s, FailureKind kind, const std::string& why)
            {
                {
                    std::lock_guard<std::mutex> lk(s.mutex);
                    s.workerError = why;
                    s.workerKind = kind;
                }
                s.phase = PHASE_FAILED;
            }

            // Copies the zip the user picked into the pack folder while hashing it, and names the copy <id>.zip when it is the
            // zip of the table.
            bool stageFile(Slot& s, const std::string& source, const fs::path& zipPath)
            {
                const PackSpec& spec = specOf(s.kind);
                std::error_code ec;
                const uint64_t size = fs::file_size(plus::subtitle::pathOf(source), ec);
                if (ec || size != spec.size)
                {
                    workerFail(s, FailureKind::Size, "the file is not the size of the media pack");
                    return false;
                }
                std::FILE* in = plus::subtitle::openFile(plus::subtitle::pathOf(source), false);
                if (!in)
                {
                    workerFail(s, FailureKind::Disk, "cannot read the file");
                    return false;
                }
                fs::path part = zipPath;
                part += ".part";
                std::FILE* out = plus::subtitle::openFile(part, true);
                if (!out)
                {
                    std::fclose(in);
                    workerFail(s, FailureKind::Disk, "cannot write the copy");
                    return false;
                }
                plus::subtitle::Sha256 hash;
                std::vector<unsigned char> buf(1 << 20);
                uint64_t copied = 0;
                bool ok = true;
                s.totalBytes = spec.size;
                s.doneBytes = 0;
                while (ok)
                {
                    if (s.stop.load())
                    {
                        ok = false;
                        break;
                    }
                    const size_t got = std::fread(buf.data(), 1, buf.size(), in);
                    if (got == 0)
                    {
                        break;
                    }
                    copied += got;
                    if (copied > spec.size || std::fwrite(buf.data(), 1, got, out) != got)
                    {
                        ok = false;
                        break;
                    }
                    hash.add(buf.data(), got);
                    s.doneBytes = copied;
                }
                const bool readError = std::ferror(in) != 0;
                std::fclose(in);
                const bool closed = std::fclose(out) == 0;
                const bool cancelled = s.stop.load();
                if (cancelled || !ok || !closed || readError || copied != spec.size)
                {
                    fs::remove(part, ec);
                    if (!cancelled)
                    {
                        workerFail(s, copied > spec.size ? FailureKind::Size : FailureKind::Disk, "cannot copy the file (or it is not the size of the media pack)");
                    }
                    return false;
                }
                if (hash.hex() != spec.sha256)
                {
                    fs::remove(part, ec);
                    workerFail(s, FailureKind::Hash, "the file is not the media pack this viewer wants (SHA-256)");
                    return false;
                }
                fs::rename(part, zipPath, ec);
                if (ec)
                {
                    fs::remove(part, ec);
                    workerFail(s, FailureKind::Disk, "cannot name the copy");
                    return false;
                }
                return true;
            }

            // The zip, opened so that nobody can write to it while it is open (Windows).
            std::FILE* openZipLocked(const fs::path& path)
            {
#if LL_WINDOWS
                return _wfsopen(path.c_str(), L"rb", _SH_DENYWR);
#else
                return plus::subtitle::openFile(path, false);
#endif
            }

            // The SHA-256 of the open zip (read from its start; the file is left at its start). Empty when it cannot be read or
            // the work is cancelled.
            std::string hashOpenFile(std::FILE* f, const std::atomic<bool>& stop)
            {
                if (!zipdetail::seek(f, 0))
                {
                    return std::string();
                }
                plus::subtitle::Sha256 hash;
                std::vector<unsigned char> buf(1 << 20);
                for (;;)
                {
                    if (stop.load())
                    {
                        return std::string();
                    }
                    const size_t got = std::fread(buf.data(), 1, buf.size(), f);
                    if (got == 0)
                    {
                        break;
                    }
                    hash.add(buf.data(), got);
                }
                if (std::ferror(f) || !zipdetail::seek(f, 0))
                {
                    return std::string();
                }
                return hash.hex();
            }

            // Unpacks the verified zip into .tmp-<id>~<n>, writes pack.ok as the last file, and names the folder <id> (a folder
            // of that name is put aside first, and deleted when the new one is in place). The zip is opened without sharing and
            // hashed once more through the handle that is then read, so what was hashed is what is unpacked.
            bool unpack(Slot& s, const fs::path& root, const fs::path& zipPath)
            {
                const PackSpec& spec = specOf(s.kind);
                std::error_code ec;
                const fs::path tmp = root / (".tmp-" + s.id + "~" + uniqueSuffix());
                auto fail = [&](FailureKind kind, const std::string& why) {
                    std::error_code removeError;
                    fs::remove_all(tmp, removeError);
                    workerFail(s, kind, why);
                    return false;
                };
                std::FILE* f = openZipLocked(zipPath);
                if (!f)
                {
                    return fail(FailureKind::Disk, "cannot open the zip");
                }
                struct Closer { std::FILE* f; ~Closer() { std::fclose(f); } } closer{ f };
                const uint64_t zipSize = fs::file_size(zipPath, ec);
                if (ec || zipSize != spec.size)
                {
                    return fail(FailureKind::Size, "the zip is not the size of the media pack");
                }
                const std::string hash = hashOpenFile(f, s.stop);
                if (s.stop.load())
                {
                    return fail(FailureKind::Other, "cancelled");
                }
                if (hash != spec.sha256)
                {
                    return fail(FailureKind::Hash, "the zip is not the media pack this viewer wants (SHA-256)");
                }
                std::vector<ZipEntry> entries;
                uint64_t dirOffset = 0;
                std::string err;
                if (!readZipDirectory(f, zipSize, entries, dirOffset, err) || !checkEntriesAgainstFiles(entries, spec.files, spec.fileCount, err))
                {
                    return fail(FailureKind::Archive, err);
                }
                uint64_t total = 0;
                for (size_t i = 0; i < spec.fileCount; ++i)
                {
                    total += spec.files[i].size;
                }
                s.totalBytes = total;
                s.doneBytes = 0;
                s.phase = PHASE_EXTRACTING;
                fs::create_directories(tmp, ec);
                if (ec || !fs::is_directory(tmp, ec))
                {
                    return fail(FailureKind::Disk, "cannot make the folder to unpack into");
                }
                if (!extractZip(f, dirOffset, entries, tmp, zlibInflate, &s.stop, &s.doneBytes, err))
                {
                    return fail(s.stop.load() ? FailureKind::Other : FailureKind::Archive, err);
                }
                // the last file written: pack.ok
                {
                    const std::string text = writePackOk(spec);
                    std::FILE* ok = plus::subtitle::openFile(tmp / "pack.ok", true);
                    const bool written = ok && std::fwrite(text.data(), 1, text.size(), ok) == text.size();
                    if (!written || (ok && std::fclose(ok) != 0))
                    {
                        return fail(FailureKind::Disk, "cannot write pack.ok");
                    }
                }
                if (s.stop.load())
                {
                    return fail(FailureKind::Other, "cancelled");   // looked at before the old folder is touched
                }
                const fs::path target = root / s.id;
                fs::path old;
                if (!putAside(target, s.id, old))
                {
                    return fail(FailureKind::Busy, "cannot put the old pack aside (a plugin may still use it)");
                }
                fs::rename(tmp, target, ec);
                if (ec)
                {
                    std::error_code back;
                    if (!old.empty())
                    {
                        fs::rename(old, target, back);   // the old folder (without pack.ok) goes back to its place
                        if (!back)
                        {
                            old.clear();
                        }
                    }
                    if (!old.empty())
                    {
                        std::lock_guard<std::mutex> lk(s.mutex);
                        s.replaced = old;
                    }
                    return fail(FailureKind::Disk, "cannot name the pack folder");
                }
                if (!old.empty())
                {
                    std::lock_guard<std::mutex> lk(s.mutex);
                    s.replaced = old;   // the main thread deletes it (joinWorker)
                }
                return true;   // the zip is deleted by the caller: it is still open here (Windows refuses to delete an open file)
            }

            void workerMain(Slot* s, bool stage)
            {
#if LL_WINDOWS
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);   // the disk is not taken from the viewer
#endif
                try
                {
                    const fs::path root = plus::subtitle::pathOf(s->rootUtf8);
                    const fs::path zipPath = root / (s->id + ".zip");
                    std::error_code ec;
                    if (stage)
                    {
                        s->phase = PHASE_VERIFYING;
                        if (!stageFile(*s, s->sourceFile, zipPath))
                        {
                            return;
                        }
                    }
                    s->phase = PHASE_EXTRACTING;
                    const bool unpacked = unpack(*s, root, zipPath);   // closes the zip before it returns
                    fs::remove(zipPath, ec);   // the zip is not kept, whatever came of it
                    if (!unpacked)
                    {
                        return;
                    }
                    s->phase = PHASE_OK;
                }
                catch (...)
                {
                    workerFail(*s, FailureKind::Other, "an unexpected error while unpacking");
                }
            }

            // Joins the worker and gives what it put aside to the deleter (main thread).
            void joinWorker(Slot& s)
            {
                if (s.worker.joinable())
                {
                    s.worker.join();
                }
                fs::path replaced;
                {
                    std::lock_guard<std::mutex> lk(s.mutex);
                    replaced.swap(s.replaced);
                }
                if (!replaced.empty())
                {
                    deleteLater({ replaced });
                }
            }

            void startWorker(Slot& s, bool stage)
            {
                joinWorker(s);
                s.rootUtf8 = rootDir();
                s.stop = false;
                s.phase = stage ? PHASE_VERIFYING : PHASE_EXTRACTING;
                s.doneBytes = 0;
                s.totalBytes = 0;
                s.worker = std::thread(workerMain, &s, stage);
            }

            // ---------------------------------------------------------------- finishing
            void releaseDownload(const Slot& s)
            {
                if (mgr().downloadOwner == int(s.kind))
                {
                    mgr().downloadOwner = -1;
                }
            }

            // Leaves the busy states for Failed: releases the lock and says what happened.
            void failInstall(Slot& s, FailureKind kind, const std::string& why)
            {
                LL_WARNS("MediaPack") << s.id << ": failed: " << why << LL_ENDL;
                s.failure = why;
                s.failureKind = kind;
                releaseDownload(s);
                unlock(s.lock);
                const Event event = s.state == State::Downloading ? Event::DownloadFailed
                                    : s.state == State::Verifying ? Event::HashBad
                                    : s.state == State::Extracting ? Event::ExtractFailed : Event::LockError;
                apply(s, event);
            }

            // The one way into Ready (we installed the pack, another Charis did, a removal was given up): what said it was
            // missing or failed is let go, the media that failed for want of it is told to try again, and the state follows.
            // The caller has released the lock and has seen every file there (isInstalled, the unpack, or lightCheck).
            // defer: inside the media code's own loop (the listeners are told from the idle callback).
            void becomeReady(Slot& s, Event event, bool defer = false)
            {
                s.failure.clear();
                s.failureKind = FailureKind::None;
                s.olderPack = false;
                s.tries = 0;
                s.needed = false;
                s.needLogged = false;
                s.phase = PHASE_IDLE;
                s.retryPending = true;   // told from the idle callback (media that failed for want of the pack is tried again)
                s.lightChecked = true;
                if (gSavedSettings.getS32("PlusMediaPackDeclineCount") != 0)
                {
                    gSavedSettings.setS32("PlusMediaPackDeclineCount", 0);
                }
                mgr().cleanupDue = true; // older packs and the leftovers go, once the idle callback has a moment
                apply(s, event, Context(), defer);
            }

            void finishOk(Slot& s)
            {
                joinWorker(s);
                releaseDownload(s);
                unlock(s.lock);
                LL_INFOS("MediaPack") << s.id << ": installed" << LL_ENDL;
                becomeReady(s, Event::ExtractOk);
            }

            FailureKind failureKindOf(ModelDownload::FailureKind k)
            {
                switch (k)
                {
                case ModelDownload::FailureKind::Network: return FailureKind::Network;
                case ModelDownload::FailureKind::Size: return FailureKind::Size;
                case ModelDownload::FailureKind::Hash: return FailureKind::Hash;
                case ModelDownload::FailureKind::Disk: return FailureKind::Disk;
                default: return FailureKind::Other;
                }
            }

            bool otherBusy(const Slot& s)
            {
                const Slot& o = mgr().slots[1 - int(s.kind)];
                return isBusy(o.state);
            }

            // The download of a pack in state Downloading begins (curl).
            void startDownload(Slot& s)
            {
                const PackSpec& spec = specOf(s.kind);
                std::error_code ec;
                fs::create_directories(rootPath(), ec);
                ModelSource source;
                source.url = spec.url;
                source.fileName = s.id + ".zip";
                source.size = spec.size;
                source.sha256 = spec.sha256;
                std::string error;
                if (!mgr().download.start(source, rootDir(), error))
                {
                    failInstall(s, FailureKind::Other, error);
                    return;
                }
                mgr().downloadOwner = int(s.kind);
            }

            // The state is already Downloading or Verifying (and the lock held): begin the work of the install.
            void launch(Slot& s)
            {
                std::error_code ec;
                // A folder of this pack is there (a Corrupt or Failed pack is got again): the unpack replaces it, so no plugin
                // may hold a file of it. Only when the install has its turn (the lock is ours): a pack that waits in the queue
                // keeps its media running, and a cancel there changes nothing. The idle callback stops the media.
                if (s.lock && (s.state == State::Downloading || s.state == State::Verifying) && !rootDir().empty()
                    && fs::exists(packPath(s), ec))
                {
                    requestRelease(s);
                }
                if (s.state == State::Downloading)
                {
                    startDownload(s);
                }
                else if (s.state == State::Verifying)
                {
                    fs::create_directories(rootPath(), ec);
                    startWorker(s, true);
                }
            }

            // A pack that was Queued or WaitingOther gets its turn (the lock is taken or found busy).
            void takeTurn(Slot& s, Event event)
            {
                Context ctx;
                ctx.file = s.fromFile;
                void* handle = nullptr;
                const LockResult r = tryLock(s.id, handle);
                ctx.lockFree = (r == LockResult::Acquired);
                if (r == LockResult::Error)
                {
                    failInstall(s, FailureKind::Other, "cannot take the lock of the pack");
                    return;
                }
                if (event == Event::LockAcquired && !ctx.lockFree)
                {
                    return;   // still the other Charis'
                }
                if (ctx.lockFree && isInstalled(s))
                {
                    unlock(handle);   // the other Charis finished in the meantime
                    becomeReady(s, Event::OtherInstalled);
                    return;
                }
                s.lock = handle;
                if (!apply(s, event, ctx))
                {
                    unlock(s.lock);
                    return;
                }
                if (s.state == State::WaitingOther)
                {
                    unlock(s.lock);
                    s.nextPoll = 0.0;
                    return;
                }
                launch(s);
            }

            // ---------------------------------------------------------------- the idle callback
            void pollInstall(Slot& s)
            {
                const bool workerFlow = s.worker.joinable() || s.phase.load() != PHASE_IDLE;
                if (!workerFlow)
                {
                    // curl and its hash
                    ModelDownload& d = mgr().download;
                    if (mgr().downloadOwner != int(s.kind))
                    {
                        return;
                    }
                    switch (d.state())
                    {
                    case ModelDownload::State::Running:
                        notify();   // a step of the progress
                        break;
                    case ModelDownload::State::Verifying:
                        if (s.state == State::Downloading)
                        {
                            apply(s, Event::DownloadFinished);
                        }
                        break;
                    case ModelDownload::State::Done:
                        if (s.state == State::Downloading)
                        {
                            apply(s, Event::DownloadFinished);
                        }
                        if (apply(s, Event::HashOk))
                        {
                            startWorker(s, false);
                        }
                        break;
                    case ModelDownload::State::Failed:
                    {
                        const FailureKind kind = failureKindOf(d.failureKind());
                        if (kind == FailureKind::Hash && s.state == State::Downloading)
                        {
                            apply(s, Event::DownloadFinished);
                        }
                        failInstall(s, kind, d.failure());
                        break;
                    }
                    case ModelDownload::State::Idle:
                        break;   // cancelled: cancel() has handled it
                    }
                    return;
                }
                switch (s.phase.load())
                {
                case PHASE_VERIFYING:
                    notify();
                    break;
                case PHASE_EXTRACTING:
                    if (s.state == State::Verifying)
                    {
                        apply(s, Event::HashOk);
                    }
                    notify();
                    break;
                case PHASE_OK:
                    if (s.state == State::Verifying)
                    {
                        apply(s, Event::HashOk);
                    }
                    finishOk(s);
                    break;
                case PHASE_FAILED:
                {
                    joinWorker(s);
                    std::string why;
                    FailureKind kind;
                    {
                        std::lock_guard<std::mutex> lk(s.mutex);
                        why = s.workerError;
                        kind = s.workerKind;
                    }
                    s.phase = PHASE_IDLE;
                    failInstall(s, kind, why);
                    break;
                }
                default:
                    break;
                }
            }

            // The pack's folder is given up (nothing could be removed in time) but all its files are there: pack.ok is put back,
            // through a temporary file and a rename, so that no half-written pack.ok is ever left (cleanStale looks only at
            // whether it exists). Nothing is left behind when it fails.
            bool restorePackOk(const Slot& s)
            {
                const std::string text = writePackOk(specOf(s.kind));
                const fs::path ok = packPath(s) / "pack.ok";
                const fs::path part = packPath(s) / "pack.ok.tmp";
                std::error_code ec;
                std::FILE* f = plus::subtitle::openFile(part, true);
                bool good = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
                if (f && std::fclose(f) != 0)
                {
                    good = false;
                }
                if (good)
                {
                    fs::rename(part, ok, ec);
                    good = !ec;
                }
                if (!good)
                {
                    fs::remove(part, ec);
                    fs::remove(ok, ec);
                }
                return good;
            }

            // [remove] of a kind takes the packs of the same abi made again (another hash) with it; one that is in use stays
            // (the rename fails) and is not worried about. A pack of an older abi is the cleaner's (once the new one is Ready).
            void removeOtherHashes(Kind kind)
            {
                std::error_code ec;
                std::vector<std::pair<fs::path, std::string>> found;
                for (fs::directory_iterator it(rootPath(), ec), end; !ec && it != end; it.increment(ec))
                {
                    found.emplace_back(it->path(), asciiName(it->path()));
                }
                std::vector<fs::path> doomed;
                for (const auto& entry : found)
                {
                    std::string id;
                    if (entryForm(entry.second, id) != EntryForm::Pack || roleOfId(id, specOf(kind)) != IdRole::OtherHash)
                    {
                        continue;
                    }
                    void* handle = nullptr;
                    if (tryLock(id, handle) != LockResult::Acquired)
                    {
                        continue;
                    }
                    fs::path aside;
                    if (putAside(entry.first, id, aside, true) && !aside.empty())
                    {
                        doomed.push_back(aside);
                    }
                    unlock(handle);
                }
                if (!doomed.empty())
                {
                    deleteLater(doomed);
                }
            }

            // A removal in progress: the folder is put aside as soon as no plugin has a file of it open. After the time is up
            // the removal is given up: when the files are all there the pack is as it was (pack.ok put back, Ready), else
            // Failed (Busy: [remove] again, or the next start cleans it).
            void pollRemoval(Slot& s, F64 now)
            {
                fs::path aside;
                if (putAside(packPath(s), s.id, aside))
                {
                    if (!aside.empty())
                    {
                        deleteLater({ aside });
                    }
                    removeOtherHashes(s.kind);
                    unlock(s.lock);
                    s.lightChecked = false;
                    s.failure.clear();
                    s.failureKind = FailureKind::None;
                    LL_INFOS("MediaPack") << s.id << ": removed" << LL_ENDL;
                    apply(s, Event::RemoveDone);
                }
                else if (now - s.removeStart > REMOVE_SECONDS)
                {
                    const bool restored = lightCheck(s) && restorePackOk(s);
                    unlock(s.lock);
                    if (restored)
                    {
                        LL_WARNS("MediaPack") << s.id << ": still in use after the time was up; it stays installed" << LL_ENDL;
                        becomeReady(s, Event::RemoveRestored);   // the media stopped for the removal tries again (not the parcel music)
                        return;
                    }
                    s.failure = "the pack is in use (close the other Charis, or wait, and try again)";
                    s.failureKind = FailureKind::Busy;
                    LL_WARNS("MediaPack") << s.id << ": " << s.failure << LL_ENDL;
                    apply(s, Event::RemoveFailed);
                }
            }

            // The leftovers of installs and removals, folders without pack.ok, and the packs of an older abi (research/415 4.2),
            // by cleanActionFor(): each one only by whoever can take the lock of its id. A pack of an older abi goes only once
            // the pack this viewer asks for is Ready (a user who has not agreed to the update keeps what works); the same abi
            // made again (another hash) is never removed here. Only for a kind whose row is published and that has no shipped
            // plugin (a development build must not remove the packs of a distributed one). Once after the login screen is up,
            // and again after a pack was installed. Folders are renamed here and deleted on the deleter's thread.
            void cleanStale()
            {
                if (rootDir().empty())
                {
                    return;
                }
                std::error_code ec;
                if (!fs::is_directory(rootPath(), ec))
                {
                    return;
                }
                bool eligible[KIND_COUNT];
                for (int k = 0; k < KIND_COUNT; ++k)
                {
                    Slot& s = mgr().slots[k];
                    ensureChecked(s);
                    eligible[k] = s.state != State::Unavailable && !shippedHas(s);
                }
                std::vector<std::pair<fs::path, std::string>> found;   // path, name
                for (fs::directory_iterator it(rootPath(), ec), end; !ec && it != end; it.increment(ec))
                {
                    found.emplace_back(it->path(), asciiName(it->path()));
                }
                std::vector<fs::path> doomed;
                for (const auto& entry : found)
                {
                    std::string id;
                    const EntryForm form = entryForm(entry.second, id);
                    Kind kind;
                    int abi;
                    std::string hash8;
                    if (form == EntryForm::None || !parsePackId(id, kind, abi, hash8) || !eligible[int(kind)])
                    {
                        continue;
                    }
                    CleanFacts facts;
                    facts.hasPackOk = fs::exists(entry.first / "pack.ok", ec);
                    facts.kindReady = slotOf(kind).state == State::Ready;
                    const CleanAction action = cleanActionFor(form, roleOfId(id, specOf(kind)), facts);
                    if (action == CleanAction::Keep)
                    {
                        continue;
                    }
                    void* handle = nullptr;
                    if (tryLock(id, handle) != LockResult::Acquired)
                    {
                        continue;   // another Charis (or this one) is working on that pack
                    }
                    if (action == CleanAction::PutAside)
                    {
                        fs::path aside;
                        if (putAside(entry.first, id, aside) && !aside.empty())
                        {
                            doomed.push_back(aside);
                        }
                    }
                    else if (form == EntryForm::Tmp || form == EntryForm::Old)
                    {
                        doomed.push_back(entry.first);   // a name made once: nobody else will use it
                    }
                    else
                    {
                        std::error_code removeError;
                        fs::remove(entry.first, removeError);   // a zip or its partial: a file, and the lock is ours
                    }
                    unlock(handle);
                }
                if (!doomed.empty())
                {
                    deleteLater(doomed);
                }
            }

            void idle(void*)
            {
                Manager& m = mgr();
                if (LLApp::isExiting())
                {
                    return;
                }
                if (m.notifyPending)
                {
                    m.notifyPending = false;
                    notify();
                }
                for (Slot& s : m.slots)
                {
                    if (s.releasePending)
                    {
                        s.releasePending = false;
                        releasePluginFiles(s.kind);
                    }
                    if (s.retryPending)
                    {
                        s.retryPending = false;
                        retryFailedMedia(s.kind);
                    }
                }
                if (m.cleanupDue && LLStartUp::getStartupState() >= STATE_LOGIN_SHOW)
                {
                    m.cleanupDue = false;
                    cleanStale();
                }
                bool any = false;
                for (const Slot& s : m.slots)
                {
                    any = any || isChanging(s.state);
                }
                if (!any)
                {
                    return;   // nothing in progress: a few comparisons
                }
                const F64 now = LLFrameTimer::getElapsedSeconds();
                for (Slot& s : m.slots)
                {
                    if (now < s.nextPoll)
                    {
                        continue;
                    }
                    s.nextPoll = now + (s.state == State::WaitingOther ? WAIT_OTHER_SECONDS : POLL_SECONDS);
                    if (s.state == State::WaitingOther)
                    {
                        if (isInstalled(s))
                        {
                            becomeReady(s, Event::OtherInstalled);
                        }
                        else
                        {
                            takeTurn(s, Event::LockAcquired);
                        }
                    }
                    else if (s.state == State::Queued)
                    {
                        if (!otherBusy(s))
                        {
                            takeTurn(s, Event::QueueTurn);
                        }
                    }
                    else if (s.state == State::Removing)
                    {
                        pollRemoval(s, now);
                    }
                    else if (isBusy(s.state))
                    {
                        pollInstall(s);
                    }
                }
            }

            void cancelAll()
            {
                for (int k = 0; k < KIND_COUNT; ++k)
                {
                    cancel(Kind(k));
                    Slot& s = slotOf(Kind(k));
                    if (s.state == State::Removing)
                    {
                        unlock(s.lock);   // the folder without pack.ok is cleaned at the next start
                    }
                }
                Manager& m = mgr();
                m.deleterStop = true;   // what is not deleted yet is cleaned at the next start
                if (m.deleter.joinable())
                {
                    m.deleter.join();
                }
            }

            void init()
            {
                gIdleCallbacks.addFunction(&idle);
                LLEventPumps::instance().obtain("LLApp").listen("PlusMediaPack", [](const LLSD& event)
                {
                    if (event["status"].asString() == "quitting" && on_main_thread())
                    {
                        cancelAll();
                    }
                    return false;
                });
            }

            plus::FeatureRegistration sRegistration({ "mediapack", &init });
        }

        // ================================================================ public
        State state(Kind kind)
        {
            llassert(on_main_thread());
            Slot& s = slotOf(kind);
            ensureChecked(s);
            return s.state;
        }

        double progress(Kind kind)
        {
            llassert(on_main_thread());
            Slot& s = slotOf(kind);
            switch (s.state)
            {
            case State::Downloading:
                return mgr().downloadOwner == int(kind) && !s.worker.joinable() ? mgr().download.fraction() : 0.0;
            case State::Verifying:
            case State::Extracting:
            {
                const uint64_t total = s.totalBytes.load();
                return total ? std::min(1.0, double(s.doneBytes.load()) / double(total)) : 0.0;
            }
            default:
                return 0.0;
            }
        }

        std::string failure(Kind kind)
        {
            return slotOf(kind).failure;
        }

        FailureKind failureKind(Kind kind)
        {
            return slotOf(kind).state == State::Failed ? slotOf(kind).failureKind : FailureKind::None;
        }

        uint64_t downloadBytes(Kind kind)
        {
            return specOf(kind).size;
        }

        bool shippedPlugin(Kind kind)
        {
            llassert(on_main_thread());
            return shippedHas(slotOf(kind));
        }

        bool olderPackPresent(Kind kind)
        {
            llassert(on_main_thread());
            Slot& s = slotOf(kind);
            ensureChecked(s);
            return s.olderPack;
        }

        static bool beginInstall(Kind kind, bool file, const std::string& zipPath, std::string& why)
        {
            llassert(on_main_thread());
            Slot& s = slotOf(kind);
            ensureChecked(s);
            const PackSpec& spec = specOf(kind);
            if (!published(spec))
            {
                why = "this media pack has not been published yet";
                return false;
            }
            if (rootDir().empty())
            {
                why = "the cache folder is not known";
                return false;
            }
            Context ctx;
            ctx.file = file;
            ctx.reinstallsLeft = (s.state == State::Corrupt ? MAX_TRIES_AFTER_CORRUPT : MAX_TRIES_AFTER_FAILURE) - s.tries;
            ctx.anotherActive = otherBusy(s);
            void* handle = nullptr;
            if (!ctx.anotherActive)
            {
                const LockResult r = tryLock(s.id, handle);
                if (r == LockResult::Error)
                {
                    why = "cannot take the lock of the pack (is the cache folder writable?)";
                    return false;
                }
                ctx.lockFree = (r == LockResult::Acquired);
            }
            const Next n = nextState(s.state, file ? Event::UserInstallFile : Event::UserInstall, ctx);
            if (!n.valid)
            {
                unlock(handle);
                why = whyNot(s.state);
                return false;
            }
            // another Charis may have installed it since we looked: the lock is ours, so what is there is complete
            if (handle && (s.state == State::NotInstalled || s.state == State::Failed) && isInstalled(s))
            {
                unlock(handle);
                becomeReady(s, Event::OtherInstalled, true);
                return true;
            }
            if (s.state == State::Corrupt || s.state == State::Failed)
            {
                ++s.tries;
            }
            s.fromFile = file;
            s.sourceFile = zipPath;
            s.failure.clear();
            s.failureKind = FailureKind::None;
            s.phase = PHASE_IDLE;
            s.nextPoll = 0.0;
            if (n.state == State::Downloading || n.state == State::Verifying)
            {
                s.lock = handle;
            }
            else
            {
                unlock(handle);   // Queued (never taken) or WaitingOther (not got)
            }
            setState(s, n.state, true);   // a verb may be called from a listener or from inside a media event: told from idle
            launch(s);
            return true;
        }

        bool install(Kind kind, std::string& why)
        {
            return beginInstall(kind, false, std::string(), why);
        }

        bool installFromFile(Kind kind, const std::string& zipPath, std::string& why)
        {
            if (zipPath.empty() || zipPath.size() > 1024)
            {
                why = "no file";
                return false;
            }
            return beginInstall(kind, true, zipPath, why);
        }

        void cancel(Kind kind)
        {
            llassert(on_main_thread());
            Slot& s = slotOf(kind);
            if (!isInProgress(s.state))
            {
                return;
            }
            Manager& m = mgr();
            if (m.downloadOwner == int(kind))
            {
                m.download.cancel();   // curl ends (a moment: it is told and waited for), its .part is removed
                m.downloadOwner = -1;
            }
            s.stop = true;
            joinWorker(s);   // the worker looks at the flag between two pieces of 1 MiB
            s.phase = PHASE_IDLE;
            const bool owner = s.lock != nullptr;   // only the holder of the lock may delete the files of the pack
            unlock(s.lock);
            std::error_code ec;
            if (owner && !rootDir().empty())
            {
                fs::remove(rootPath() / (s.id + ".zip"), ec);
                fs::remove(rootPath() / (s.id + ".zip.part"), ec);
            }
            apply(s, Event::Cancel, Context(), true);
        }

        bool remove(Kind kind, std::string& why)
        {
            llassert(on_main_thread());
            Slot& s = slotOf(kind);
            ensureChecked(s);
            if (!nextState(s.state, Event::UserRemove).valid)
            {
                why = s.state == State::Queued || s.state == State::WaitingOther || s.state == State::Downloading
                      || s.state == State::Verifying || s.state == State::Extracting
                          ? "the pack is being installed (cancel it first)" : whyNot(s.state);
                return false;
            }
            void* handle = nullptr;
            if (tryLock(s.id, handle) != LockResult::Acquired)
            {
                why = "another Charis is working on this pack";
                unlock(handle);
                return false;
            }
            // pack.ok first: a folder without it is no pack, for any Charis; then the plugins are told to stop (they let go of
            // the files a few frames later), and the idle callback puts the folder aside when that has happened
            std::error_code ec;
            fs::remove(packPath(s) / "pack.ok", ec);
            if (fs::exists(packPath(s) / "pack.ok", ec))
            {
                unlock(handle);
                why = "cannot remove pack.ok";
                return false;
            }
            requestRelease(s);
            s.lock = handle;
            s.removeStart = LLFrameTimer::getElapsedSeconds();
            s.nextPoll = 0.0;
            apply(s, Event::UserRemove, Context(), true);
            return true;
        }

        std::string pluginDirFor(const std::string& pluginBasename)
        {
            llassert(on_main_thread());
            const std::string shipped = officialPluginDir();
            Kind kind;
            if (!kindOfPlugin(pluginBasename, kind))
            {
                return shipped;
            }
            Slot& s = slotOf(kind);
            if (shippedHas(s))
            {
                return shipped;
            }
            ensureChecked(s);
            if (s.state != State::Ready)
            {
                return shipped;
            }
            if (!s.lightChecked)
            {
                s.lightChecked = true;
                if (!lightCheck(s))
                {
                    LL_WARNS("MediaPack") << s.id << ": a file of the pack is missing or has another size" << LL_ENDL;
                    apply(s, Event::LightCheckFailed, Context(), true);   // inside the media code's loop: told later
                    return shipped;
                }
            }
            return gDirUtilp->add(rootDir(), s.id, "llplugin");
        }

        std::string pluginFileIn(const std::string& dir, const std::string& shippedFile)
        {
            if (dir == officialPluginDir())
            {
                return shippedFile;
            }
            const size_t cut = shippedFile.find_last_of("/\\");
            return gDirUtilp->add(dir, cut == std::string::npos ? shippedFile : shippedFile.substr(cut + 1));
        }

        bool onPluginMissing(const std::string& pluginBasename)
        {
            llassert(on_main_thread());
            Kind kind;
            if (!kindOfPlugin(pluginBasename, kind))
            {
                return false;
            }
            Slot& s = slotOf(kind);
            if (shippedHas(s))
            {
                return false;   // the plugin is shipped and fails for another reason: the official way
            }
            ensureChecked(s);
            if (s.state == State::Unavailable)
            {
                return false;   // no pack to get: the official notification
            }
            if (s.state == State::Ready)
            {
                if (lightCheck(s))
                {
                    return false;   // the pack is complete: the plugin is missing or fails for another reason, the official way
                }
                apply(s, Event::LightCheckFailed, Context(), true);
            }
            else if (s.state == State::NotInstalled && !s.rechecked)
            {
                // another Charis may have installed the pack since the start: one more look at pack.ok
                s.rechecked = true;
                if (isInstalled(s))
                {
                    becomeReady(s, Event::OtherInstalled, true);
                    return true;   // the media that failed is tried again by the idle callback
                }
            }
            if (!s.needLogged)
            {
                s.needLogged = true;
                LL_INFOS("MediaPack") << s.id << ": a plugin was wanted and the pack is not there; it is skipped" << LL_ENDL;
            }
            if (!s.needed)
            {
                s.needed = true;
                mgr().notifyPending = true;   // told from the idle callback, not inside the media code's loop
            }
            return true;
        }

        bool onPackPluginFailed(const std::string& pluginBasename)
        {
            llassert(on_main_thread());
            Kind kind;
            if (!kindOfPlugin(pluginBasename, kind))
            {
                return false;
            }
            Slot& s = slotOf(kind);
            if (shippedHas(s))
            {
                return false;
            }
            if (s.state == State::Ready && !lightCheck(s))
            {
                LL_WARNS("MediaPack") << s.id << ": the plugin did not start, and a file of the pack is missing" << LL_ENDL;
                apply(s, Event::LightCheckFailed, Context(), true);
            }
            return s.state == State::Corrupt;
        }

        bool wasNeeded(Kind kind)
        {
            return slotOf(kind).needed;
        }

        Consent consent()
        {
            static LLCachedControl<S32> sConsent(gSavedSettings, "PlusMediaPackConsent", 0);
            const S32 v = sConsent;
            return v == 1 ? Consent::Auto : v == 2 ? Consent::Never : Consent::Ask;
        }

        void setConsent(Consent value)
        {
            llassert(on_main_thread());
            gSavedSettings.setS32("PlusMediaPackConsent", int(value));
        }

        Offer offerNow()
        {
            llassert(on_main_thread());
            Manager& m = mgr();
            const Consent mode = consent();
            if (m.declinedThisRun || mode == Consent::Never)
            {
                return Offer::None;
            }
            bool missing = false;      // a pack the UI may ask about
            bool autoOk = true;        // ... and none of them is one that must not be got without asking
            for (Slot& s : m.slots)
            {
                ensureChecked(s);
                if (isChanging(s.state))
                {
                    return Offer::None;
                }
                if (shippedHas(s))
                {
                    continue;
                }
                // a failed or broken pack is offered again while its tries last (asked, never got on its own: a failure would repeat)
                const bool triesLeft = s.state == State::Failed ? s.tries < MAX_TRIES_AFTER_FAILURE
                                       : s.state == State::Corrupt ? s.tries < MAX_TRIES_AFTER_CORRUPT : true;
                if ((s.state == State::NotInstalled || s.state == State::Failed || s.state == State::Corrupt) && triesLeft)
                {
                    missing = true;
                    autoOk = autoOk && s.state == State::NotInstalled && !s.olderPack;
                }
            }
            if (!missing)
            {
                return Offer::None;
            }
            return (mode == Consent::Auto && autoOk) ? Offer::Auto : Offer::Ask;
        }

        void decline(bool never)
        {
            llassert(on_main_thread());
            if (never)
            {
                setConsent(Consent::Never);
                return;
            }
            mgr().declinedThisRun = true;
            gSavedSettings.setS32("PlusMediaPackDeclineCount", std::min(declineCount() + 1, 1000));
        }

        int declineCount()
        {
            static LLCachedControl<S32> sCount(gSavedSettings, "PlusMediaPackDeclineCount", 0);
            const S32 v = sCount;
            return std::max(0, int(v));
        }

        int addListener(std::function<void()> listener)
        {
            llassert(on_main_thread());
            Manager& m = mgr();
            const int id = m.nextListenerId++;
            m.listeners.emplace_back(id, std::move(listener));
            return id;
        }

        void removeListener(int id)
        {
            llassert(on_main_thread());
            auto& l = mgr().listeners;
            l.erase(std::remove_if(l.begin(), l.end(), [id](const std::pair<int, std::function<void()>>& e) { return e.first == id; }), l.end());
        }
    }
}
