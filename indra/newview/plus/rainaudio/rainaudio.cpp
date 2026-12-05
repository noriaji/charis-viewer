/**
 * @file rainaudio.cpp
 * @brief The sound of rain: the state machine (Off, FadeIn, Playing, FadeOut),
 *        the OpenAL sources, and the mix that follows what lies around the ear.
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

// The design is research/400 part 1. The layers (all clips made at the first rain, on a worker):
//   floor    rain on the ground, stereo around the head, two loops (a drizzle, a downpour) crossfaded by the level
//   roof     rain on a roof over the ear, one loop per material, from straight above
//   opening  the rain outside, heard through an opening of the walls from its direction (three at most)
//   drops    single drops near the ground, out in the open only
// Every gain is worked out here (the sources have no roll-off of their own), from the
// rain's level, the wind's gusts and what the probe finds; a source is touched
// only when its value moved. All of it on the main thread; the worker only makes the clips.

#include "llviewerprecompiledheaders.h"

#include "plus.h"

#include "rainaudio.h"
#include "rainaudio_al.h"
#include "rainaudio_bank.h"
#include "rainaudio_impl.h"
#include "thunder.h"

#include "plus/rain/rain.h"

#include "llagent.h"
#include "llagentcamera.h"
#include "llaudioengine.h"
#include "llframetimer.h"
#include "lltimer.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llworld.h"

#include <cmath>

namespace plus::rainaudio
{
namespace
{
    constexpr F32 FADE_IN_SECONDS = 2.f;
    constexpr F32 FADE_OUT_SECONDS = 3.f;
    constexpr F32 FADE_OUT_MUTED_SECONDS = 0.5f;
    constexpr F32 LEVEL_SECONDS = 1.5f;         // how slowly the loudness follows a change of the level
    constexpr F32 SURROUND_SECONDS = 0.25f;     // and the mix a change of the surroundings (the crossfade is about 0.6 s)
    constexpr F64 RETRY_SECONDS = 10.0;         // after the sources could not be made
    constexpr F64 STALE_SECONDS = 0.5;          // calls this far apart: the surroundings are measured again
    constexpr F32 OPENING_HOLD_SECONDS = 0.3f;  // an opening that is no longer seen is kept this long
    constexpr F32 FLOOR_UNDER_ROOF = 0.5f;     // the share of the ground's rain heard through a roof
    constexpr F32 OPENING_HF = 0.5f;            // an opening's rain is a little dulled

    constexpr U32 VOICE_FLOORS = 2;
    constexpr U32 VOICE_DROPS = 8;
    constexpr U32 BUFFER_COUNT = 3 + ROOF_KINDS + DROP_VARIANTS;    // floor x2, opening, roofs, drops
    constexpr U32 BUFFER_FLOOR_LIGHT = 0;
    constexpr U32 BUFFER_FLOOR_HEAVY = 1;
    constexpr U32 BUFFER_OPENING = 2;
    constexpr U32 BUFFER_ROOF = 3;
    constexpr U32 BUFFER_DROP = 3 + ROOF_KINDS;

    // The level (0 none .. 3 downpour) as an amount of rain.
    F32 amountOfLevel(S32 level)
    {
        static const F32 AMOUNTS[4] = { 0.f, 0.3f, 0.65f, 1.f };
        return AMOUNTS[llclamp(level, 0, 3)];
    }

    // An opening's source follows one direction; it lingers while the probe stops seeing it.
    struct OpeningSlot
    {
        LLVector3 dir;
        F32 distance = 5.f;
        F32 weight = 0.f;           // smoothed
        F32 target = 0.f;
        F32 hold = 0.f;             // seconds left before an unseen opening is let go
    };

    enum class State : U8
    {
        Off,        // no source held
        FadeIn,
        Playing,
        FadeOut
    };

    // What the frame asks of the sound.
    enum class Demand : U8
    {
        Play,       // it rains and the sound is allowed
        Stop,       // it does not rain (or the sound is off)
        Mute        // muted: it fades out quickly
    };

    // The bank's clips in the order of the buffers (BUFFER_*).
    void collectClips(const Bank& bank, const Clip* (&clips)[BUFFER_COUNT])
    {
        clips[BUFFER_FLOOR_LIGHT] = &bank.floorLight;
        clips[BUFFER_FLOOR_HEAVY] = &bank.floorHeavy;
        clips[BUFFER_OPENING] = &bank.opening;
        for (U32 k = 0; k < ROOF_KINDS; ++k)
        {
            clips[BUFFER_ROOF + k] = &bank.roof[k];
        }
        for (U32 v = 0; v < DROP_VARIANTS; ++v)
        {
            clips[BUFFER_DROP + v] = &bank.drops[v];
        }
    }

    class Engine
    {
    public:
        void update();
        void shutdown();
        // The probe's result while the sound runs and looks at the walls (for the thunder).
        bool openness(Openness& out) const;

    private:
        bool contextOk();
        void forgetContext();
        bool createVoices();
        void releaseVoices();
        void step(F32 dt, Demand demand, F32 amountTarget);
        void mix(F32 dt, F32 master, const Openness& open);
        void matchOpenings(const Openness& open, F32 elapsed);
        void spawnDrop(F32 dt, F32 master, F32 loud);
        void logSurroundings(const Openness& open);

        State mState = State::Off;
        bool mShutdown = false;

        ContextWatch mContext;
        Efx mEfx;
        BankLoader<Bank, BUFFER_COUNT> mBank{ synthesizeBank, collectClips, "rain sound" };

        Voice mFloor[VOICE_FLOORS];
        Voice mRoof[ROOF_KINDS];
        Voice mOpening[MAX_OPENINGS];
        Voice mDrop[VOICE_DROPS];
        OpeningSlot mSlot[MAX_OPENINGS];

        F64 mLastRevive = 0.0;
        Probe mProbe;
        U32 mSeenSerial = 0;
        Openness mSmooth;               // the surroundings as mixed (smoothed)

        F64 mLastTime = 0.0;
        F64 mTime = 0.0;                // our own clock: the sum of the frames while the sound runs
        F64 mRetryAt = 0.0;
        F32 mFade = 0.f;                // 0..1, the envelope of the whole sound
        F32 mAmount = 0.f;              // the rain's amount as heard (smoothed)
        F32 mUnder = 0.f;               // 0..1, the camera under water (smoothed)
        Rng mRandom{ 0x2f6e2b1u };
        F64 mLastLog = -100.0;
        F64 mLastMatch = 0.0;           // when the openings were last matched to the probe's
        S32 mLastLogSky = -1;           // the last logged: sky in tenths, roof kind (-1 none), openings, roof height in 2 m steps
        S32 mLastLogKind = -2;
        S32 mLastLogOpenings = -1;
        S32 mLastLogHeight = -1;

        // Every source this holds, by one call (the four loops over them were the same).
        template <class Fn>
        void eachVoice(Fn fn)
        {
            for (Voice& v : mFloor) { fn(v); }
            for (Voice& v : mRoof) { fn(v); }
            for (Voice& v : mOpening) { fn(v); }
            for (Voice& v : mDrop) { fn(v); }
        }

        // The cached settings are read where they are used (main thread, each frame: cheap).
        struct Tuning
        {
            F32 volume = 0.7f;
            F32 floorGain = 1.f;
            F32 roofGain = 1.f;
            F32 dropRate = 1.f;
            F32 indoorHF = 0.2f;
            bool occlusion = true;
        } mTuning;

        ListenerFrame mFrame;
        LLVector3 mEye;
    };

    Engine sEngine;

    bool Engine::contextOk()
    {
        return mContext.ok([this]() { forgetContext(); });
    }

    void Engine::forgetContext()
    {
        mBank.drop(false);          // the buffers went with the context
        eachVoice([](Voice& v) { v = Voice(); });
        mEfx = Efx();
        mState = State::Off;
    }

    bool Engine::createVoices()
    {
        alGetError();
        mEfx.init(alcGetContextsDevice(mContext.context()));
        bool ok = true;
        for (U32 i = 0; ok && i < VOICE_FLOORS; ++i)
        {
            const U32 b = i == 0 ? BUFFER_FLOOR_LIGHT : BUFFER_FLOOR_HEAVY;
            ok = mFloor[i].create(mBank.buffer(b), true, mBank.seconds(b));
        }
        for (U32 k = 0; ok && k < ROOF_KINDS; ++k)
        {
            ok = mRoof[k].create(mBank.buffer(BUFFER_ROOF + k), true, mBank.seconds(BUFFER_ROOF + k));
        }
        for (S32 i = 0; ok && i < MAX_OPENINGS; ++i)
        {
            ok = mOpening[i].create(mBank.buffer(BUFFER_OPENING), true, mBank.seconds(BUFFER_OPENING));
        }
        for (U32 i = 0; ok && i < VOICE_DROPS; ++i)
        {
            ok = mDrop[i].create(0, false, 0.f);
        }
        if (!ok)
        {
            LL_WARNS("RainAudio") << "The rain sound's sources could not be made; trying again in a while" << LL_ENDL;
            releaseVoices();
        }
        return ok;
    }

    void Engine::releaseVoices()
    {
        if (mContext.lives())
        {
            eachVoice([](Voice& v) { v.destroy(); });
            mEfx.destroy();
            alGetError();
        }
        else
        {
            eachVoice([](Voice& v) { v = Voice(); });
            mEfx = Efx();
        }
        for (OpeningSlot& s : mSlot)
        {
            s = OpeningSlot();
        }
        mSmooth = Openness();
        mState = State::Off;
    }

    void Engine::update()
    {
        if (mShutdown)
        {
            return;
        }
        static LLCachedControl<bool> enabled(gSavedSettings, "PlusRainSound", true);
        static LLCachedControl<bool> muteAudio(gSavedSettings, "MuteAudio", false);
        static LLCachedControl<bool> muteAmbient(gSavedSettings, "MuteAmbient", false);
        static LLCachedControl<F32> levelAmbient(gSavedSettings, "AudioLevelAmbient", 0.5f);
        static LLCachedControl<F32> volume(gSavedSettings, "PlusRainSoundVolume", 0.7f);

        const S32 level = enabled ? plus::rain::weatherRainLevel() : 0;
        const bool engine = gAudiop != nullptr;
        const F32 vol = clean(volume, 0.f, 1.f, 0.7f) * clean(levelAmbient, 0.f, 1.f, 0.5f);
        const bool muted = muteAudio || muteAmbient || !engine || gAudiop->getMuted() || vol < 0.001f;
        const bool want = level > 0 && !muted;

        if (mState == State::Off && !want)
        {
            // Nothing to hear and nothing held (the clips, once made, stay in their buffers
            // while the sound is on; switched off, they go).
            if (!enabled && mBank.state() != BankState::None && contextOk())
            {
                mBank.drop(true);
            }
            mLastTime = 0.0;
            return;
        }
        if (!engine || !contextOk())
        {
            // No audio engine, or none that this works with: nothing to play on.
            if (mState != State::Off)
            {
                releaseVoices();
            }
            return;
        }

        const F64 now = LLTimer::getTotalSeconds();
        const F64 gap = mLastTime > 0.0 ? now - mLastTime : 0.0;
        const F32 dt = llclamp((F32)gap, 0.f, 0.25f);
        if (gap > STALE_SECONDS && mState != State::Off)
        {
            // idle() did not get here for a while (a far teleport's progress screen): what the probe
            // holds is from where we were. (After a disconnect idle() returns before it gets here for
            // good: the loops keep the last mix until the viewer quits, as the official wind does.)
            mProbe.markStale();
        }
        mLastTime = now;
        mTime += dt;

        if (mState == State::Off)
        {
            if (mTime < mRetryAt || !mBank.prepare())
            {
                return;
            }
            if (!createVoices())
            {
                mRetryAt = mTime + RETRY_SECONDS;
                return;
            }
            mProbe.reset();
            mSeenSerial = mProbe.serial();
            mFade = 0.f;
            mAmount = amountOfLevel(level);
            mState = State::FadeIn;
            LL_INFOS("RainAudio") << "Rain sound on (level " << level << (mEfx.ok ? ", with the low-pass filter)" : ", volume only)") << LL_ENDL;
        }

        mTuning.volume = vol;
        step(dt, muted ? Demand::Mute : (want ? Demand::Play : Demand::Stop), amountOfLevel(level));
    }

    void Engine::step(F32 dt, Demand demand, F32 amountTarget)
    {
        const bool want = demand == Demand::Play;
        const bool muted = demand == Demand::Mute;
        static LLCachedControl<bool> occlusion(gSavedSettings, "PlusRainSoundOcclusion", true);
        static LLCachedControl<F32> floorGain(gSavedSettings, "PlusRainSoundFloorGain", 1.f);
        static LLCachedControl<F32> roofGain(gSavedSettings, "PlusRainSoundRoofGain", 0.f);
        static LLCachedControl<F32> dropRate(gSavedSettings, "PlusRainSoundDropRate", 0.f);
        static LLCachedControl<F32> indoorHF(gSavedSettings, "PlusRainSoundIndoorHF", 0.45f);
        mTuning.occlusion = occlusion;
        mTuning.floorGain = clean(floorGain, 0.f, 2.f, 1.f);
        mTuning.roofGain = clean(roofGain, 0.f, 2.f, 0.f);
        mTuning.dropRate = clean(dropRate, 0.f, 2.f, 0.f);
        mTuning.indoorHF = clean(indoorHF, 0.02f, 1.f, 0.2f);

        // The envelope: in over 2 seconds, out over 3 (half a second when muted); a rain that
        // comes back while it fades out turns the fade round where it stands.
        switch (mState)
        {
        case State::FadeIn:
            mFade += dt / FADE_IN_SECONDS;
            if (!want)
            {
                mState = State::FadeOut;
            }
            else if (mFade >= 1.f)
            {
                mFade = 1.f;
                mState = State::Playing;
            }
            break;
        case State::Playing:
            if (!want)
            {
                mState = State::FadeOut;
            }
            break;
        case State::FadeOut:
            mFade -= dt / (muted ? FADE_OUT_MUTED_SECONDS : FADE_OUT_SECONDS);
            if (want)
            {
                mState = State::FadeIn;
            }
            else if (mFade <= 0.f)
            {
                mFade = 0.f;
                releaseVoices();
                LL_INFOS("RainAudio") << "Rain sound off" << LL_ENDL;
                return;
            }
            break;
        case State::Off:
            return;
        }

        // The ear: the camera, in the agent's coordinates (the rays' and the listener's own frame).
        LLViewerCamera* camera = LLViewerCamera::getInstance();
        mEye = gAgentCamera.getCameraPositionAgent();
        mFrame.set(camera->getAtAxis(), camera->getUpAxis());

        const bool measure = mTuning.occlusion && !muted && gAgent.getRegion() && gAgent.getTeleportState() == LLAgent::TELEPORT_NONE;
        mProbe.update(dt, measure, mEye);
        const Openness open = mTuning.occlusion ? mProbe.result() : Openness();     // off: always the open air
        const bool fresh = mProbe.serial() != mSeenSerial;
        if (fresh || !mTuning.occlusion)
        {
            // Once per result of the probe (every 0.2 s); with occlusion off every frame, with nothing found.
            mSeenSerial = mProbe.serial();
            matchOpenings(open, llclamp((F32)(mTime - mLastMatch), 0.f, 1.f));
            mLastMatch = mTime;
            if (fresh)
            {
                logSurroundings(open);
            }
        }

        if (mTime - mLastRevive > 1.0)
        {
            mLastRevive = mTime;
            eachVoice([this](Voice& v) { v.revive(mRandom.uni()); });
        }

        mAmount = approach(mAmount, amountTarget > 0.f ? amountTarget : mAmount, dt, LEVEL_SECONDS);
        mUnder = approach(mUnder, camera->cameraUnderWater() ? 1.f : 0.f, dt, 0.3f);

        const F32 curve = mFade * mFade * (3.f - 2.f * mFade);
        mix(dt, mTuning.volume * curve, open);
        alGetError();       // the calls above leave no error behind for the official engine to find
    }

    // The probe's openings against the sources': the same direction goes on, a new one takes a free
    // source, one that is gone lingers a moment (a rain heard through a door that swings).
    void Engine::matchOpenings(const Openness& open, F32 elapsed)
    {
        bool used[MAX_OPENINGS] = {};
        for (S32 n = 0; n < open.openingCount; ++n)
        {
            const Opening& found = open.opening[n];
            S32 best = -1;
            F32 bestDot = 0.6f;
            for (S32 i = 0; i < MAX_OPENINGS; ++i)
            {
                if (!used[i] && mSlot[i].weight > 0.f)
                {
                    const F32 d = mSlot[i].dir * found.dir;
                    if (d > bestDot)
                    {
                        bestDot = d;
                        best = i;
                    }
                }
            }
            if (best < 0)
            {
                // The quietest free slot.
                F32 quietest = 2.f;
                for (S32 i = 0; i < MAX_OPENINGS; ++i)
                {
                    if (!used[i] && mSlot[i].target <= 0.f && mSlot[i].weight < quietest)
                    {
                        quietest = mSlot[i].weight;
                        best = i;
                    }
                }
                if (best < 0)
                {
                    for (S32 i = 0; i < MAX_OPENINGS; ++i)
                    {
                        if (!used[i] && mSlot[i].weight < quietest)
                        {
                            quietest = mSlot[i].weight;
                            best = i;
                        }
                    }
                }
            }
            if (best < 0)
            {
                continue;
            }
            used[best] = true;
            OpeningSlot& slot = mSlot[best];
            slot.dir = found.dir;
            slot.distance = found.distance;
            slot.target = found.weight;
            slot.hold = OPENING_HOLD_SECONDS;
        }
        for (S32 i = 0; i < MAX_OPENINGS; ++i)
        {
            if (!used[i] && mSlot[i].target > 0.f)
            {
                mSlot[i].hold -= elapsed;
                if (mSlot[i].hold <= 0.f)
                {
                    mSlot[i].target = 0.f;
                }
            }
        }
    }

    void Engine::mix(F32 dt, F32 master, const Openness& open)
    {
        // The surroundings as heard: followed smoothly, so a step through a door is a crossfade.
        mSmooth.skyOpen = approach(mSmooth.skyOpen, open.skyOpen, dt, SURROUND_SECONDS);
        mSmooth.roofHeight = approach(mSmooth.roofHeight, open.roofHeight > 0.f ? open.roofHeight : mSmooth.roofHeight, dt, SURROUND_SECONDS);
        for (U32 k = 0; k < ROOF_KINDS; ++k)
        {
            mSmooth.roofShare[k] = approach(mSmooth.roofShare[k], open.roofShare[k], dt, SURROUND_SECONDS);
        }
        const F32 sky = mSmooth.skyOpen;
        const F32 under = mUnder;

        // Gusts: the wind makes the rain swell and fall back.
        const F32 wind = llclamp(plus::rain::weatherWindSpeed() / 15.f, 0.f, 1.f);
        const F32 t = (F32)mTime;
        const F32 gust = 1.f + wind * (0.1f + 0.3f * (0.6f * std::sin(6.2832f * 0.37f * t) + 0.3f * std::sin(6.2832f * 0.91f * t + 1.3f) + 0.1f * std::sin(6.2832f * 2.3f * t)));

        // Loudness by the amount of rain, and which floor loop: the drizzle or the downpour.
        const F32 loud = std::pow(mAmount, 2.f);     // a drizzle is hardly heard, a downpour in full
        const F32 heavy = llclamp((mAmount - 0.3f) / 0.7f, 0.f, 1.f);
        const F32 base = master * loud * gust * (1.f - 0.7f * under);

        // The floor: the whole of it out in the open, a muffled share of it from under a roof.
        const F32 floorHF = llmax(0.02f, under > 0.5f ? 0.05f : lerp(mTuning.indoorHF, 1.f, std::pow(sky, 1.5f)));
        const F32 floorGain = base * mTuning.floorGain * (sky + (1.f - sky) * FLOOR_UNDER_ROOF) * (mEfx.ok ? 1.f : 0.45f + 0.55f * floorHF);
        mFloor[0].setLoopGain(floorGain * std::sqrt(1.f - heavy), mRandom.uni());
        mFloor[1].setLoopGain(floorGain * std::sqrt(heavy), mRandom.uni());
        mFloor[0].setFilter(mEfx, floorHF);
        mFloor[1].setFilter(mEfx, floorHF);

        // The roof: straight above, louder the lower it is.
        const F32 height = llclamp(mSmooth.roofHeight, 1.f, 12.f);
        const F32 heightGain = lerp(1.4f, 0.55f, llclamp((height - 2.f) / 10.f, 0.f, 1.f));
        const F32 roofGain = base * mTuning.roofGain * (1.f - sky) * (1.f - under) * heightGain;
        const LLVector3 above = mFrame.local(LLVector3(0.f, 0.f, height));
        for (U32 k = 0; k < ROOF_KINDS; ++k)
        {
            mRoof[k].setLoopGain(roofGain * mSmooth.roofShare[k], mRandom.uni());
            mRoof[k].setPosition(above);
        }

        // The openings: the rain outside, from where the wall lets it in.
        for (S32 i = 0; i < MAX_OPENINGS; ++i)
        {
            OpeningSlot& slot = mSlot[i];
            slot.weight = approach(slot.weight, slot.target, dt, SURROUND_SECONDS);
            if (slot.weight < 0.003f)
            {
                slot.weight = 0.f;
            }
            const F32 gain = base * (1.f - sky) * (1.f - under) * slot.weight * 0.8f / (1.f + 0.1f * slot.distance) * (mEfx.ok ? 1.f : 0.45f + 0.55f * OPENING_HF);
            mOpening[i].setLoopGain(gain, mRandom.uni());
            mOpening[i].setFilter(mEfx, OPENING_HF);
            mOpening[i].setPosition(mFrame.local(slot.dir * slot.distance));
        }

        spawnDrop(dt, master * (1.f - under), loud * gust);
    }

    // A drop now and then, near the ground, out in the open (the rate follows the rain and the sky above).
    void Engine::spawnDrop(F32 dt, F32 master, F32 loud)
    {
        const F32 sky = mSmooth.skyOpen;
        if (sky < 0.3f || master < GAIN_ON || mTuning.dropRate <= 0.f || mAmount < 0.02f)
        {
            return;
        }
        const F32 rate = mTuning.dropRate * (1.f + 8.f * std::pow(mAmount, 1.5f)) * sky;      // per second
        if (mRandom.uni() >= rate * dt)
        {
            return;
        }
        Voice* free = nullptr;
        for (Voice& v : mDrop)
        {
            ALint state = AL_STOPPED;
            alGetSourcei(v.source, AL_SOURCE_STATE, &state);
            if (state != AL_PLAYING)
            {
                free = &v;
                break;
            }
        }
        if (!free)
        {
            return;
        }
        const F32 angle = mRandom.uni() * 6.2832f;
        const F32 distance = 1.5f + mRandom.uni() * 5.5f;
        LLVector3 spot = mEye + LLVector3(std::cos(angle) * distance, std::sin(angle) * distance, 0.f);
        const F32 ground = LLWorld::getInstance()->resolveLandHeightAgent(spot);
        const F32 drop = mEye.mV[2] - ground;
        if (!(drop > -2.f && drop < 25.f))
        {
            return;     // high above the ground, or no ground here: nothing near to land on
        }
        spot.mV[2] = ground;
        const LLVector3 toDrop = spot - mEye;
        const F32 gain = llclamp(master * 0.9f * (0.25f + 0.5f * mRandom.uni()) * llmin(loud, 1.f) / (1.f + 0.12f * toDrop.length()), 0.f, 1.f);
        if (gain < GAIN_ON)
        {
            return;
        }
        const U32 variant = (U32)(mRandom.uni() * (F32)DROP_VARIANTS) % DROP_VARIANTS;
        alSourcei(free->source, AL_BUFFER, (ALint)mBank.buffer(BUFFER_DROP + variant));
        alSourcef(free->source, AL_PITCH, 0.85f + 0.4f * mRandom.uni());
        alSourcef(free->source, AL_GAIN, gain);
        const LLVector3 local = mFrame.local(toDrop);
        alSource3f(free->source, AL_POSITION, local.mV[0], local.mV[1], local.mV[2]);
        alSourcePlay(free->source);
    }

    // "RainAudio: open=0.12 roof=metal 3.2m openings=1", when it changed and not oftener than every 2 seconds.
    void Engine::logSurroundings(const Openness& open)
    {
        U32 kind = ROOF_METAL;
        for (U32 k = 1; k < ROOF_KINDS; ++k)
        {
            if (open.roofShare[k] > open.roofShare[kind])
            {
                kind = k;
            }
        }
        const S32 sky = (S32)(open.skyOpen * 10.f);
        const S32 shownKind = open.roofHeight > 0.f ? (S32)kind : -1;
        const S32 height = (S32)(open.roofHeight / 2.f);
        if (sky == mLastLogSky && shownKind == mLastLogKind && open.openingCount == mLastLogOpenings && height == mLastLogHeight)
        {
            return;
        }
        if (mTime - mLastLog < 2.0)
        {
            return;
        }
        mLastLogSky = sky;
        mLastLogKind = shownKind;
        mLastLogOpenings = open.openingCount;
        mLastLogHeight = height;
        mLastLog = mTime;
        static const char* const NAMES[ROOF_KINDS] = { "metal", "wood", "stone" };
        LL_INFOS("RainAudio") << "open=" << open.skyOpen << " roof=" << (open.roofHeight > 0.f ? NAMES[kind] : "none") << " " << open.roofHeight
                              << "m openings=" << open.openingCount << LL_ENDL;
    }

    bool Engine::openness(Openness& out) const
    {
        if (mState == State::Off || !mTuning.occlusion)
        {
            return false;
        }
        out = mProbe.result();
        return true;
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
        mState = State::Off;
    }
}

bool rainOpenness(Openness& out)
{
    return sEngine.openness(out);
}

void update()
{
    sEngine.update();
    thunder::update();
}

void shutdown()
{
    sEngine.shutdown();
    thunder::shutdown();
}
}
