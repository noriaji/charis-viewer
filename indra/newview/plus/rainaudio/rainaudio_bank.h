/**
 * @file rainaudio_bank.h
 * @brief The clips a sound is made of (rain, thunder), made once on a worker thread and then held in OpenAL
 *        buffers; shared by rainaudio.cpp and thunder.cpp.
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

#ifndef PLUS_RAINAUDIO_BANK_H
#define PLUS_RAINAUDIO_BANK_H

#include "rainaudio_impl.h"

#include "llerror.h"

#include "al.h"
#include "alc.h"

#include <atomic>
#include <memory>
#include <thread>

namespace plus::rainaudio
{
    enum class BankState : U8
    {
        None,           // not made yet
        Making,         // the worker is at it
        Ready,          // in OpenAL buffers
        Failed          // the buffers could not be made: no sound until the audio context changes (drop())
    };

    // A bank of `N` clips (`Bank` has them): prepare() starts the worker, polls it, and puts the clips into
    // OpenAL buffers when it is done. Main thread only; the worker touches nothing but the bank (no OpenAL).
    template <class Bank, U32 N>
    class BankLoader
    {
    public:
        // `synth` fills the bank (looking at `cancel` between clips); `collect` points at its N clips, in buffer order.
        using Synth = void (*)(Bank&, const std::atomic<bool>&);
        using Collect = void (*)(const Bank&, const Clip* (&clips)[N]);

        BankLoader(Synth synth, Collect collect, const char* what) : mSynth(synth), mCollect(collect), mWhat(what) {}

        ~BankLoader()
        {
            stopWorker();       // a thread still joinable at exit would end the program
        }

        BankState state() const { return mState; }
        ALuint buffer(U32 i) const { return mBuffers[i]; }
        F32 seconds(U32 i) const { return mSeconds[i]; }        // each clip's length

        // The first call starts the worker (a few tenths of a second), the later ones look whether it is done
        // and put the clips into buffers. True once they are ready (state() says why not otherwise).
        bool prepare()
        {
            switch (mState)
            {
            case BankState::Ready:
                return true;
            case BankState::Failed:
                return false;
            case BankState::None:
                start();
                return false;
            case BankState::Making:
                if (!mDone.load(std::memory_order_acquire))
                {
                    return false;
                }
                finish();
                return mState == BankState::Ready;
            }
            return false;
        }

        // The clips are let go: the worker is stopped (cancelled, joined), the buffers deleted if the audio
        // context they were made in still lives (`contextLives`: after the audio engine's own shutdown, or when
        // the context was made again, they went with it and a call would hit another context), and the state
        // is None again (also from Failed: the setting that switches the sound off drops it, and the next
        // start makes it again).
        void drop(bool contextLives)
        {
            stopWorker();
            mBank.reset();
            mDone.store(false);
            if (mState == BankState::Ready && contextLives)
            {
                alDeleteBuffers((ALsizei)N, mBuffers);
                alGetError();
            }
            for (ALuint& b : mBuffers)
            {
                b = 0;
            }
            mState = BankState::None;
        }

    private:
        void stopWorker()
        {
            if (mWorker.joinable())
            {
                mCancel.store(true);
                mWorker.join();
            }
            mCancel.store(false);
        }

        void start()
        {
            mBank = std::make_unique<Bank>();
            mDone.store(false);
            mFailed.store(false);
            mCancel.store(false);
            try
            {
                mWorker = std::thread([this]()
                {
                    try
                    {
                        mSynth(*mBank, mCancel);
                    }
                    catch (...)
                    {
                        mFailed.store(true);
                    }
                    mDone.store(true, std::memory_order_release);
                });
            }
            catch (...)
            {
                LL_WARNS("RainAudio") << "The " << mWhat << "'s worker thread could not be started; there will be no " << mWhat << LL_ENDL;
                mBank.reset();
                mState = BankState::Failed;
                return;
            }
            mState = BankState::Making;
        }

        void finish()
        {
            mWorker.join();
            if (mFailed.load())
            {
                LL_WARNS("RainAudio") << "The " << mWhat << " could not be made (out of memory?); there will be no " << mWhat << LL_ENDL;
                mBank.reset();
                mState = BankState::Failed;
                return;
            }
            alGetError();
            alGenBuffers((ALsizei)N, mBuffers);
            bool ok = alGetError() == AL_NO_ERROR;
            const Clip* clips[N] = {};
            mCollect(*mBank, clips);
            for (U32 b = 0; ok && b < N; ++b)
            {
                const Clip& clip = *clips[b];
                if (clip.samples.empty())
                {
                    ok = false;
                    break;
                }
                mSeconds[b] = (F32)(clip.samples.size() / clip.channels) / (F32)SAMPLE_RATE;
                alBufferData(mBuffers[b], clip.channels == 2 ? AL_FORMAT_STEREO16 : AL_FORMAT_MONO16, clip.samples.data(),
                             (ALsizei)(clip.samples.size() * sizeof(S16)), (ALsizei)SAMPLE_RATE);
                ok = alGetError() == AL_NO_ERROR;
            }
            mBank.reset();
            if (!ok)
            {
                LL_WARNS("RainAudio") << "The " << mWhat << " could not be put into OpenAL buffers; there will be no " << mWhat << LL_ENDL;
                alDeleteBuffers((ALsizei)N, mBuffers);
                alGetError();
                for (ALuint& b : mBuffers)
                {
                    b = 0;
                }
                mState = BankState::Failed;
                return;
            }
            mState = BankState::Ready;
            LL_INFOS("RainAudio") << "The " << mWhat << " is made (" << N << " clips in buffers)" << LL_ENDL;
        }

        Synth mSynth;
        Collect mCollect;
        const char* mWhat;
        BankState mState = BankState::None;
        ALuint mBuffers[N] = {};
        F32 mSeconds[N] = {};
        std::unique_ptr<Bank> mBank;
        std::thread mWorker;
        std::atomic<bool> mDone{ false };
        std::atomic<bool> mFailed{ false };         // the worker threw (an allocation that failed)
        std::atomic<bool> mCancel{ false };
    };
}

#endif // PLUS_RAINAUDIO_BANK_H
