/**
 * @file mediapack.h
 * @brief Media pack (plus/mediapack, research/415): the browser and the music/video halves of llplugin/ come as two packs
 *        the user agrees to download. This is what the rest of the viewer (the hook in llviewermedia.cpp, the UI of the
 *        mediapack-ui branch) calls. Main thread only, unless said otherwise.
 *
 * What a user sees of it is a state per pack (Ready, NotInstalled, Downloading ...), a progress, a failure, and four verbs:
 * install, installFromFile, cancel, remove. Nothing is fetched until install() is called, and the caller calls it only after
 * the user said yes (a button, or the setting "get without asking"); the address, size and SHA-256 are burnt into the viewer.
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

#ifndef PLUS_MEDIAPACK_H
#define PLUS_MEDIAPACK_H

#include "packspec.h"
#include "packstate.h"

#include <functional>
#include <string>

namespace plus
{
    namespace mediapack
    {
        // The table row of a kind (packtable.cpp).
        const PackSpec& specOf(Kind kind);

        // ---- state (cheap: no file access after the first call) ----
        State state(Kind kind);
        // 0..1 for Downloading, Verifying and Extracting; 0 otherwise.
        double progress(Kind kind);
        // Why a pack is Failed (English, for the log; the UI has its own words) and what kind of failure.
        enum class FailureKind { None, Network, Size, Hash, Disk, Archive, Busy, Other };
        std::string failure(Kind kind);
        FailureKind failureKind(Kind kind);
        // The size of the download in bytes (0 for a pack that is not published).
        uint64_t downloadBytes(Kind kind);
        // The viewer's own llplugin/ folder has this kind's plugin (a development build, an old zip): no pack is wanted,
        // the UI offers nothing and pluginDirFor() returns the shipped folder.
        bool shippedPlugin(Kind kind);
        // A pack of an older ABI, or of the same ABI made again (another SHA-256), is on the disk (an update of the viewer
        // asked for a new one): the UI says "update", and a user who chose "get without asking" is asked once more, with
        // the size. The older-ABI pack is removed once the new one is Ready; the same-ABI-other-hash one is never removed
        // on its own. False once the pack is Ready.
        bool olderPackPresent(Kind kind);

        // ---- verbs (call only after the user's yes) ----
        // The listeners are told of a verb's change from the next idle callback, not inside the call (a verb may be called
        // from a listener or from inside a media event); the caller learns the result from the return value.
        // Starts the download of the pack, or queues it behind the one in progress. False (and nothing happens) when the pack
        // is not in a state that takes it (already Ready, already in progress, not published); why says it in English.
        bool install(Kind kind, std::string& why);
        // The same from a zip the user picked ("install from a file"). The file is read, hashed and checked exactly as a
        // download is; it is copied into the pack folder first, so that what was hashed is what is unpacked.
        bool installFromFile(Kind kind, const std::string& zipPath, std::string& why);
        // Stops what is in progress (curl, the hash, the unpack) and removes what it left. Safe in any state.
        // (install() of a Corrupt or Failed pack that has a folder, and remove(), stop the media that uses the plugin: the
        // media is stopped from the next idle callback, never inside the call, so both are safe to call from a media event,
        // e.g. a link in the browser's own page.)
        void cancel(Kind kind);
        // Removes a pack (Ready, Corrupt, or Failed with what it left). Slow, so it is a state of its own: the state goes to
        // Removing at once (pack.ok is deleted first, so no Charis takes the pack for good any more), the media that uses its
        // plugin is stopped (the media keeps its URL and starts again when the pack is back; the parcel music is stopped, for the
        // stream pack; it is not started again when a removal is given up: the parcel's music goes on at the next change of
        // parcel), and the folder is put aside as soon as the plugin processes have let go of it (they need a few
        // frames; tried every 0.25 s for 20 s). Then the state goes to NotInstalled (the folder is deleted on a thread of
        // its own). When the time is up and all files are still there, the removal is given up: pack.ok is put back and the
        // state returns to Ready; else it goes to Failed (FailureKind::Busy: something still uses it; [remove] can be tried
        // again, and whatever is left is cleaned at the next start). The packs of the same ABI made again (another SHA-256)
        // go with it, unless one is in use. False and a reason when the pack is in no state to be removed or another Charis
        // holds its lock.
        bool remove(Kind kind, std::string& why);

        // ---- the plugin folder (the hook in llviewermedia.cpp) ----
        // The folder media_plugin_<x>.dll is started from: the shipped llplugin/ when it has the DLL (a development build, an
        // old zip), else the folder of the Ready pack, else the shipped llplugin/ again (the plugin then is not found and the
        // official failure path runs). Main thread; a plugin starts rarely, not per frame.
        std::string pluginDirFor(const std::string& pluginBasename);
        // The plugin's file in that folder: shippedFile (the official path of the plugin file) when dir is the shipped
        // folder, else the same file name in dir.
        std::string pluginFileIn(const std::string& dir, const std::string& shippedFile);
        // The plugin could not be found. True when the missing pack is the reason (the caller then skips the English
        // notification "NoPlugin"): the need is logged once per kind and the listeners are told.
        bool onPluginMissing(const std::string& pluginBasename);
        // A plugin of a pack folder gave the failure event "could not launch" (the media code's MEDIA_EVENT_PLUGIN_FAILED_LAUNCH).
        // When a file of the Ready pack is missing or of another size the pack goes Corrupt (the UI offers [get again]) and
        // this returns true: the caller then shows no English notice. When all files are there nothing changes (the plugin has
        // another trouble) and it returns false.
        bool onPackPluginFailed(const std::string& pluginBasename);
        // Something tried to use the kind while it was not there (since the viewer started): the UI shows its words.
        bool wasNeeded(Kind kind);

        // ---- asking the user (the UI of mediapack-ui) ----
        // 0 ask at every start (the default), 1 get without asking, 2 do not ask.
        enum class Consent { Ask = 0, Auto = 1, Never = 2 };
        Consent consent();
        void setConsent(Consent consent);   // the user's choice (a window, the settings page)
        // What the login screen should do about the packs right now. None: nothing (everything there, nothing published, the
        // user said never, or declined in this run, or something is in progress). Ask: show the band with the sizes. Auto:
        // install what is missing without asking (the user chose that, and it is not an update that costs a new download).
        enum class Offer { None, Ask, Auto };
        Offer offerNow();
        // [not now] (never = false: asked again next start, counted) or [do not ask again] (never = true: Consent::Never).
        void decline(bool never);
        // How many [not now] in a row; the band offers "do not ask again" after the fifth. Reset when a pack is installed.
        int declineCount();

        // Called after any change a UI follows (a state, a progress step, a need). Main thread, from the idle callback or from
        // a verb the UI itself called; never from inside the media code's own loops (a change made there is told one idle
        // later). A listener must not call the verbs of this header, and must not destroy a window or media directly (it may
        // be a window that is being walked): destroying one is put off to a later idle. Returns an id for removeListener().
        int addListener(std::function<void()> listener);
        void removeListener(int id);
    }
}

#endif // PLUS_MEDIAPACK_H
