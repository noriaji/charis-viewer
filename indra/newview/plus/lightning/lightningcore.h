/**
 * @file lightningcore.h
 * @brief The lightning scheduler's decisions, with no viewer types (research/401): when the next
 *        stroke comes, where, how far, how strong, the flash it makes and the thunder it queues.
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

#ifndef PLUS_LIGHTNINGCORE_H
#define PLUS_LIGHTNINGCORE_H

// Header only, plain C++ (tested stand-alone by lightning_test.cpp). Times are seconds of the world's
// clock (plus::freeze::worldSeconds()), F64 as double. Main thread only; no allocation after construction.
//
// State (research/401, "state table"):
//   Off       conditions not met (setting off, frozen, photo mode ...) or the held rain level is below 2
//   Armed     the next stroke's time is drawn
//   Flashing  a train of pulses is playing (under MAX_TRAIN_SECONDS = 0.7 s)
// Off -> Armed: held rain level >= 2 and allowed. Armed -> Flashing: its time comes. Flashing -> Armed: the
// train ends (the next time is drawn, at least MIN_GAP_SECONDS after it). Armed -> Off: the held level falls
// below 2, or not allowed (a train playing is cut at once when not allowed; when only the level falls it plays
// out first). The thunder queue is left alone by all of that: only reset() (a teleport, logout) and the setting
// being 0 (mode < 1) empty it; thunder far past its time is dropped when it is asked for (popDueThunder).
// The rain level is held: a new raw level has to stand for HOLD_SECONDS before the core follows it.

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace plus::lightning::core
{
    constexpr int    MIN_RAIN_LEVEL = 2;            // 1 (drizzle) gives none
    constexpr double HOLD_SECONDS = 5.0;            // the rain level's hysteresis
    constexpr double MIN_GAP_SECONDS = 1.0;         // from a train's end to the next stroke (<= 3 flashes per second)
    constexpr double STALE_SECONDS = 2.0;           // a stroke later than this when looked at (no ticks) is not played
    constexpr double SOUND_SPEED = 340.0;           // m/s
    constexpr double MAX_THUNDER_DELAY = 20.0;      // s
    constexpr float  MIN_DISTANCE = 500.f;          // m
    constexpr float  MAX_DISTANCE = 8000.f;         // m
    constexpr float  NEAR_DISTANCE = 2000.f;        // m: under it a stroke makes a train of 2 - 3 pulses
    constexpr std::size_t QUEUE_MAX = 8;            // thunder waiting; one more is dropped
    constexpr int    MAX_PULSES = 3;
    constexpr double MAX_TRAIN_SECONDS = 0.7;       // a train is under this by construction (3 pulses: at most 0.66)
    constexpr double THUNDER_STALE_SECONDS = 3.0;   // thunder this long past its time is dropped, not played late

    enum class State { Off, Armed, Flashing };

    struct Pulse
    {
        float start = 0.f;      // s from the stroke's time
        float length = 0.f;     // s
        float peak = 0.f;       // 0 - 1
    };

    struct Thunder
    {
        double due = 0.0;       // world seconds: the stroke's time + distance / SOUND_SPEED (at most 20 s)
        float  azimuth = 0.f;   // rad, 0 east, counter-clockwise (towards north), as atan2(y, x) of the world's axes
        float  distance = 0.f;  // m
        float  strength = 0.f;  // 0 - 1
    };

    // The PlusLightning modes: 1 distant only, 2 standard, 3 fierce.
    // The mean time between strokes (s) by the held rain level and the mode; 0: none.
    inline double meanSeconds(int level, int mode)
    {
        if (mode < 1 || level < MIN_RAIN_LEVEL)
        {
            return 0.0;
        }
        const double base = level >= 3 ? 25.0 : 90.0;
        return mode == 1 ? base * 1.6 : (mode >= 3 ? base * 0.5 : base);
    }

    // The share of the strokes that may fall near (under NEAR_DISTANCE) by the mode.
    inline float nearShare(int mode)
    {
        return mode <= 1 ? 0.f : (mode == 2 ? 0.25f : 0.6f);
    }

    // xorshift32: small, no state but one word, the same on every platform (the test relies on it)
    class Rng
    {
    public:
        explicit Rng(std::uint32_t seed = 0x2545F491u) { reseed(seed); }
        void reseed(std::uint32_t seed) { mState = seed ? seed : 0x2545F491u; }
        // [0, 1)
        float uniform()
        {
            mState ^= mState << 13;
            mState ^= mState >> 17;
            mState ^= mState << 5;
            return (float)(mState >> 8) * (1.f / 16777216.f);
        }
    private:
        std::uint32_t mState = 1;
    };

    // One pulse's brightness at x s after its start: a quick rise (a fifth of it), then a squared fall
    inline float pulseLevel(const Pulse& pulse, float x)
    {
        if (!(pulse.length > 0.f) || x < 0.f || x >= pulse.length)
        {
            return 0.f;
        }
        const float attack = 0.2f * pulse.length;
        if (x < attack)
        {
            const float t = x / attack;
            return pulse.peak * t * t * (3.f - 2.f * t);
        }
        const float f = 1.f - (x - attack) / (pulse.length - attack);
        return pulse.peak * f * f;
    }

    class Core
    {
    public:
        explicit Core(std::uint32_t seed = 0x2545F491u) : mRng(seed) {}

        void seed(std::uint32_t seed) { mRng.reseed(seed); }

        // A teleport or the logout: everything goes, the thunder queue too. The rain level is held from
        // scratch (HOLD_SECONDS before a stroke can come in the new place).
        void reset()
        {
            mState = State::Off;
            mHeld = 0;
            mCandidate = -1;
            mPulseCount = 0;
            mQueueCount = 0;
        }

        // Every frame (cheap; no allocation). allowed: false for what must stop it now (the setting off, frozen,
        // photo mode and the poser unless asked ...). mode: PlusLightning (0 off). rain: the raw rain level 0 - 3
        // (snow: 0).
        void update(double now, bool allowed, int mode, int rain)
        {
            if (mode < 1)
            {
                mQueueCount = 0;        // the setting is off: no thunder either, whoever reads the queue
            }
            if (!allowed || mode < 1)
            {
                mState = State::Off;
                mPulseCount = 0;
                mCandidate = -1;
                return;
            }
            followRain(now, rain);

            switch (mState)
            {
            case State::Off:
                if (mHeld >= MIN_RAIN_LEVEL)
                {
                    arm(now, now, mode);
                }
                break;
            case State::Armed:
                if (mHeld < MIN_RAIN_LEVEL)
                {
                    mState = State::Off;
                }
                else if (mArmedKey != key(mHeld, mode))
                {
                    arm(now, now, mode);        // the rate changed: Poisson, so drawing again from now is exact
                }
                else if (now >= mNext)
                {
                    if (now > mNext + STALE_SECONDS)
                    {
                        arm(now, now, mode);    // not looked at for a while: no late stroke
                    }
                    else
                    {
                        strike(mNext, mode);
                    }
                }
                break;
            case State::Flashing:
                if (now >= mStart + mTrainSeconds)
                {
                    arm(now, mStart + mTrainSeconds + MIN_GAP_SECONDS, mode);
                }
                break;
            }
        }

        // The flash's brightness at `now` (0 - 1; the pulses' peaks), 0 outside a train
        float flash(double now) const
        {
            if (mState != State::Flashing)
            {
                return 0.f;
            }
            const float x = (float)(now - mStart);
            float level = 0.f;
            for (int i = 0; i < mPulseCount; ++i)
            {
                const float l = pulseLevel(mPulses[i], x - mPulses[i].start);
                level = l > level ? l : level;
            }
            return level;
        }

        State  state() const { return mState; }
        int    heldRain() const { return mHeld; }
        double nextTime() const { return mNext; }
        double strokeTime() const { return mStart; }
        float  azimuth() const { return mAzimuth; }
        float  distance() const { return mDistance; }
        float  strength() const { return mStrength; }
        int    pulseCount() const { return mPulseCount; }
        const Pulse& pulse(int i) const { return mPulses[i]; }
        double trainSeconds() const { return mTrainSeconds; }

        // The thunder queue, soonest due first. For plus/rainaudio's lightning branch (research/401): it takes
        // what is due and plays it, or drops it (mute); the queue only grows with strokes.
        std::size_t thunderCount() const { return mQueueCount; }
        const Thunder& thunderAt(std::size_t i) const { return mQueue[i]; }
        bool popDueThunder(double now, Thunder& out)
        {
            // what is long past its time (a long frame, a frozen clock's end) is dropped: not a crowd at once
            while (mQueueCount > 0 && mQueue[0].due < now - THUNDER_STALE_SECONDS)
            {
                dropFront();
            }
            if (mQueueCount == 0 || mQueue[0].due > now)
            {
                return false;
            }
            out = mQueue[0];
            dropFront();
            return true;
        }

    private:
        void dropFront()
        {
            for (std::size_t i = 1; i < mQueueCount; ++i)
            {
                mQueue[i - 1] = mQueue[i];
            }
            --mQueueCount;
        }

        static int key(int level, int mode) { return (level >= 3 ? 3 : level) * 8 + (mode > 3 ? 3 : mode); }

        void followRain(double now, int rain)
        {
            rain = rain < 0 ? 0 : (rain > 3 ? 3 : rain);
            if (mCandidate != rain || now < mCandidateSince)
            {
                mCandidate = rain;
                mCandidateSince = now;
            }
            if (mHeld != mCandidate && now - mCandidateSince >= HOLD_SECONDS)
            {
                mHeld = mCandidate;
            }
        }

        // Draws the next stroke's time: base (not before it) plus an exponential wait
        void arm(double now, double base, int mode)
        {
            const double mean = meanSeconds(mHeld, mode);
            if (!(mean > 0.0))
            {
                mState = State::Off;
                return;
            }
            double wait = -mean * std::log(1.0 - (double)mRng.uniform());
            wait = wait < MIN_GAP_SECONDS ? MIN_GAP_SECONDS : (wait > 6.0 * mean ? 6.0 * mean : wait);
            mNext = (base > now ? base : now) + wait;
            mArmedKey = key(mHeld, mode);
            mState = State::Armed;
        }

        float pickDistance(int mode)
        {
            const float ratio = MAX_DISTANCE / MIN_DISTANCE;
            for (int tries = 0; tries < 6; ++tries)
            {
                const float d = MIN_DISTANCE * std::pow(ratio, mRng.uniform());     // log-uniform
                if (d >= NEAR_DISTANCE)
                {
                    return d;
                }
                if (mode >= 2 && mRng.uniform() < nearShare(mode))
                {
                    return d;
                }
            }
            // far only (mode 1), or the near ones kept being turned down: log-uniform over the far range
            return NEAR_DISTANCE * std::pow(MAX_DISTANCE / NEAR_DISTANCE, mRng.uniform());
        }

        void strike(double at, int mode)
        {
            mStart = at;
            mDistance = pickDistance(mode);
            mAzimuth = mRng.uniform() * 6.2831853f;
            const float x = std::log(mDistance / MIN_DISTANCE) / std::log(MAX_DISTANCE / MIN_DISTANCE);    // 0 near, 1 far
            mStrength = (1.f - 0.7f * x) * (0.8f + 0.2f * mRng.uniform());

            // a near stroke flickers (2 - 3 pulses of 40 - 120 ms, 60 - 150 ms apart); a far one is one soft sheet
            double t = 0.0;
            if (mDistance < NEAR_DISTANCE)
            {
                mPulseCount = mRng.uniform() < 0.4f ? 3 : 2;
                for (int i = 0; i < mPulseCount; ++i)
                {
                    const float length = 0.04f + 0.08f * mRng.uniform();
                    mPulses[i] = { (float)t, length, i == 0 ? mStrength : mStrength * (0.6f + 0.3f * mRng.uniform()) };
                    t += length + 0.06 + 0.09 * mRng.uniform();
                }
                // the train ends with its last pulse (the gap after it is not part of it)
                t = mPulses[mPulseCount - 1].start + mPulses[mPulseCount - 1].length;
            }
            else
            {
                mPulseCount = 1;
                const float length = 0.10f + 0.15f * mRng.uniform();
                mPulses[0] = { 0.f, length, mStrength };
                t = length;
            }
            mTrainSeconds = t;

            double delay = (double)mDistance / SOUND_SPEED;
            delay = delay > MAX_THUNDER_DELAY ? MAX_THUNDER_DELAY : delay;
            queueThunder({ at + delay, mAzimuth, mDistance, mStrength });
            mState = State::Flashing;
        }

        void queueThunder(const Thunder& thunder)
        {
            if (mQueueCount >= QUEUE_MAX)
            {
                return;
            }
            std::size_t i = mQueueCount++;
            while (i > 0 && mQueue[i - 1].due > thunder.due)
            {
                mQueue[i] = mQueue[i - 1];
                --i;
            }
            mQueue[i] = thunder;
        }

        Rng     mRng;
        State   mState = State::Off;
        int     mHeld = 0;                  // the rain level the core follows (held HOLD_SECONDS)
        int     mCandidate = -1;
        double  mCandidateSince = 0.0;
        int     mArmedKey = -1;
        double  mNext = 0.0;                // Armed: the next stroke's time
        double  mStart = 0.0;               // the last stroke's time
        double  mTrainSeconds = 0.0;
        float   mAzimuth = 0.f;
        float   mDistance = 0.f;
        float   mStrength = 0.f;
        int     mPulseCount = 0;
        Pulse   mPulses[MAX_PULSES];
        Thunder mQueue[QUEUE_MAX];
        std::size_t mQueueCount = 0;
    };
}

#endif // PLUS_LIGHTNINGCORE_H
