/**
 * @file packstate.h
 * @brief Media pack (plus/mediapack, research/415 4.2): the state of one pack and the table of what may happen to it.
 *        Standard C++ only; the manager (mediapack.cpp) applies the events, mediapack_test.cpp walks the whole table.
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

#ifndef PLUS_MEDIAPACK_PACKSTATE_H
#define PLUS_MEDIAPACK_PACKSTATE_H

namespace plus
{
    namespace mediapack
    {
        enum class State
        {
            Unavailable,    // the table row is not filled in (the pack has not been published): nothing can be done
            NotInstalled,
            Queued,         // another pack is being installed: this one goes next (never two curl at once)
            WaitingOther,   // another Charis holds this pack's lock (it is installing it)
            Downloading,
            Verifying,      // the size and SHA-256 of the zip
            Extracting,
            Ready,
            Failed,
            Corrupt,        // it was Ready and a file is missing or of another size
            Removing,       // [remove]: pack.ok is gone, the plugins are stopped (the media keeps its URL), the folder is put aside as soon as nothing holds it
        };

        enum class Event
        {
            UserInstall,        // [install]: download
            UserInstallFile,    // [install from file]: the zip the user picked
            QueueTurn,          // the pack installed before this one is done
            LockAcquired,       // the other Charis let go of the lock (and has not installed the pack)
            OtherInstalled,     // the pack is there: the other Charis finished, or pack.ok was found once the lock was ours
            DownloadFinished,   // curl is done and the size is right; the hash is next
            DownloadFailed,     // network, size or disk
            HashOk,             // the zip is the one in the table
            HashBad,
            ExtractOk,          // all files written, pack.ok in place, folder named
            ExtractFailed,
            Cancel,             // [cancel] or the viewer quits
            LightCheckFailed,   // a file of a Ready pack is missing or of another size
            UserRemove,         // [remove]
            RemoveDone,         // the folder is put aside (and deleted)
            RemoveFailed,       // something still held it when the time ran out, and files are missing (pack.ok is not put back)
            RemoveRestored,     // ... and the files are all there: the removal is given up and pack.ok put back
            LockError,          // the lock of the pack cannot be asked for at all (not "taken by another")
        };

        // What the choice of the next state needs to know besides the state and the event.
        struct Context
        {
            bool anotherActive = false;   // another pack is Downloading, Verifying or Extracting
            bool lockFree = true;         // this pack's lock could be taken
            int reinstallsLeft = 3;       // Failed or Corrupt -> install again, only while the session's tries last
            bool file = false;            // the install in question is from a zip the user picked (it starts at Verifying)
        };

        struct Next
        {
            bool valid = false;
            State state = State::NotInstalled;
        };

        // The one place that says what may happen (research/415 4.2). An event that the state does not take is ignored (valid
        // false, the state stays): a double click on [install], a late finish after a cancel.
        inline Next nextState(State state, Event event, const Context& ctx = Context())
        {
            auto go = [](State s) { Next n; n.valid = true; n.state = s; return n; };
            const Next ignore;
            // where an install starts: behind another pack, waiting for another Charis, or at once
            const State start = ctx.anotherActive ? State::Queued : (ctx.lockFree ? State::Downloading : State::WaitingOther);
            const State startFile = ctx.anotherActive ? State::Queued : (ctx.lockFree ? State::Verifying : State::WaitingOther);
            switch (state)
            {
            case State::Unavailable:
                return ignore;
            case State::NotInstalled:
            case State::Failed:
                // a failed install is tried again only while the session's tries last (a download that fails over and over
                // is not started over and over)
                if ((event == Event::UserInstall || event == Event::UserInstallFile) && (state == State::NotInstalled || ctx.reinstallsLeft > 0))
                {
                    return go(event == Event::UserInstall ? start : startFile);
                }
                if (event == Event::OtherInstalled)
                {
                    return go(State::Ready);   // pack.ok is current (found when the lock was taken, or a second look)
                }
                // what a failed install left (and a pack whose plugin could not be stopped) can be removed
                return (event == Event::UserRemove && state == State::Failed) ? go(State::Removing) : ignore;
            case State::Corrupt:
                if ((event == Event::UserInstall || event == Event::UserInstallFile) && ctx.reinstallsLeft > 0)
                {
                    return go(event == Event::UserInstall ? start : startFile);
                }
                return event == Event::UserRemove ? go(State::Removing) : ignore;
            case State::Queued:
                if (event == Event::QueueTurn)
                {
                    return go(ctx.lockFree ? (ctx.file ? State::Verifying : State::Downloading) : State::WaitingOther);
                }
                if (event == Event::OtherInstalled)
                {
                    return go(State::Ready);
                }
                if (event == Event::LockError)
                {
                    return go(State::Failed);
                }
                return event == Event::Cancel ? go(State::NotInstalled) : ignore;
            case State::WaitingOther:
                if (event == Event::LockAcquired)
                {
                    return go(ctx.file ? State::Verifying : State::Downloading);
                }
                if (event == Event::OtherInstalled)
                {
                    return go(State::Ready);
                }
                if (event == Event::LockError)
                {
                    return go(State::Failed);
                }
                return event == Event::Cancel ? go(State::NotInstalled) : ignore;
            case State::Downloading:
                if (event == Event::DownloadFinished)
                {
                    return go(State::Verifying);
                }
                if (event == Event::DownloadFailed)
                {
                    return go(State::Failed);
                }
                return event == Event::Cancel ? go(State::NotInstalled) : ignore;
            case State::Verifying:
                if (event == Event::HashOk)
                {
                    return go(State::Extracting);
                }
                if (event == Event::HashBad)
                {
                    return go(State::Failed);
                }
                return event == Event::Cancel ? go(State::NotInstalled) : ignore;
            case State::Extracting:
                if (event == Event::ExtractOk)
                {
                    return go(State::Ready);
                }
                if (event == Event::ExtractFailed)
                {
                    return go(State::Failed);
                }
                return event == Event::Cancel ? go(State::NotInstalled) : ignore;
            case State::Ready:
                if (event == Event::LightCheckFailed)
                {
                    return go(State::Corrupt);
                }
                return event == Event::UserRemove ? go(State::Removing) : ignore;
            case State::Removing:
                if (event == Event::RemoveDone)
                {
                    return go(State::NotInstalled);
                }
                if (event == Event::RemoveRestored)
                {
                    return go(State::Ready);
                }
                return event == Event::RemoveFailed ? go(State::Failed) : ignore;
            }
            return ignore;
        }

        // A state in which a worker (curl, the hash, the unpack) is running and the pack's lock is held.
        inline bool isBusy(State s)
        {
            return s == State::Downloading || s == State::Verifying || s == State::Extracting;
        }

        // A state that the user can [cancel] out of.
        inline bool isInProgress(State s)
        {
            return isBusy(s) || s == State::Queued || s == State::WaitingOther;
        }

        // Something is going on that the UI shows (an install, or a removal that is waiting for the plugins to let go).
        inline bool isChanging(State s)
        {
            return isInProgress(s) || s == State::Removing;
        }
    }
}

#endif // PLUS_MEDIAPACK_PACKSTATE_H
