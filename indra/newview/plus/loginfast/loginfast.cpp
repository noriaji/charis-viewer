/**
 * @file loginfast.cpp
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

// The conditions follow what research/212 read of Aurora (the curtain on
// AgentMovementComplete, 97% of the land and a short least time); the code is
// this viewer's own.

#include "llviewerprecompiledheaders.h"

#include "loginfast.h"

#include "llagent.h"
#include "llagentwearables.h"
#include "llapp.h"
#include "llcallbacklist.h"
#include "llinventorymodel.h"
#include "llstartup.h"
#include "llsurface.h"
#include "llsurfacepatch.h"
#include "lltimer.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "llvoavatarself.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace plus::loginfast
{
namespace
{
    // The curtain lifts when this part of the agent region's land has come.
    constexpr F32 LAND_READY            = 0.97f;
    // Least time the world draws under the login curtain (from STATE_PRECACHE). Was 1.0 s: the measured
    // logins sat on it (PRECACHE took 1.08-1.26 s with the land at 100% and the avatar there, research/397).
    // The land (97%) and the avatar are what the curtain waits for; this only keeps the first frames of the
    // world (the pipelines, the first draw) from being cut short.
    constexpr F32 MIN_LOGIN_SECONDS     = 0.5f;
    // Least time after a teleport's arrival (AgentMovementComplete).
    constexpr F32 MIN_TELEPORT_SECONDS  = 0.4f;
    constexpr F32 FADE_SECONDS          = 0.4f;  // was 0.7 s (upstream 1 s)
    constexpr F32 FADE_FROM_LOGIN_SECONDS = 0.25f;
    constexpr F32 UPSTREAM_FADE_SECONDS = 1.0f;     // llprogressview.cpp FADE_TO_WORLD_TIME
    constexpr F32 FAR_STEP              = 0.5f;
    constexpr F32 UPSTREAM_FAR_STEP     = 0.1f;
    // After STATE_STARTED, the login timeline waits this long for the curtain.
    constexpr F64 CURTAIN_DEADLINE      = 20.0;
    // The two decodeAllImages() before the circuit: each at most (upstream 1 s).
    constexpr F32 DECODE_SECONDS        = 0.1f;
    constexpr F32 UPSTREAM_DECODE_SECONDS = 1.0f;
    // States go on in one frame while the frame has taken less than this.
    constexpr F64 CHAIN_SECONDS         = 0.050;
    // The login's progress screen: presents a second at most.
    constexpr F64 PRESENT_FPS           = 30.0;

    bool                sCircuitEarly = false;  // UseCircuitCode sent early in this attempt
    F64                 sCircuitSentAt = -1.0;  // when, until the circuit is first read; or -1
    bool                sFromLoop = false;      // the next display_startup() is display()'s
    F64                 sFrameBegin = 0.0;
    F64                 sLastPresent = 0.0;

    struct Step
    {
        F64         time;
        std::string text;
    };

    bool timelineOn()
    {
        static LLCachedControl<bool> on(gSavedSettings, "PlusLoginTimeline", true);
        return on;
    }

    // Part of the region's land patches that have had their heights.
    F32 landFraction(const LLViewerRegion* region)
    {
        if (!region)
        {
            return 0.f;
        }
        const LLSurface& land = region->getLand();
        const S32 per_edge = land.getPatchesPerEdge();
        if (per_edge <= 0)
        {
            return 0.f;
        }
        S32 got = 0;
        for (S32 j = 0; j < per_edge; ++j)
        {
            for (S32 i = 0; i < per_edge; ++i)
            {
                const LLSurfacePatch* patch = land.getPatch(i, j);
                if (patch && patch->getHasReceivedData())
                {
                    ++got;
                }
            }
        }
        return (F32)got / (F32)(per_edge * per_edge);
    }

    std::string percent(F32 fraction)
    {
        return std::to_string((int)(fraction * 100.f + 0.5f)) + "%";
    }

    void writeLine(const char* kind, const char* how, F64 start, const std::vector<Step>& steps, const std::string& tail)
    {
        std::string line = kind;
        line += " timeline (";
        line += how;
        line += "): ";
        bool first = true;
        for (const Step& s : steps)
        {
            char t[32];
            snprintf(t, sizeof(t), "%+.3f", s.time - start);
            if (!first)
            {
                line += " | ";
            }
            first = false;
            line += t;
            line += " ";
            line += s.text;
        }
        if (!tail.empty())
        {
            line += " || ";
            line += tail;
        }
        LL_INFOS("LoginTimeline") << line << LL_ENDL;
    }

    // ---- login ----
    bool                sLoginActive = false;
    bool                sLoginIdleOn = false;
    F64                 sLoginStart = 0.0;
    F64                 sStarted = -1.0;        // STATE_STARTED, or -1
    bool                sLoginEarly = false;    // the curtain's condition was met before PrecachingDelay
    std::vector<Step>   sLoginSteps;

    void finishLogin(const char* how)
    {
        std::string tail = "PlusFastLogin ";
        tail += loginOn() ? "on" : "off";
        tail += sLoginEarly ? ", curtain on the land and avatar" : ", curtain on the upstream delays";
        writeLine("login", how, sLoginStart, sLoginSteps, tail);
        sLoginActive = false;
        sStarted = -1.0;
        sLoginSteps.clear();
    }

    // After STATE_STARTED, until the curtain has gone (or the deadline).
    bool onLoginIdle()
    {
        if (!sLoginActive || sStarted < 0.0)
        {
            sLoginIdleOn = false;
            return true;
        }
        if (LLTimer::getTotalSeconds() - sStarted >= CURTAIN_DEADLINE)
        {
            finishLogin("curtain not seen to go");
            sLoginIdleOn = false;
            return true;
        }
        return false;
    }

    // ---- login inventory counters (research/410, branch A: measurement only) ----
    // Counted from the login button until CURTAIN_DEADLINE after STATE_STARTED, then written as one line.
    // Cleared on every login attempt (onStartupState). Main thread.
    bool                sCounting = false;
    bool                sCountIdleOn = false;
    F64                 sCountStarted = -1.0;   // STATE_STARTED, or -1
    S32                 sDropCalls = 0;
    S32                 sDropIds = 0;
    S32                 sKeptCalls = 0;         // panel changes kept while building (research/410 Z2)
    S32                 sKeptIds = 0;
    S32                 sReplayed = 0;          // kept changes applied
    S32                 sUnusableEnsure = 0;
    S32                 sUnusableCreate = 0;
    U64                 sUnusableTypes = 0;     // bit n: a folder of type n (0..63) was to be created
    bool                sUnusableNone = false;  // type -1 (FT_NONE)
    bool                sUnusableOther = false; // any other type outside 0..63
    S32                 sFriendSyncCalls = 0;
    bool                sFriendEnsureSeen = false;
    S32                 sCreateSent = 0;
    S32                 sCreateParentNull = 0;
    F64                 sFirstParentNull = -1.0;
    S32                 sAlertsInfo = 0;        // AlertInfo path
    S32                 sAlertsOld = 0;         // old "ALERT:" path
    S32                 sAlertSteps = 0;        // timeline steps written for them (3 at most)
    bool                sInvNotified = false;   // the first change notification of this login has begun (set whatever the guard)
    bool                sPanelSeen[4] = {};     // All Items, Recent Items, Worn Items, other (timeline step written)
    F64                 sPanelTime[3] = {-1.0, -1.0, -1.0};   // when the three main panels' views were built, or -1
    F64                 sStateEntered = 0.0;    // the startup state now running began

    void resetInvMarks()
    {
        sCounting = false;
        sCountStarted = -1.0;
        sDropCalls = sDropIds = 0;
        sKeptCalls = sKeptIds = sReplayed = 0;
        sUnusableEnsure = sUnusableCreate = 0;
        sUnusableTypes = 0;
        sUnusableNone = sUnusableOther = false;
        sFriendSyncCalls = 0;
        sFriendEnsureSeen = false;
        sCreateSent = sCreateParentNull = 0;
        sFirstParentNull = -1.0;
        sAlertsInfo = sAlertsOld = sAlertSteps = 0;
        sInvNotified = false;
        for (bool& seen : sPanelSeen)
        {
            seen = false;
        }
        for (F64& when : sPanelTime)
        {
            when = -1.0;
        }
    }

    void writeCounters()
    {
        char types[256];
        int n = 0;
        types[0] = 0;
        for (S32 type = 0; type < 64 && n < (int)sizeof(types) - 16; ++type)
        {
            if (sUnusableTypes & (U64(1) << type))
            {
                n += snprintf(types + n, sizeof(types) - n, n ? ",%d" : "%d", type);
            }
        }
        if (sUnusableNone && n < (int)sizeof(types) - 16)
        {
            n += snprintf(types + n, sizeof(types) - n, n ? ",none(-1)" : "none(-1)");
        }
        if (sUnusableOther && n < (int)sizeof(types) - 16)
        {
            n += snprintf(types + n, sizeof(types) - n, n ? ",other" : "other");
        }
        char panels[128];
        {
            static const char* const names[3] = { "All", "Recent", "Worn" };
            int p = snprintf(panels, sizeof(panels), "panels initialized [");
            for (S32 i = 0; i < 3 && p > 0 && p < (int)sizeof(panels); ++i)
            {
                if (sPanelTime[i] >= 0.0)
                {
                    p += snprintf(panels + p, sizeof(panels) - p, "%s%s +%.3f", i ? ", " : "", names[i], sPanelTime[i] - sLoginStart);
                }
                else
                {
                    p += snprintf(panels + p, sizeof(panels) - p, "%s%s n/a", i ? ", " : "", names[i]);
                }
            }
            if (p > 0 && p < (int)sizeof(panels))
            {
                snprintf(panels + p, sizeof(panels) - p, "]");
            }
        }
        char first[32];
        if (sFirstParentNull >= 0.0)
        {
            snprintf(first, sizeof(first), "+%.3f s", sFirstParentNull - sLoginStart);
        }
        else
        {
            snprintf(first, sizeof(first), "n/a");
        }
        char line[800];
        snprintf(line, sizeof(line),
            "login inventory counters: %s; panel changes dropped while views were building [calls %d, ids (sum over panels) %d]; "
            "panel changes kept for replay [calls %d, ids (sum over panels) %d, replayed %d]; "
            "creates while unusable [ensure %d, create %d; types %s]; "
            "create item sent [total %d, parent null %d, first parent null %s]; "
            "friend sync calls %d; server alerts %d [info %d, alert %d]",
            panels, sDropCalls, sDropIds, sKeptCalls, sKeptIds, sReplayed, sUnusableEnsure, sUnusableCreate, n ? types : "none",
            sCreateSent, sCreateParentNull, first, sFriendSyncCalls, sAlertsInfo + sAlertsOld, sAlertsInfo, sAlertsOld);
        LL_INFOS("LoginTimeline") << line << LL_ENDL;
    }

    // After STATE_STARTED, until the deadline: the counters line.
    bool onCountersIdle()
    {
        if (!sCounting || sCountStarted < 0.0)
        {
            sCountIdleOn = false;
            return true;
        }
        if (!timelineOn())
        {
            sCounting = false;
            sCountIdleOn = false;
            return true;
        }
        if (LLTimer::getTotalSeconds() - sCountStarted < CURTAIN_DEADLINE)
        {
            return false;
        }
        writeCounters();
        sCounting = false;
        sCountIdleOn = false;
        return true;
    }

    // ---- login inventory guard (research/410, branch B) ----
    // All set at the login button (STATE_LOGIN_CLEANUP) and cleared back at the login screen, before the
    // timeline's switch is looked at (onStartupState()). sInvNotified (above) is the guard's "ready" mark.
    constexpr F64 SYSTEM_FOLDERS_WARN_SECONDS = 30.0;
    bool                sGuardOn = false;       // PlusInvLoginGuard, fixed for this login; false outside one
    U64                 sSysAsked = 0;          // bit n: a system folder of type n is asked for and not yet counted
    bool                sSysScope = false;      // inside createCommonSystemCategories()
    U64                 sSysSeen = 0;           // bit n: a folder of type n was asked for inside the scope (never lowered by a count)
    S32                 sSysExpected = 0;       // what the scope was told to expect
    F64                 sSysWaitStart = -1.0;   // the first frame STATE_INVENTORY_CALLBACKS waited for them, or -1
    bool                sSysWaitWarned = false;

    struct ReadyEntry
    {
        std::string                 key;
        std::function<void()>       fn;
    };
    std::vector<ReadyEntry> sReady;             // waiting for the first change notification, in the order asked

    void resetInvGuard(bool login_begins)
    {
        sGuardOn = false;
        if (login_begins)
        {
            static LLCachedControl<bool> guard(gSavedSettings, "PlusInvLoginGuard", true);
            sGuardOn = guard;
        }
        sSysAsked = 0;
        sSysScope = false;
        sSysSeen = 0;
        sSysExpected = 0;
        sSysWaitStart = -1.0;
        sSysWaitWarned = false;
        std::vector<ReadyEntry> dropped;
        dropped.swap(sReady);   // dropped, not run; destroyed after the list is empty
    }

    // ---- teleport ----
    bool                sTpActive = false;
    S32                 sTpLast = LLAgent::TELEPORT_NONE;
    F64                 sTpStart = 0.0;
    F64                 sTpArrival = -1.0;      // TELEPORT_START_ARRIVAL seen, or -1
    F32                 sTpLand = -1.f;         // land at the curtain's end, or -1
    bool                sTpEarly = false;
    std::vector<Step>   sTpSteps;

    // ---- far range ----
    bool                sFarArrival = false;    // halved for an arrival, not full again yet

    void finishTeleport(const char* how)
    {
        std::string tail = "PlusFastTeleport ";
        tail += teleportOn() ? "on" : "off";
        if (sTpArrival >= 0.0)
        {
            const F64 now = LLTimer::getTotalSeconds();
            char t[96];
            snprintf(t, sizeof(t), ", curtain %.3f s after the arrival", now - sTpArrival);
            tail += t;
            tail += sTpEarly ? " (on the land)" : " (on TeleportArrivalDelay)";
        }
        if (!teleportScreenShown())
        {
            tail += ", no teleport screen";
        }
        if (sTpLand >= 0.f)
        {
            tail += ", land " + percent(sTpLand);
        }
        writeLine("teleport", how, sTpStart, sTpSteps, tail);
        sTpActive = false;
        sTpArrival = -1.0;
        sTpLand = -1.f;
        sTpEarly = false;
        sTpSteps.clear();
    }
}

bool loginOn()
{
    static LLCachedControl<bool> on(gSavedSettings, "PlusFastLogin", true);
    return on;
}

bool teleportOn()
{
    static LLCachedControl<bool> on(gSavedSettings, "PlusFastTeleport", true);
    return on;
}

bool idleBuildInventoryViews()
{
    static LLCachedControl<bool> on(gSavedSettings, "PlusLoginInvIdleViews", false);
    return on;
}

bool invViewsVerifyOn()
{
    static LLCachedControl<bool> on(gSavedSettings, "PlusInvViewsVerify", false);
    return on;
}

void startMark(const char* label)
{
#if LL_WINDOWS
    static double prev_ms = 0.0;
    FILETIME created, exited, kernel, user, now;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    {
        return;
    }
    GetSystemTimePreciseAsFileTime(&now);  // not the ~15.6 ms tick of GetSystemTimeAsFileTime
    auto to_u64 = [](const FILETIME& f) { return ((U64)f.dwHighDateTime << 32) | f.dwLowDateTime; };
    const double ms = (double)(to_u64(now) - to_u64(created)) / 10000.0;  // 100 ns units
    LL_INFOS("StartTrace") << llformat("%-56s %8.1f ms since process start (+%.1f)", label, ms, ms - prev_ms) << LL_ENDL;
    prev_ms = ms;
#else
    (void)label;
#endif
}

void onStartupState(S32 from, S32 to, const std::string& to_name)
{
    sStateEntered = LLTimer::getTotalSeconds();
    if (to <= STATE_LOGIN_WAIT || to == STATE_LOGIN_CLEANUP || to == STATE_STARTED)
    {
        // STATE_LOGIN_CLEANUP (the login button) and STATE_STARTED (the world): the difference of the two is the
        // time from the button to the world, which counts the work moved out of the wait for the login screen
        // (research/414 §11); the login screen's own time (typing) is not in it
        startMark(to_name.c_str());
    }
    if (to == STATE_LOGIN_CLEANUP || to <= STATE_LOGIN_WAIT)
    {
        // a login attempt begins, or has ended: nothing sent early yet
        sCircuitEarly = false;
        sCircuitSentAt = -1.0;
        resetInvMarks();
        resetInvGuard(to == STATE_LOGIN_CLEANUP);
    }
    if (!timelineOn())
    {
        sLoginActive = false;
        sLoginSteps.clear();
        sCounting = false;
        return;
    }
    const F64 now = LLTimer::getTotalSeconds();
    if (to == STATE_LOGIN_CLEANUP)
    {
        // the login button (or an automatic login): a timeline begins
        if (sLoginActive)
        {
            finishLogin("a new login began");
        }
        sLoginActive = true;
        sLoginStart = now;
        sStarted = -1.0;
        sLoginEarly = false;
        sLoginSteps.clear();
        sLoginSteps.reserve(48);
        sLoginSteps.push_back({now, to_name});
        sCounting = true;   // the inventory counters (resetInvMarks() just cleared them)
        return;
    }
    if (!sLoginActive)
    {
        return;
    }
    if (to <= STATE_LOGIN_WAIT && from > STATE_LOGIN_WAIT)
    {
        // a failed login (or a cancel): back to the login screen
        sLoginSteps.push_back({now, to_name});
        finishLogin("back to the login screen");
        return;
    }
    std::string text = to_name;
    if (to == STATE_WEARABLES_WAIT)
    {
        // the curtain's condition: the land and the avatar at the end of STATE_PRECACHE
        text += " [land " + percent(landFraction(gAgent.getRegion())) + ", avatar ";
        text += isAgentAvatarValid() ? "yes]" : "no]";
    }
    else if (to == STATE_CLEANUP)
    {
        text += " [clothes ";
        text += gAgentWearables.areWearablesLoaded() ? "loaded]" : "still loading]";
    }
    sLoginSteps.push_back({now, std::move(text)});
    if (to == STATE_STARTED)
    {
        sStarted = now;
        if (!sLoginIdleOn)
        {
            sLoginIdleOn = true;
            doOnIdleRepeating(onLoginIdle);
        }
        if (sCounting)
        {
            sCountStarted = now;
            if (!sCountIdleOn)
            {
                sCountIdleOn = true;
                doOnIdleRepeating(onCountersIdle);
            }
        }
    }
}

bool loginCurtainReady(F32 precache_seconds)
{
    if (!loginOn()
        || precache_seconds < MIN_LOGIN_SECONDS
        || gAgent.isFirstLogin()        // initial outfit and gender chooser: upstream's ways
        || !gAgentMovementCompleted
        || !isAgentAvatarValid())
    {
        return false;
    }
    if (landFraction(gAgent.getRegion()) < LAND_READY)
    {
        return false;
    }
    sLoginEarly = true;
    return true;
}

bool skipWearablesWait()
{
    return loginOn() && !gAgent.isFirstLogin() && gAgent.isOutfitChosen();
}

F32 fadeToWorldSeconds()
{
    return loginOn() ? FADE_SECONDS : UPSTREAM_FADE_SECONDS;
}

F32 fadeFromLoginSeconds()
{
    return loginOn() ? FADE_FROM_LOGIN_SECONDS : UPSTREAM_FADE_SECONDS;
}

void onLoginCurtainGone()
{
    if (sLoginActive && sStarted >= 0.0)
    {
        sLoginSteps.push_back({LLTimer::getTotalSeconds(), "curtain gone"});
        finishLogin("curtain gone");
    }
}

void onTeleportFrame(S32 teleport_state)
{
    if (teleport_state == sTpLast)
    {
        return;
    }
    const S32 last = sTpLast;
    sTpLast = teleport_state;
    if (!timelineOn())
    {
        if (sTpActive)
        {
            sTpActive = false;
            sTpSteps.clear();
        }
        return;
    }
    const F64 now = LLTimer::getTotalSeconds();
    const bool beginning = teleport_state == LLAgent::TELEPORT_START
        || teleport_state == LLAgent::TELEPORT_PENDING
        || teleport_state == LLAgent::TELEPORT_LOCAL;
    if (sTpActive && beginning && last == LLAgent::TELEPORT_NONE)
    {
        finishTeleport("no end seen");
    }
    if (!sTpActive)
    {
        if (teleport_state == LLAgent::TELEPORT_NONE)
        {
            return;
        }
        sTpActive = true;
        sTpStart = now;
        sTpArrival = -1.0;
        sTpLand = -1.f;
        sTpEarly = false;
        sTpSteps.clear();
        sTpSteps.reserve(8);
    }
    sTpSteps.push_back({now, LLAgent::teleportStateName(teleport_state)});
    if (teleport_state == LLAgent::TELEPORT_START_ARRIVAL)
    {
        sTpArrival = now;
    }
    else if (teleport_state == LLAgent::TELEPORT_NONE)
    {
        if (sTpArrival >= 0.0)
        {
            sTpLand = landFraction(gAgent.getRegion());
        }
        finishTeleport(last == LLAgent::TELEPORT_ARRIVING ? "curtain gone" : "ended");
    }
}

bool teleportCurtainReady(F32 arrival_seconds)
{
    if (!teleportOn()
        || arrival_seconds < MIN_TELEPORT_SECONDS
        || !isAgentAvatarValid())
    {
        return false;
    }
    if (landFraction(gAgent.getRegion()) < LAND_READY)
    {
        return false;
    }
    sTpEarly = true;
    return true;
}

bool teleportScreenShown()
{
    static LLCachedControl<bool> disabled(gSavedSettings, "PlusDisableTeleportScreens", false);
    return !disabled;
}

void onFarHalved()
{
    sFarArrival = true;
}

void onFarFull()
{
    sFarArrival = false;
}

F32 farStepFraction(bool memory_low)
{
    if (memory_low)
    {
        sFarArrival = false;    // memory coming back always in tenths
    }
    return sFarArrival && teleportOn() ? FAR_STEP : UPSTREAM_FAR_STEP;
}

bool sendCircuitEarly()
{
    static LLCachedControl<bool> early(gSavedSettings, "PlusFastLoginEarlyUCC", false);
    if (sCircuitEarly || !loginOn() || !early)
    {
        return false;
    }
    sCircuitEarly = true;
    sCircuitSentAt = LLTimer::getTotalSeconds();
    if (sLoginActive)
    {
        sLoginSteps.push_back({sCircuitSentAt, "UseCircuitCode sent early"});
    }
    return true;
}

void onCircuitRead()
{
    if (sCircuitSentAt < 0.0)
    {
        return;
    }
    const F64 now = LLTimer::getTotalSeconds();
    if (sLoginActive)
    {
        char t[64];
        snprintf(t, sizeof(t), "circuit first read [UseCircuitCode unread %.3f s]", now - sCircuitSentAt);
        sLoginSteps.push_back({now, t});
    }
    if (timelineOn())
    {
        LL_INFOS("LoginTimeline") << "early UseCircuitCode: " << (F32)(now - sCircuitSentAt)
                                  << " s from its sending to the circuit's first read" << LL_ENDL;
    }
    sCircuitSentAt = -1.0;
}

void presentFromLoop()
{
    sFromLoop = true;
}

bool circuitSentEarly()
{
    return sCircuitEarly;
}

F32 decodeSeconds()
{
    return loginOn() ? DECODE_SECONDS : UPSTREAM_DECODE_SECONDS;
}

void markHttpResponse(F64 body_bytes, F64 curl_body_bytes, bool have_phases, F64 lookup, F64 connect, F64 tls,
    F64 first_byte, F64 total, S32 num_connects)
{
    if (!sLoginActive)
    {
        return;
    }
    char t[288];
    int n = snprintf(t, sizeof(t), "login response received [body %.0f B", body_bytes);
    if (n > 0 && n < (int)sizeof(t))
    {
        if (curl_body_bytes >= 0.0)
        {
            n += snprintf(t + n, sizeof(t) - n, ", curl body %.0f B", curl_body_bytes);
        }
        else
        {
            n += snprintf(t + n, sizeof(t) - n, ", curl body n/a");
        }
    }
    if (have_phases && n > 0 && n < (int)sizeof(t))
    {
        snprintf(t + n, sizeof(t) - n, "; lookup %.3f connect %.3f tls %.3f first byte %.3f total %.3f s; %s]",
            lookup, connect, tls, first_byte, total,
            num_connects == 0 ? "connection reused" : (num_connects > 0 ? "new connection" : "connection n/a"));
    }
    else if (n > 0 && n < (int)sizeof(t))
    {
        snprintf(t + n, sizeof(t) - n, "; times n/a]");
    }
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), t});
}

void markHttpFailed(const std::string& status)
{
    if (!sLoginActive)
    {
        return;
    }
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), "login request failed [" + status + "]"});
}

void markParsed(F64 seconds, bool ok)
{
    if (!sLoginActive)
    {
        return;
    }
    char t[64];
    snprintf(t, sizeof(t), "login response parsed [%.3f s, %s]", seconds, ok ? "ok" : "failed");
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), t});
}

void markResponseProcessed(F64 seconds)
{
    if (!sLoginActive)
    {
        return;
    }
    char t[64];
    snprintf(t, sizeof(t), "login response processed [%.3f s]", seconds);
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), t});
}

void markInvSkeleton(F32 lib_wait, F32 lib_main, F32 agent_wait, F32 agent_main, S32 folders, S32 items)
{
    if (!sLoginActive)
    {
        return;
    }
    char t[160];
    int n = snprintf(t, sizeof(t), "inventory skeleton [lib wait %.3f main %.3f, agent wait %.3f main %.3f; ",
        lib_wait, lib_main, agent_wait, agent_main);
    if (n > 0 && n < (int)sizeof(t))
    {
        if (folders >= 0 && items >= 0)
        {
            snprintf(t + n, sizeof(t) - n, "folders %d, items %d]", folders, items);
        }
        else
        {
            snprintf(t + n, sizeof(t) - n, "folders and items n/a]");
        }
    }
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), t});
}

void markInvParentChild(F64 seconds, bool usable)
{
    if (!sLoginActive)
    {
        return;
    }
    char t[64];
    snprintf(t, sizeof(t), "inventory parent-child map [%.3f s, usable %s]", seconds, usable ? "yes" : "no");
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), t});
}

void markInvSysFolders()
{
    if (!sLoginActive)
    {
        return;
    }
    const F64 now = LLTimer::getTotalSeconds();
    char t[64];
    snprintf(t, sizeof(t), "system folders ready [after %.3f s]", now - sStateEntered);
    sLoginSteps.push_back({now, t});
}

void markInvNotified()
{
    sInvNotified = true;
}

void markInvCallbacks(F64 notify_s, F64 window_s)
{
    if (!sLoginActive)
    {
        return;
    }
    char t[96];
    snprintf(t, sizeof(t), "inventory callbacks [notify %.3f s, inventory window %.3f s]", notify_s, window_s);
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), t});
}

namespace
{
    // only the fixed names of the three main panels are written; any other is "other". Told by the name
    // alone: another panel with one of these names (the marketplace listings window's "All Items") counts too.
    const char* panelShownName(const std::string& panel_name, S32& index)
    {
        index = 3;
        if (panel_name == "All Items")
        {
            index = 0;
            return "All Items";
        }
        if (panel_name == "Recent Items")
        {
            index = 1;
            return "Recent Items";
        }
        if (panel_name == "Worn Items")
        {
            index = 2;
            return "Worn Items";
        }
        return "other";
    }
}

void markInvPanelInitialized(const std::string& panel_name)
{
    if (!sLoginActive && !sCounting)
    {
        return;
    }
    S32 index;
    const char* shown = panelShownName(panel_name, index);
    const F64 now = LLTimer::getTotalSeconds();
    if (sCounting && index < 3 && sPanelTime[index] < 0.0)
    {
        sPanelTime[index] = now;    // for the counters line, which comes after the timeline has closed
    }
    if (!sLoginActive || sPanelSeen[index])
    {
        return;
    }
    sPanelSeen[index] = true;
    sLoginSteps.push_back({now, std::string("inventory panel initialized [") + shown + "]"});
}

void markInvPanelDropped(S32 ids)
{
    if (!sCounting || ids <= 0)
    {
        return;
    }
    ++sDropCalls;
    sDropIds += ids;
}

void markInvPanelKept(S32 ids)
{
    if (!sCounting || ids <= 0)
    {
        return;
    }
    ++sKeptCalls;
    sKeptIds += ids;
}

void markInvPanelReplayed(S32 n)
{
    if (sCounting && n > 0)
    {
        sReplayed += n;
    }
}

void markInvViewsVerify(const std::string& panel_name, S32 checked, S32 mismatched)
{
    S32 index;
    const char* shown = panelShownName(panel_name, index);
    LL_INFOS("LoginTimeline") << "inventory views verify [" << shown << ": folders checked " << checked
        << ", child count differs " << mismatched << "]" << LL_ENDL;
}

void markInvCreateWhileUnusable(S32 type, bool from_ensure)
{
    if (!sCounting)
    {
        return;
    }
    if (from_ensure)
    {
        ++sUnusableEnsure;
    }
    else
    {
        ++sUnusableCreate;
    }
    if (type >= 0 && type < 64)
    {
        sUnusableTypes |= U64(1) << type;
    }
    else if (type == -1)
    {
        sUnusableNone = true;
    }
    else
    {
        sUnusableOther = true;
    }
}

void markFriendSync()
{
    if (!sCounting)
    {
        return;
    }
    if (++sFriendSyncCalls > 3 || !sLoginActive)
    {
        return;
    }
    std::string t = "friend folders sync [state " + LLStartUp::getStartupStateString();
    t += gInventory.isInventoryUsable() ? ", usable yes" : ", usable no";
    t += sInvNotified ? ", notified yes]" : ", notified no]";
    sLoginSteps.push_back({LLTimer::getTotalSeconds(), std::move(t)});
}

void markFriendFolderEnsure(bool usable)
{
    if (!sLoginActive || sFriendEnsureSeen)
    {
        return;
    }
    sFriendEnsureSeen = true;
    sLoginSteps.push_back({LLTimer::getTotalSeconds(),
        usable ? "friend folder ensure [usable yes]" : "friend folder ensure [usable no]"});
}

void markCreateItemSent(bool parent_null)
{
    if (!sCounting)
    {
        return;
    }
    ++sCreateSent;
    if (parent_null)
    {
        ++sCreateParentNull;
        if (sFirstParentNull < 0.0)
        {
            sFirstParentNull = LLTimer::getTotalSeconds();
        }
    }
}

void markServerAlert(const std::string& name, bool info_path)
{
    if (name != "CantCreateRequestedInv" && name != "CantCreateRequestedInvFolder")
    {
        return;
    }
    if (sCounting)
    {
        if (info_path)
        {
            ++sAlertsInfo;
        }
        else
        {
            ++sAlertsOld;
        }
    }
    if (sLoginActive && sAlertSteps < 3)
    {
        ++sAlertSteps;
        // name is one of the two fixed strings above
        sLoginSteps.push_back({LLTimer::getTotalSeconds(),
            "server alert [" + name + (info_path ? ", info path]" : ", alert path]")});
    }
}

bool invNotifyDone()
{
    return !sGuardOn || sInvNotified;
}

void whenInventoryReady(const char* key, std::function<void()> fn)
{
    if (invNotifyDone())
    {
        fn();
        return;
    }
    for (const ReadyEntry& e : sReady)
    {
        if (e.key == key)
        {
            return;     // asked already: once, so two of them do not make two folders
        }
    }
    sReady.push_back({key, std::move(fn)});
}

void flushInventoryReady()
{
    std::vector<ReadyEntry> run;
    run.swap(sReady);   // what fn asks for meanwhile is run at once (invNotifyDone() is true here), never queued
    if (!LLApp::isRunning())
    {
        return;
    }
    for (ReadyEntry& e : run)
    {
        e.fn();
    }
}

void onSystemFoldersWait(S32 pending)
{
    if (!sGuardOn || sSysWaitWarned)
    {
        return;
    }
    const F64 now = LLTimer::getTotalSeconds();
    if (sSysWaitStart < 0.0)
    {
        sSysWaitStart = now;
    }
    else if (now - sSysWaitStart >= SYSTEM_FOLDERS_WARN_SECONDS)
    {
        sSysWaitWarned = true;
        std::string types;   // the type numbers of the ones not counted (numbers only)
        for (S32 type = 0; type < 64; ++type)
        {
            if (sSysAsked & (U64(1) << type))
            {
                types += types.empty() ? "" : ",";
                types += std::to_string(type);
            }
        }
        LL_WARNS("Inventory") << "The login has waited " << (S32)(now - sSysWaitStart)
                              << " s for the system folders (still waiting; counter " << pending
                              << ", types not counted: " << (types.empty() ? "none" : types) << ")" << LL_ENDL;
    }
}

SystemFoldersScope::SystemFoldersScope(S32 expected)
{
    sSysScope = sGuardOn;
    sSysSeen = 0;
    sSysExpected = expected;
}

SystemFoldersScope::~SystemFoldersScope()
{
    if (sSysScope)
    {
        S32 seen = 0;
        for (U64 bits = sSysSeen; bits; bits &= bits - 1)
        {
            ++seen;
        }
        if (seen != sSysExpected)
        {
            LL_WARNS("Inventory") << "The login asked for " << seen << " different system folder types, counter "
                                  << sSysExpected << " (the counting by type may be off)" << LL_ENDL;
        }
    }
    sSysScope = false;
}

void systemFolderAsked(S32 type)
{
    if (sSysScope && type >= 0 && type < 64)
    {
        sSysAsked |= U64(1) << type;
        sSysSeen |= U64(1) << type;
    }

}

S32 systemFolderDone(S32 type)
{
    if (!sGuardOn)
    {
        return 1;
    }
    if (type < 0 || type >= 64 || !(sSysAsked & (U64(1) << type)))
    {
        return 0;
    }
    sSysAsked &= ~(U64(1) << type);
    return 1;
}

void startupFrameBegin()
{
    sFrameBegin = LLTimer::getTotalSeconds();
}

bool chain(S32 next)
{
    if (!loginOn() || LLStartUp::getStartupState() != next || LLApp::isExiting())
    {
        return false;
    }
    const F64 now = LLTimer::getTotalSeconds();
    return now - sFrameBegin < CHAIN_SECONDS;
}

bool skipStartupPresent()
{
    if (!loginOn())
    {
        return false;
    }
    const bool from_loop = sFromLoop;
    sFromLoop = false;
    const EStartupState state = LLStartUp::getStartupState();
    if (from_loop)
    {
        sLastPresent = LLTimer::getTotalSeconds();
        return false;   // the main loop's own: it keeps the loop to the display's pace
    }
    if (state <= STATE_LOGIN_WAIT || state >= STATE_STARTED)
    {
        return false;   // the login screen itself, and the world, as upstream
    }
    const F64 now = LLTimer::getTotalSeconds();
    if (now - sLastPresent < 1.0 / PRESENT_FPS && now >= sLastPresent)
    {
        return true;
    }
    sLastPresent = now;
    return false;
}
}
