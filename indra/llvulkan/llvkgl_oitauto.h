/**
 * @file llvkgl_oitauto.h
 * @brief Auto OIT (RenderOITMode 3, research/418): when the sessions are full and when they are hybrid.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Charis Viewer Source Code
 * Copyright (C) 2026, Charis Viewer contributors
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

#ifndef LL_LLVKGL_OITAUTO_H
#define LL_LLVKGL_OITAUTO_H

// Pure: no Vulkan, no clock, no locks (the caller holds sLock and gives the time), so the selftest
// (tools/selftest/sim/sim_oit_auto.cpp) compiles this very file. U32, U64 and F64 come from the includer.
//
// The state machine (research/418 section 5): full -> hybrid when the node count read back (2 frames late)
// nears what the buffer can grow to (the reach), hybrid -> full when a count of what full would need (the
// probe) has stayed far enough below it for a hold time. One sample is one session's read-back entry.

namespace llvkgl
{
    // What a session's sample says, fixed when it began (oit_begin): a full session of auto OIT (its count
    // is what full needs), a hybrid session auto chose (the count plus the probe is an estimate of that), or
    // no use (the user's hybrid, env var, a snapshot's full OIT, a session thrown away).
    enum class OITAutoKind { None, Full, Probe };
    // Why it went hybrid. Stuck: the buffer does not grow (it stays at the capacity). (A snapshot that runs
    // out at the largest size draws again in hybrid for itself: oit_snapshot_check, not a fall.)
    enum class OITAutoCause { None, Limit, Forecast, Stuck };
    enum class OITAutoAction { None, Fell, Returned };

    // Percentages of the reach: the node count that is too many for full (Limit), the same two frames ahead
    // (Forecast), and the estimate below which full fits again (Return).
    constexpr U64 OIT_AUTO_LIMIT_PERCENT = 85;
    constexpr U64 OIT_AUTO_FORECAST_PERCENT = 95;
    constexpr U64 OIT_AUTO_RETURN_PERCENT = 50;
    constexpr U64 OIT_AUTO_FORECAST_FRAMES = 2;     // the read-back delay the forecast looks ahead by
    constexpr U32 OIT_AUTO_STUCK_SAMPLES = 4;       // full samples in a row past the capacity (a growth takes 2)
    constexpr U64 OIT_AUTO_PROBE_PIXELS = 64;       // the probe counts one pixel in this many (one in 8 by 8)
    constexpr F64 OIT_AUTO_HOLD_MIN_SECONDS = 5.0;
    constexpr F64 OIT_AUTO_HOLD_MAX_SECONDS = 60.0;
    constexpr F64 OIT_AUTO_QUICK_FALL_SECONDS = 30.0;   // a fall this soon after a return doubles the hold
    constexpr F64 OIT_AUTO_CALM_SECONDS = 120.0;        // this long in full since the last return, the hold is back to the minimum
    constexpr F64 OIT_AUTO_GAP_MAX_SECONDS = 1.0;       // a gap between two light samples longer than this (no samples at all: underwater,
                                                        // minimised, the login screen) is not counted into the spell

    struct OITAutoSample
    {
        OITAutoKind kind = OITAutoKind::None;
        U64 count = 0;          // the session's node count (it counts on past the capacity)
        U64 capacity = 0;       // the node capacity the session had
        U64 probe = 0;          // Probe: the probe's count (the world's alpha fragments at one pixel in OIT_AUTO_PROBE_PIXELS)
        U64 pixels = 0;         // the session's target size
        U64 reach = 0;          // the most nodes the buffer can grow to at that size (oit_auto_reach)
    };

    struct OITAutoState
    {
        bool hybrid = false;                    // the sessions are hybrid now (the caller's judgement, read by the alpha pool)
        OITAutoCause cause = OITAutoCause::None;    // while hybrid: why
        // The light spell (hybrid): the estimate has been at most the return line since the spell began. Its length
        // is the sum of the gaps between consecutive samples that were light and used; a gap with a sample that is
        // no use in it (the caller clears light_last: oit_auto_sample, oit_snapshot_check), one longer than
        // OIT_AUTO_GAP_MAX_SECONDS, or none (light_last < 0), adds nothing, and does not end the spell either.
        bool light_active = false;              // a spell is on (the first light sample since the last heavy one, fall or return)
        F64 light_accum = 0.0;                  // seconds of the spell so far
        F64 light_last = -1.0;                  // seconds; the time of the last sample if it was light and used; else < 0
        F64 hold = OIT_AUTO_HOLD_MIN_SECONDS;   // seconds the estimate must stay low to return
        F64 last_fall = -1.0;                   // seconds; < 0: none
        F64 last_return = -1.0;
        U64 prev_estimate = 0;                  // the last full sample's nodes ...
        U64 prev_pixels = 0;                    // ... and its size (0: none to compare with)
        U32 overflow_streak = 0;                // full samples in a row with count past the capacity
        // For the report only (the caller zeroes the counts when it reports).
        U32 falls = 0;
        U32 returns = 0;
        U64 last_estimate = 0;
        U64 last_reach = 0;
        U64 last_limit = 0;                     // the nodes the return line is a half of (oit_auto_return_limit), as of the last sample
                                                // used (set by a fall too, so the report right after one shows its line)
    };

    // The nodes the buffer can come to for a session this big: GROW_LAYERS per pixel, at most max_nodes.
    inline U64 oit_auto_reach(U64 pixels, U32 grow_layers, U64 max_nodes)
    {
        const U64 wide = pixels * grow_layers;
        return wide < max_nodes ? wide : max_nodes;
    }

    // What full OIT would have needed: its own count, or for a hybrid session its count (the avatars and the
    // pixels that have avatar nodes) plus the probe's share of the world's alpha everywhere else.
    inline U64 oit_auto_estimate(const OITAutoSample& s)
    {
        return s.kind == OITAutoKind::Probe ? s.count + OIT_AUTO_PROBE_PIXELS * s.probe : s.count;
    }

    // What the judgement carries from one sample to the next, dropped at every change of state (not the hold, the
    // times of the last fall and return, nor the report's counts).
    inline void oit_auto_forget_samples(OITAutoState& st)
    {
        st.light_active = false;
        st.light_accum = 0.0;
        st.light_last = -1.0;
        st.prev_estimate = st.prev_pixels = 0;
        st.overflow_streak = 0;
    }

    // The nodes the return line is a share of (OIT_AUTO_RETURN_PERCENT): the reach, or, after a fall because the
    // buffer would not grow, what it holds.
    inline U64 oit_auto_return_limit(OITAutoCause cause, U64 capacity, U64 reach)
    {
        return cause == OITAutoCause::Stuck && capacity < reach ? capacity : reach;
    }

    // Back to the start: full, the shortest hold, nothing remembered (the report's counts stay).
    inline void oit_auto_reset(OITAutoState& st)
    {
        st.hybrid = false;
        st.cause = OITAutoCause::None;
        oit_auto_forget_samples(st);
        st.hold = OIT_AUTO_HOLD_MIN_SECONDS;
        st.last_fall = st.last_return = -1.0;
    }

    // Full -> hybrid. A fall soon after a return doubles
    // the hold, so a scene on the line does not go back and forth.
    inline void oit_auto_fall(OITAutoState& st, OITAutoCause cause, F64 now)
    {
        if (st.last_return >= 0.0 && now - st.last_return <= OIT_AUTO_QUICK_FALL_SECONDS)
        {
            st.hold = st.hold * 2.0 < OIT_AUTO_HOLD_MAX_SECONDS ? st.hold * 2.0 : OIT_AUTO_HOLD_MAX_SECONDS;
        }
        st.hybrid = true;
        st.cause = cause;
        oit_auto_forget_samples(st);
        st.last_fall = now;
        ++st.falls;
    }

    // One read-back entry. now: seconds on a clock that never goes back and is not below 0. A sample whose kind
    // is not the state's (it began before the last change, or is not for auto) or that has no size is no use: the
    // state, the light spell and the hold stay as they are, except that the gap it lies in is not counted into
    // the spell (light_last).
    inline OITAutoAction oit_auto_step(OITAutoState& st, const OITAutoSample& s, F64 now)
    {
        if (s.kind == OITAutoKind::None || s.reach == 0 || s.pixels == 0 ||
            (s.kind == OITAutoKind::Probe) != st.hybrid)
        {
            st.light_last = -1.0;
            return OITAutoAction::None;
        }
        const U64 estimate = oit_auto_estimate(s);
        st.last_estimate = estimate;
        st.last_reach = s.reach;
        if (!st.hybrid)
        {
            if (st.hold > OIT_AUTO_HOLD_MIN_SECONDS && st.last_return >= 0.0 && now - st.last_return >= OIT_AUTO_CALM_SECONDS)
            {
                st.hold = OIT_AUTO_HOLD_MIN_SECONDS;
            }
            st.overflow_streak = s.count > s.capacity ? st.overflow_streak + 1 : 0;
            OITAutoCause cause = OITAutoCause::None;
            if (estimate * 100 > s.reach * OIT_AUTO_LIMIT_PERCENT)
            {
                cause = OITAutoCause::Limit;
            }
            else if (st.prev_pixels == s.pixels)
            {
                const U64 rise = estimate > st.prev_estimate ? estimate - st.prev_estimate : 0;
                if ((estimate + OIT_AUTO_FORECAST_FRAMES * rise) * 100 > s.reach * OIT_AUTO_FORECAST_PERCENT)
                {
                    cause = OITAutoCause::Forecast;
                }
            }
            if (cause == OITAutoCause::None && st.overflow_streak >= OIT_AUTO_STUCK_SAMPLES)
            {
                cause = OITAutoCause::Stuck;
            }
            if (cause != OITAutoCause::None)
            {
                st.last_limit = oit_auto_return_limit(cause, s.capacity, s.reach);
                oit_auto_fall(st, cause, now);
                return OITAutoAction::Fell;
            }
            st.prev_estimate = estimate;
            st.prev_pixels = s.pixels;
            return OITAutoAction::None;
        }
        // Hybrid: a heavy sample ends the spell, a light one adds the gap since the light, used sample before it.
        const U64 limit = oit_auto_return_limit(st.cause, s.capacity, s.reach);
        st.last_limit = limit;
        if (estimate * 100 > limit * OIT_AUTO_RETURN_PERCENT)
        {
            oit_auto_forget_samples(st);
            return OITAutoAction::None;
        }
        if (!st.light_active)
        {
            st.light_active = true;
            st.light_accum = 0.0;
        }
        else if (st.light_last >= 0.0 && now - st.light_last <= OIT_AUTO_GAP_MAX_SECONDS)
        {
            st.light_accum += now - st.light_last;
        }
        st.light_last = now;
        if (st.light_accum < st.hold)
        {
            return OITAutoAction::None;
        }
        st.hybrid = false;
        st.cause = OITAutoCause::None;
        oit_auto_forget_samples(st);
        st.last_return = now;
        ++st.returns;
        return OITAutoAction::Returned;
    }
}

#endif // LL_LLVKGL_OITAUTO_H
