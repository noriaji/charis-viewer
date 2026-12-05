/**
 * @file loginfast.h
 * @brief Fast login and teleport arrival: the curtain lifts when the world is
 *        there, not after fixed waits; the timeline of both in the log.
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

#ifndef PLUS_LOGINFAST_H
#define PLUS_LOGINFAST_H

#include "stdtypes.h"

#include <functional>
#include <string>

// research/212, research/241. Upstream holds the login curtain for a fixed
// PrecachingDelay (6 s) and then for the agent's clothes (up to 10 s), fades it
// in 1 s, holds the teleport curtain for a fixed TeleportArrivalDelay (2 s), and
// gives the simulator back the full draw distance 10% a second after arriving.
//
// PlusFastLogin (on by default): the login curtain lifts once the agent's
// avatar is there and 97% of the agent region's land patches have come, at
// least MIN_LOGIN_SECONDS after the world began to draw under it; at the latest
// at upstream's PrecachingDelay. The clothes are not waited for (they go on
// loading in the world, as after upstream's 10 s). The fade takes 0.4 s.
// A first login (initial outfit, gender chooser) keeps upstream's ways.
// PlusFastTeleport (on by default): the teleport curtain lifts once 97% of the
// new region's land has come, at least MIN_TELEPORT_SECONDS after the arrival;
// at the latest at TeleportArrivalDelay. After an arrival the far range sent to
// the simulator comes back from its half in half steps (one or two
// AgentUpdates) instead of tenths; other steps up stay in tenths.
// Off: upstream's waits, unchanged.
//
// PlusLoginTimeline (on by default, log only): one "login timeline" line (tag
// LoginTimeline) with every startup state's time since the login began, and one
// "teleport timeline" line per teleport, in the format of plus/regioncross. It
// does not depend on the two switches, so the waits can be compared on and off.
// Main thread.
namespace plus::loginfast
{
    // PlusFastLogin / PlusFastTeleport.
    bool loginOn();
    bool teleportOn();

    // ---- login (llstartup.cpp) ----

    // LLStartUp::setStartupState(): the timeline's steps (EStartupState values).
    void onStartupState(S32 from, S32 to, const std::string& to_name);

    // Startup trace (research/399): one log line (tag StartTrace) per call with the time since the process
    // was created and since the previous mark, in milliseconds. For finding where the start up to the
    // login screen goes. Log only; main thread; the label is read only during the call.
    void startMark(const char* label);

    // STATE_PRECACHE, each frame: true when the curtain may lift before the
    // PrecachingDelay (seconds since STATE_PRECACHE began).
    bool loginCurtainReady(F32 precache_seconds);

    // STATE_WEARABLES_WAIT: true when the clothes are not waited for.
    bool skipWearablesWait();

    // LLProgressView: the fade into the world (upstream 1 s).
    F32 fadeToWorldSeconds();
    // the curtain coming down when the login button is pressed (upstream: 1 s)
    F32 fadeFromLoginSeconds();

    // LLProgressView: the login curtain has gone (end of the fade).
    void onLoginCurtainGone();

    // ---- login, the waits between the states (llstartup.cpp, llviewerdisplay.cpp) ----
    // PlusFastLogin also (these four apply to a first login too): the decoding
    // before UseCircuitCode takes 0.2 s at most (upstream 2 s); a state that is
    // done goes on to the next one in the same frame while the frame has taken
    // less than CHAIN_SECONDS; and the presents from inside the startup states
    // come at most PRESENT_FPS times a second (each waits for the display's
    // refresh with VSync; the main loop's own present is never skipped).
    // PlusFastLoginEarlyUCC (off by default until it is tried on the grids) with
    // PlusFastLogin: UseCircuitCode goes on entering STATE_SEED_GRANTED_WAIT,
    // while the seed capability is asked (upstream: after the seed's answer and
    // the decoding). The circuit is then not read until STATE_WORLD_WAIT; the
    // login timeline gives how long ("UseCircuitCode unread N s").

    // STATE_SEED_GRANTED_WAIT, each frame: true the first time in a login
    // attempt when UseCircuitCode is to be sent early.
    bool sendCircuitEarly();

    // STATE_SEED_CAP_GRANTED: true when it was sent early in this attempt.
    bool circuitSentEarly();

    // STATE_WORLD_WAIT, before it reads the circuit: the timeline's step.
    void onCircuitRead();

    // STATE_SEED_CAP_GRANTED: the most each of the two decodeAllImages() takes.
    F32 decodeSeconds();

    // Login timeline only (research/397): where the login response's time goes. All do nothing when no
    // timeline is running.
    // The HTTP transfer is done (the time of the mark is when the main thread was given the reply, up to one
    // frame after curl finished): the bytes of the body as the viewer holds them, the body bytes curl counted
    // (headers and TLS not included; with gzip as received; negative: not known), and curl's phase times in seconds from the start
    // of the transfer: name lookup, TCP connect, TLS handshake, first byte, total. num_connects: new
    // connections opened (0: an old one was reused; -1: not known). have_phases false: the times are not known.
    void markHttpResponse(F64 body_bytes, F64 curl_body_bytes, bool have_phases, F64 lookup, F64 connect, F64 tls,
        F64 first_byte, F64 total, S32 num_connects);
    // The HTTP transfer failed (the status's short text only: no URL, no body).
    void markHttpFailed(const std::string& status);
    // The XML-RPC body was parsed (seconds it took, on the main thread; ok: it was a valid response).
    void markParsed(F64 seconds, bool ok);
    // process_login_success_response() returned (seconds it took).
    void markResponseProcessed(F64 seconds);

    // Login inventory marks (research/410, branch A). Measurement only: nothing here changes what the
    // viewer does. The steps below go into the "login timeline" line (nothing when no timeline is running).
    // The counted ones (marked "count") are kept from the login button until 20 s after STATE_STARTED and
    // written as one "login inventory counters" line then. No server-side names, ids or strings are logged.
    // STATE_INVENTORY_SKEL: both skeletons loaded (seconds waited for the worker / spent merging on the main
    // thread; folders and items now in the model, -1: not known).
    void markInvSkeleton(F32 lib_wait, F32 lib_main, F32 agent_wait, F32 agent_main, S32 folders, S32 items);
    // STATE_INVENTORY_SEND2: buildParentChildMap() took this long; usable: isInventoryUsable() after it.
    void markInvParentChild(F64 seconds, bool usable);
    // STATE_INVENTORY_CALLBACKS: the system folders are ready (the step's time says how long the state waited).
    void markInvSysFolders();
    // STATE_INVENTORY_CALLBACKS: the first change notification of this login is about to be sent (call
    // right before it, whatever PlusInvLoginGuard is). From here on invNotifyDone() is true; the friend
    // folders mark says "notified yes" from here.
    void markInvNotified();
    // STATE_INVENTORY_CALLBACKS: the first change notification took notify_s, the inventory window window_s.
    void markInvCallbacks(F64 notify_s, F64 window_s);
    // An inventory panel's views are built: the timeline step once per panel (the three main ones by their
    // fixed names, any other as "other"; the name alone tells them, so the marketplace listings window's
    // "All Items" panel counts too). (count) The time of each of the three main ones is kept for the
    // counters line ("panels initialized [All, Recent, Worn]", since the login began).
    void markInvPanelInitialized(const std::string& panel_name);
    // (count) A panel dropped changes while its views were being built (VIEWS_BUILDING only; ids: size of the
    // change set; the line gives the sum over the panels and the calls).
    void markInvPanelDropped(S32 ids);
    // (count) A folder was to be created while the inventory was not usable (from_ensure: via
    // ensureCategoryForTypeExists, else createNewCategory; type: the folder type; -1 is written as
    // "none(-1)", a type outside 0..63 as "other").
    void markInvCreateWhileUnusable(S32 type, bool from_ensure);
    // syncFriendCardsFolders() was called: its state (first 3 calls only; "notified yes" once
    // markInvNotified() has been called). (count of calls)
    void markFriendSync();
    // ensureFriendsFolderExists() was called (first call only).
    void markFriendFolderEnsure(bool usable);
    // (count) CreateInventoryItem went out over UDP (parent_null: with a null parent folder).
    void markCreateItemSent(bool parent_null);
    // (count, per path) A server alert arrived; counted only when the name is one of the two inventory create
    // failures (info_path: via AlertInfo, else the old "ALERT:" message). The timeline gets the first 3 only.
    void markServerAlert(const std::string& name, bool info_path);

    // ---- login inventory guard (research/410, branch B) ----
    // PlusInvLoginGuard (backend, on by default; read once at the login button, so a switch flipped during a
    // login waits for the next one). On: until the first change notification of the login (the one in
    // STATE_INVENTORY_CALLBACKS) the inventory observers are not told of changes
    // (LLInventoryModel::notifyObservers() keeps the marks and returns), the friend folders' sync and the
    // marketplace listings folder wait for it (whenInventoryReady), the nine system folders are counted by
    // type, and a wait for them over 30 s is warned of once. Off: all as upstream. Main thread.

    // The inventory is ready for the things that need the whole inventory: the first change notification of
    // this login has begun (markInvNotified()), or the guard is off. True outside a login.
    bool invNotifyDone();

    // fn runs once the inventory is ready: at once when invNotifyDone(), else right after the inventory
    // callbacks are registered in STATE_INVENTORY_CALLBACKS (flushInventoryReady()), in the order asked.
    // Asked again with the same key before that, it is kept once (the first fn). Dropped, not run, when the
    // login ends or fails before that. fn must not hold pointers (a value or a singleton looked up when it
    // runs).
    void whenInventoryReady(const char* key, std::function<void()> fn);

    // STATE_INVENTORY_CALLBACKS, right after the inventory callbacks are registered: runs what waits.
    void flushInventoryReady();

    // STATE_INVENTORY_CALLBACKS, each frame the system folders are still waited for (pending: the number
    // the login still waits for, LLInventoryModel's counter): warns once after 30 s, with the counter and
    // the type numbers still not counted (guard on only; the wait itself is upstream's and goes on).
    void onSystemFoldersWait(S32 pending);

    // createCommonSystemCategories(): the ensureCategoryForTypeExists() calls made while one of these lives
    // are the system folders the login waits for (guard on only; else nothing). expected: the counter's
    // value then, which must be the number of different types asked for inside; the destructor warns once
    // in the log when it is not (the counting of systemFolderDone() relies on it).
    struct SystemFoldersScope
    {
        explicit SystemFoldersScope(S32 expected);
        ~SystemFoldersScope();
        SystemFoldersScope(const SystemFoldersScope&) = delete;
        SystemFoldersScope& operator=(const SystemFoldersScope&) = delete;
    };
    // ensureCategoryForTypeExists(), at its head: a folder of this type is asked for (counted when inside a
    // SystemFoldersScope).
    void systemFolderAsked(S32 type);
    // ensureCategoryForTypeExists(), where the system folder counter goes down: how much to take off
    // (upstream: always 1; guard on: 1 once for a type asked for inside the scope and not yet counted, else
    // 0, so the folders asked for later - the marketplace listings one - do not count). The bits are per
    // type, not per login: a callback of an earlier login for a type this login is waiting for counts as
    // that type's one (and the real reply then gives 0); while this login is not waiting for the type, it
    // does not count.
    S32 systemFolderDone(S32 type);

    // ---- login inventory window (research/410, branch Z) ----
    // PlusLoginInvIdleViews (backend, off by default): an inventory panel is not built in one go while the
    // login waits (LLInventoryPanel::initializeViewBuilding()), but a little at a time in the idle callbacks,
    // as it is after the login. The panel then applies at once the changes that arrive while it builds to what it
    // has built, and keeps the others to apply when it is done (LLInventoryPanel::modelChanged(),
    // finishViewsInit()). Read twice per panel (initializeViewBuilding(), initializeViews()), so a switch
    // flipped in between can make a panel build in idle without keeping changes; any panel is meant, not
    // only the inventory window's.
    bool idleBuildInventoryViews();
    // PlusInvViewsVerify (diag, off): LLInventoryPanel::verifyViews() runs and writes its line.
    bool invViewsVerifyOn();
    // (count) A panel kept ids changes (a change set's size) while its views were being built, to apply them
    // when it is done; the line gives the sum over the panels and the calls.
    void markInvPanelKept(S32 ids);
    // (count) A panel applied n kept changes to its views (once it had built them).
    void markInvPanelReplayed(S32 n);
    // PlusInvViewsVerify: a panel's views were checked against the inventory when it was done (checked: folder
    // views whose children were all made; mismatched: of those, the ones whose number of children is not
    // the inventory's). One log line (tag LoginTimeline), counts and the fixed name of the panel only.
    void markInvViewsVerify(const std::string& panel_name, S32 checked, S32 mismatched);

    // Head of idle_startup(): this frame's states begin.
    void startupFrameBegin();

    // End of a state's block: true when the state that follows (next) is to run
    // now, in this frame. False when the state is not next (a wait not over, a
    // failure back to the login screen) or the frame has taken long enough.
    bool chain(S32 next);

    // display(): the next display_startup() is the main loop's own, not skipped.
    void presentFromLoop();

    // display_startup(): true when this present is skipped (one was shown less
    // than 1 / PRESENT_FPS s ago, and it is not the main loop's own). Only
    // between the login button and STATE_STARTED.
    bool skipStartupPresent();

    // ---- teleport (llviewerdisplay.cpp, llviewermessage.cpp) ----

    // update_tp_display(), each call: the timeline follows the teleport state.
    void onTeleportFrame(S32 teleport_state);

    // TELEPORT_ARRIVING: true when the curtain may lift before the
    // TeleportArrivalDelay (seconds since the arrival).
    bool teleportCurtainReady(F32 arrival_seconds);

    // TELEPORT_PENDING / TELEPORT_START: whether the teleport curtain comes
    // down. PlusDisableTeleportScreens (off by default; Firestorm's
    // FSDisableTeleportScreens, Preferences > Move & View) keeps it from
    // coming down: the world stays in view through the teleport, the states
    // and their waits run as with the curtain (the hidden progress view still
    // takes the percent and the text), and TELEPORT_NONE hides it as ever.
    // Not the login's or the logout's curtain.
    bool teleportScreenShown();

    // AgentUpdate: the far range was halved for an arrival (a teleport's, or the
    // login's before STATE_MISC).
    void onFarHalved();
    // AgentUpdate: the far range is the full draw distance again.
    void onFarFull();
    // AgentUpdate: the part of the draw distance added to the far range per
    // step (upstream 0.1). FAR_STEP only from the halving for an arrival until
    // the full range is back, and not while memory is low at a step: the steps
    // for a raised draw distance, an area search started after the arrival or
    // memory coming back stay upstream's. (An area search running across the
    // arrival comes back by FAR_STEP too, its range being the one halved; memory
    // short only between two steps, a second apart, leaves the arrival's mark.)
    F32 farStepFraction(bool memory_low);
}

#endif // PLUS_LOGINFAST_H
