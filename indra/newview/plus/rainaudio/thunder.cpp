/**
 * @file thunder.cpp
 * @brief The thunder's sound: what plus::lightning queued, played on OpenAL sources of its own, placed in the
 *        stroke's direction, dulled by walls (the rain probe's rays) and by water.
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

// The design is research/401 ("thunder"). A stroke close by (under 2 km) is a crack and a roll together, a
// far one a growl. The source sits 100 m from the ear towards the stroke (the source has no roll-off of its
// own: the loudness for the distance is worked out here). Walls: the same rays as the rain's (a Probe of its
// own while the rain sound is not running, cast only while thunder sounds, all 20 at once at the first; while
// the rain sound runs its result is borrowed, so the rays are cast once) say how closed the place is; closed
// places lose the highs and 3 to 6 dB, less so when an opening looks towards the stroke. Water: a strong
// low-pass. All on the main thread; the worker only makes the clips.
//
// The states, as a table (a thunder is a one-shot: there is no fade state, it ends with its clip):
//   no bank      PlusLightning > 0, a stroke queued, not muted, no teleport  -> the worker starts (Making)
//                muted or in a teleport                    -> no worker; due strokes are taken from the queue and dropped
//   Making       the worker is done                        -> Ready (buffers made, sources made); due strokes wait meanwhile
//   Ready        a stroke is due, not muted                -> a strike is playing (up to 3 at once, each quieter for the others)
//                a stroke is due, muted / no free strike   -> it is taken from the queue and dropped
//   strike       its sources stop (the clip ended, or turned down to nothing by a teleport, muting, the setting 0)  -> free
//                (a long gap between calls only has the walls looked at again; the clip plays on)
//   frozen world nothing is taken from the queue; what sounds plays on
//   teleport / PlusLightning 0 / muted: what sounds is turned down over 0.15 s and then stopped; new strokes are dropped
//   Failed       the buffers could not be made             -> no sound until the audio context changes, or until
//                PlusLightning 0 drops the bank (None; the next stroke makes it again)
// PlusLightning 0 releases everything held (sources, buffers, the worker); a changed context forgets all
// (the objects went with the context); shutdown() deletes everything while the context lives.

#include "llviewerprecompiledheaders.h"

#include "plus.h"

#include "thunder.h"
#include "rainaudio_al.h"
#include "rainaudio_bank.h"
#include "rainaudio_impl.h"

#include "plus/freeze/freeze.h"
#include "plus/lightning/lightning.h"

#include "llagent.h"
#include "llagentcamera.h"
#include "llaudioengine.h"
#include "lltimer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"

namespace plus::rainaudio::thunder
{
namespace
{
    constexpr U32 STRIKES = 3;                          // thunders that can sound at once
    constexpr U32 LAYERS = 2;                           // a crack and a roll (a far stroke has one)
    constexpr U32 BUFFER_COUNT = CRACK_VARIANTS + RUMBLE_VARIANTS + DISTANT_VARIANTS;
    constexpr U32 BUFFER_CRACK = 0;
    constexpr U32 BUFFER_RUMBLE = CRACK_VARIANTS;
    constexpr U32 BUFFER_DISTANT = CRACK_VARIANTS + RUMBLE_VARIANTS;

    constexpr F32 NEAR_METERS = 2000.f;                 // closer than this: a crack and a roll; farther: a growl
    constexpr F32 PLACE_METERS = 100.f;                 // where the source sits: from the ear, towards the stroke
    constexpr F32 DISTANCE_SCALE = 1200.f;              // the loudness is 1 / (1 + distance / this)
    constexpr F32 GROWL_BOOST = 1.8f;                   // the distance term makes a far growl too quiet to hear: this makes up for part of it
    constexpr F32 INDOOR_HF = 0.5f;                     // the highs left in a closed place
    constexpr F32 UNDER_WATER_HF = 0.06f;
    constexpr F32 MASTER_SECONDS = 0.15f;               // muting fades over this
    constexpr F32 SURROUND_SECONDS = 0.25f;
    constexpr F64 RETRY_SECONDS = 10.0;                 // after the sources could not be made
    constexpr F64 STALE_SECONDS = 0.5;                  // update() calls this far apart: the walls are looked at again (what sounds plays on)
    constexpr F64 REPORT_SECONDS = 30.0;
    constexpr U32 MAX_PER_FRAME = 4;                    // strokes taken from the queue in one frame

    // The bank's clips in the order of the buffers (BUFFER_*).
    void collectClips(const ThunderBank& bank, const Clip* (&clips)[BUFFER_COUNT])
    {
        for (U32 v = 0; v < CRACK_VARIANTS; ++v)
        {
            clips[BUFFER_CRACK + v] = &bank.crack[v];
        }
        for (U32 v = 0; v < RUMBLE_VARIANTS; ++v)
        {
            clips[BUFFER_RUMBLE + v] = &bank.rumble[v];
        }
        for (U32 v = 0; v < DISTANT_VARIANTS; ++v)
        {
            clips[BUFFER_DISTANT + v] = &bank.distant[v];
        }
    }

    // One thunder as it sounds: its layers' sources and what they are worth before the walls and the water.
    struct Strike
    {
        U32 layers = 0;                 // 0: free
        U32 voice[LAYERS] = {};         // indexes into the engine's sources
        F32 baseGain[LAYERS] = {};
        F32 baseHF[LAYERS] = {};
        F32 facing = 0.f;               // 0..1: how much an opening looks at the stroke (smoothed)
        LLVector3 dir;                  // unit, world axes, from the ear to the stroke
    };

    class Engine
    {
    public:
        void update();
        void shutdown();

    private:
        bool contextOk();
        void forgetContext();
        bool ensureVoices(F64 now);
        void releaseVoices();
        void releaseAll();
        U32 activeCount() const;
        void reap();
        void stopStrikes();
        void discardDue();
        enum class Look : U8
        {
            Restart,        // the first look of a run: the probe casts all its rays again
            Continue
        };
        void look(F32 dt, bool measure, Look how);
        bool play(const plus::lightning::core::Thunder& stroke, F32 master, bool measure);
        void reportLost(F64 now);
        void mixStrike(Strike& strike, F32 dt, bool snap);
        void mixAll(F32 dt, F32 master, bool measure);

        bool mShutdown = false;
        bool mOcclusion = true;         // walls shut thunder out (the rain sound's PlusRainSoundOcclusion)
        ContextWatch mContext;
        Efx mEfx;
        BankLoader<ThunderBank, BUFFER_COUNT> mBank{ synthesizeThunder, collectClips, "thunder sound" };

        bool mVoicesMade = false;
        Voice mVoice[STRIKES * LAYERS];
        Strike mStrike[STRIKES];
        F64 mRetryAt = 0.0;
        F64 mLastReport = 0.0;          // the dropped thunders are reported at most this often
        U32 mLostMuted = 0;
        U32 mLostFull = 0;
        U32 mLostNoSound = 0;

        F64 mLastTime = 0.0;
        F32 mMaster = 0.f;              // the loudness as heard: followed smoothly so that muting is not a click
        F32 mSky = 1.f;                 // the sky as the ear sees it, smoothed (1 open, 0 closed in)
        F32 mUnder = 0.f;               // 0..1, the camera under water (smoothed)
        F32 mCrowd = 1.f;               // 1 / sqrt(the number sounding): thunders sounding together do not add up to a clip
        Probe mProbe;
        Openness mOpen;                 // what the probe found, as of this frame (the open air when occlusion is off)
        ListenerFrame mFrame;
        LLVector3 mEye;
        Rng mRandom{ 0x51c3a9u };
    };

    Engine sEngine;

    bool Engine::contextOk()
    {
        return mContext.ok([this]() { forgetContext(); });
    }

    void Engine::forgetContext()
    {
        mBank.drop(false);          // the buffers went with the context
        for (Voice& v : mVoice)
        {
            v = Voice();
        }
        for (Strike& s : mStrike)
        {
            s = Strike();
        }
        mEfx = Efx();
        mVoicesMade = false;
    }

    bool Engine::ensureVoices(F64 now)
    {
        if (mVoicesMade)
        {
            return true;
        }
        if (now < mRetryAt)
        {
            return false;
        }
        alGetError();
        mEfx.init(alcGetContextsDevice(mContext.context()));
        bool ok = true;
        for (U32 i = 0; ok && i < STRIKES * LAYERS; ++i)
        {
            ok = mVoice[i].create(0, false, 0.f);
        }
        if (!ok)
        {
            LL_WARNS("RainAudio") << "The thunder sound's sources could not be made; trying again in a while" << LL_ENDL;
            releaseVoices();
            mRetryAt = now + RETRY_SECONDS;
            return false;
        }
        mVoicesMade = true;
        LL_INFOS("RainAudio") << "Thunder sound ready (" << (mEfx.ok ? "with the low-pass filter" : "volume only") << ")" << LL_ENDL;
        return true;
    }

    void Engine::releaseVoices()
    {
        if (mContext.lives())
        {
            for (Voice& v : mVoice)
            {
                v.destroy();
            }
            mEfx.destroy();
            alGetError();
        }
        else
        {
            for (Voice& v : mVoice)
            {
                v = Voice();
            }
            mEfx = Efx();
        }
        for (Strike& s : mStrike)
        {
            s = Strike();
        }
        mVoicesMade = false;
    }

    // PlusLightning 0: nothing is held any more.
    void Engine::releaseAll()
    {
        releaseVoices();
        mBank.drop(true);
    }

    U32 Engine::activeCount() const
    {
        U32 count = 0;
        for (const Strike& s : mStrike)
        {
            count += s.layers > 0 ? 1 : 0;
        }
        return count;
    }

    // A strike whose sources no longer sound is free again (its clip ended; OpenAL's own state is the word).
    void Engine::reap()
    {
        for (Strike& s : mStrike)
        {
            if (s.layers == 0)
            {
                continue;
            }
            bool sounding = false;
            for (U32 l = 0; l < s.layers; ++l)
            {
                sounding = sounding || mVoice[s.voice[l]].sounding();
            }
            if (!sounding)
            {
                s.layers = 0;
            }
        }
    }

    void Engine::stopStrikes()
    {
        for (Strike& s : mStrike)
        {
            for (U32 l = 0; l < s.layers; ++l)
            {
                alSourceStop(mVoice[s.voice[l]].source);
            }
            s.layers = 0;
        }
    }

    // Due strokes taken and let go (no sound to play them with, or muted).
    void Engine::discardDue()
    {
        plus::lightning::core::Thunder stroke;
        for (U32 n = 0; n < MAX_PER_FRAME && plus::lightning::popDueThunder(stroke); ++n)
        {
            ++mLostNoSound;
        }
    }

    // One stroke as a strike: which clips, how loud before the walls and the water, from where.
    bool Engine::play(const plus::lightning::core::Thunder& stroke, F32 master, bool measure)
    {
        Strike* strike = nullptr;
        for (Strike& s : mStrike)
        {
            if (s.layers == 0)
            {
                strike = &s;
                break;
            }
        }
        if (!strike)
        {
            return false;
        }
        const U32 index = (U32)(strike - mStrike);

        const F32 distance = clean(stroke.distance, 100.f, 20000.f, 4000.f);
        const F32 strength = clean(stroke.strength, 0.f, 1.f, 0.5f);
        const F32 azimuth = clean(stroke.azimuth, -100.f, 100.f, 0.f);
        const F32 gain = (0.4f + 0.6f * strength) / (1.f + distance / DISTANCE_SCALE);
        LLVector3 dir(std::cos(azimuth), std::sin(azimuth), 0.12f);
        dir.normalize();

        if (activeCount() == 0)
        {
            // The first of a run: the surroundings are looked at all at once, and the sound starts as it
            // stands (no ramp: a thunder's start is sharp).
            look(0.f, measure, Look::Restart);
            mSky = mOpen.skyOpen;
            mUnder = LLViewerCamera::getInstance()->cameraUnderWater() ? 1.f : 0.f;
            mMaster = master;
            mCrowd = 1.f;
        }

        ALuint buffer[LAYERS] = {};
        F32 pitch[LAYERS] = {};
        if (distance < NEAR_METERS)
        {
            const F32 closeness = distance / NEAR_METERS;
            const U32 crack = (U32)(mRandom.uni() * (F32)CRACK_VARIANTS) % CRACK_VARIANTS;
            const U32 rumble = (U32)(mRandom.uni() * (F32)RUMBLE_VARIANTS) % RUMBLE_VARIANTS;
            strike->layers = 2;
            buffer[0] = mBank.buffer(BUFFER_CRACK + crack);
            buffer[1] = mBank.buffer(BUFFER_RUMBLE + rumble);
            pitch[0] = 0.94f + 0.12f * mRandom.uni();
            pitch[1] = 0.9f + 0.15f * mRandom.uni();
            strike->baseGain[0] = gain;
            strike->baseGain[1] = gain * 0.8f;
            strike->baseHF[0] = lerp(1.f, 0.4f, closeness);
            strike->baseHF[1] = lerp(0.75f, 0.3f, closeness);
        }
        else
        {
            const U32 growl = (U32)(mRandom.uni() * (F32)DISTANT_VARIANTS) % DISTANT_VARIANTS;
            strike->layers = 1;
            buffer[0] = mBank.buffer(BUFFER_DISTANT + growl);
            pitch[0] = 0.9f + 0.1f * mRandom.uni();
            strike->baseGain[0] = llmin(1.f, gain * GROWL_BOOST);
            strike->baseHF[0] = 0.35f;
        }
        strike->dir = dir;
        for (U32 l = 0; l < strike->layers; ++l)
        {
            strike->voice[l] = index * LAYERS + l;
            Voice& v = mVoice[strike->voice[l]];
            alSourcei(v.source, AL_BUFFER, (ALint)buffer[l]);
            alSourcef(v.source, AL_PITCH, pitch[l]);
        }
        // The new one sounds with the others at once: the crowd gets quieter at once (and louder again slowly).
        mCrowd = llmin(mCrowd, 1.f / std::sqrt((F32)activeCount()));
        mixStrike(*strike, 0.f, true);      // the sources' gains, filters and places before they start
        for (U32 l = 0; l < strike->layers; ++l)
        {
            alSourcePlay(mVoice[strike->voice[l]].source);
        }
        LL_DEBUGS("PlusLightning") << "thunder plays: " << distance << " m, azimuth " << azimuth << ", gain " << gain
                                   << ", layers " << strike->layers << ", sky " << mSky << LL_ENDL;
        return true;
    }

    // Thunders that were taken from the queue and not played, by why: one line now and then (not one per stroke).
    void Engine::reportLost(F64 now)
    {
        if (now - mLastReport < REPORT_SECONDS || mLostMuted + mLostFull + mLostNoSound == 0)
        {
            return;
        }
        mLastReport = now;
        LL_INFOS("RainAudio") << "Thunder not played: muted " << mLostMuted << ", all strikes sounding " << mLostFull
                              << ", no sound to play it with (still being made, no sources, teleporting) " << mLostNoSound << LL_ENDL;
        mLostMuted = mLostFull = mLostNoSound = 0;
    }

    // One strike's sources: the walls (closed places lose the highs and 3 to 6 dB, less where an opening
    // looks at the stroke), the water, the loudness as a whole, and the place (the listener's frame turns).
    void Engine::mixStrike(Strike& strike, F32 dt, bool snap)
    {
        const F32 closed = 1.f - llclamp(mSky, 0.f, 1.f);
        F32 facing = 0.f;
        for (S32 i = 0; i < mOpen.openingCount; ++i)
        {
            const F32 aligned = llclamp((mOpen.opening[i].dir * strike.dir - 0.3f) / 0.7f, 0.f, 1.f);
            facing = llmax(facing, aligned * llmin(1.f, mOpen.opening[i].weight * 3.f));
        }
        strike.facing = snap ? facing : approach(strike.facing, facing, dt, SURROUND_SECONDS);
        const F32 shut = closed * (1.f - 0.5f * strike.facing);
        const F32 indoorGain = std::pow(10.f, -(3.f + 3.f * shut) * shut / 20.f);
        const F32 indoorHF = lerp(1.f, INDOOR_HF, shut);
        const F32 scale = mMaster * mCrowd * indoorGain * (1.f - 0.4f * mUnder);
        // Without the filter the dulling is only made quieter: by the walls and the water, not by the distance.
        const F32 dulled = mUnder > 0.5f ? UNDER_WATER_HF : indoorHF;
        const F32 fallback = mEfx.ok ? 1.f : 0.45f + 0.55f * dulled;
        const LLVector3 place = mFrame.local(strike.dir * PLACE_METERS);
        for (U32 l = 0; l < strike.layers; ++l)
        {
            Voice& v = mVoice[strike.voice[l]];
            const F32 hf = llmax(0.02f, mUnder > 0.5f ? UNDER_WATER_HF : strike.baseHF[l] * indoorHF);
            v.setGain(strike.baseGain[l] * scale * fallback);
            v.setFilter(mEfx, hf);
            v.setPosition(place);
        }
    }

    // What lies around the ear: borrowed from the rain sound while it runs, else the thunder's own rays (all
    // 20 at the first look, a few every 0.2 s after); with the walls switched off, the open air. A probe that
    // was not used is marked stale, so that it casts everything again when it is next used.
    void Engine::look(F32 dt, bool measure, Look how)
    {
        if (!mOcclusion)
        {
            mOpen = Openness();
            mProbe.markStale();
        }
        else if (rainOpenness(mOpen))
        {
            mProbe.markStale();
        }
        else
        {
            if (how == Look::Restart)
            {
                mProbe.reset();
            }
            mProbe.update(dt, measure, mEye);
            mOpen = mProbe.result();
        }
    }

    void Engine::mixAll(F32 dt, F32 master, bool measure)
    {
        mMaster = approach(mMaster, master, dt, MASTER_SECONDS);
        mUnder = approach(mUnder, LLViewerCamera::getInstance()->cameraUnderWater() ? 1.f : 0.f, dt, 0.3f);
        mCrowd = approach(mCrowd, 1.f / std::sqrt((F32)llmax(1u, activeCount())), dt, 0.3f);
        look(dt, measure, Look::Continue);
        mSky = approach(mSky, mOpen.skyOpen, dt, SURROUND_SECONDS);
        for (Strike& s : mStrike)
        {
            if (s.layers > 0)
            {
                mixStrike(s, dt, false);
            }
        }
    }

    void Engine::update()
    {
        if (mShutdown)
        {
            return;
        }
        static LLCachedControl<S32> mode(gSavedSettings, "PlusLightning", 2);
        static LLCachedControl<F32> volume(gSavedSettings, "PlusLightningVolume", 0.8f);
        static LLCachedControl<bool> muteAudio(gSavedSettings, "MuteAudio", false);
        static LLCachedControl<bool> muteAmbient(gSavedSettings, "MuteAmbient", false);
        static LLCachedControl<F32> levelAmbient(gSavedSettings, "AudioLevelAmbient", 0.5f);
        static LLCachedControl<bool> occlusion(gSavedSettings, "PlusRainSoundOcclusion", true);

        const bool off = mode < 1;
        if (off && activeCount() == 0)
        {
            // Off (the queue is emptied by plus::lightning): nothing is held, nothing is looked at.
            if ((mBank.state() != BankState::None || mVoicesMade) && contextOk())
            {
                releaseAll();
            }
            mLastTime = 0.0;
            return;
        }
        const bool frozen = plus::freeze::isFrozen();        // the world's clock stands still: nothing is taken from the queue
        if (activeCount() == 0 && (frozen || plus::lightning::pendingThunder() == 0))
        {
            mLastTime = 0.0;
            if (mLostMuted + mLostFull + mLostNoSound > 0)
            {
                reportLost(LLTimer::getTotalSeconds());
            }
            return;             // no thunder anywhere: the common case
        }

        mOcclusion = occlusion;
        const bool engine = gAudiop != nullptr;
        const F32 vol = clean(volume, 0.f, 1.f, 0.8f) * clean(levelAmbient, 0.f, 1.f, 0.5f);
        const bool muted = muteAudio || muteAmbient || !engine || gAudiop->getMuted() || vol < 0.001f;
        if (!engine || !contextOk())
        {
            // No audio engine, or none that this works with: nothing to play on.
            if (mVoicesMade)
            {
                releaseVoices();
            }
            discardDue();
            reportLost(LLTimer::getTotalSeconds());
            return;
        }

        const F64 now = LLTimer::getTotalSeconds();
        const F64 gap = mLastTime > 0.0 ? now - mLastTime : 0.0;
        const F32 dt = llclamp((F32)gap, 0.f, 0.25f);
        mLastTime = now;
        const bool teleporting = gAgent.getTeleportState() != LLAgent::TELEPORT_NONE;
        if (gap > STALE_SECONDS)
        {
            mProbe.markStale();         // calls stopped for a while (a progress screen): the walls may be elsewhere now
        }
        // Turned down (not cut) while muted, switched off, or moving between places: what sounds is from where we were.
        const bool quiet = muted || off || teleporting;
        reap();

        LLViewerCamera* camera = LLViewerCamera::getInstance();
        mEye = gAgentCamera.getCameraPositionAgent();
        mFrame.set(camera->getAtAxis(), camera->getUpAxis());
        const bool measure = !quiet && gAgent.getRegion();

        // The queue: what is due now. While the clips are still being made, due strokes wait (the queue
        // drops one that is more than 3 s late); muted, in a teleport or with no sources, they are let go.
        const bool ready = !quiet && mBank.prepare() && ensureVoices(now);
        const bool waiting = !quiet && mBank.state() == BankState::Making;
        if (!waiting && !frozen && !off)
        {
            plus::lightning::core::Thunder stroke;
            for (U32 n = 0; n < MAX_PER_FRAME && plus::lightning::popDueThunder(stroke); ++n)
            {
                if (!ready)
                {
                    ++(muted ? mLostMuted : mLostNoSound);
                }
                else if (!play(stroke, vol, measure))
                {
                    ++mLostFull;
                }
            }
        }

        if (activeCount() > 0)
        {
            mixAll(dt, quiet ? 0.f : vol, measure);
            if (quiet && mMaster < GAIN_OFF)
            {
                stopStrikes();
            }
        }
        reportLost(now);
        alGetError();       // the calls above leave no error behind for the official engine to find
    }

    void Engine::shutdown()
    {
        if (mShutdown)
        {
            return;
        }
        mShutdown = true;
        // Only while the context it was made in is the one that lives: after the audio engine's
        // own shutdown they are gone and a call would hit another context.
        const bool contextLives = mContext.lives();
        if (contextLives)
        {
            releaseVoices();
        }
        mBank.drop(contextLives);
    }
}

void update()
{
    sEngine.update();
}

void shutdown()
{
    sEngine.shutdown();
}
}
