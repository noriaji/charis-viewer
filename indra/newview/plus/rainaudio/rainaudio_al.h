/**
 * @file rainaudio_al.h
 * @brief The OpenAL pieces the rain's sound (rainaudio.cpp) and the thunder (thunder.cpp) share: the
 *        low-pass filter, the listener's frame, one source, and two small helpers.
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

#ifndef PLUS_RAINAUDIO_AL_H
#define PLUS_RAINAUDIO_AL_H

#include "llmath.h"
#include "v3math.h"

#include "al.h"
#include "alc.h"
#include "efx.h"

#include <cmath>

namespace plus::rainaudio
{
    constexpr F32 GAIN_ON = 0.004f;             // a loop starts above this and stops below GAIN_OFF
    constexpr F32 GAIN_OFF = 0.002f;

    inline F32 clean(F32 value, F32 low, F32 high, F32 fallback)
    {
        return llfinite(value) ? llclamp(value, low, high) : fallback;
    }

    inline F32 approach(F32 current, F32 target, F32 dt, F32 seconds)
    {
        return current + (target - current) * (1.f - std::exp(-dt / seconds));
    }

    // The Effects extension's low-pass filter (without it a dulled sound is only made quieter).
    struct Efx
    {
        bool ok = false;
        ALuint filter = 0;
        LPALGENFILTERS genFilters = nullptr;
        LPALDELETEFILTERS deleteFilters = nullptr;
        LPALFILTERI filteri = nullptr;
        LPALFILTERF filterf = nullptr;

        void init(ALCdevice* device)
        {
            ok = false;
            if (!device || !alcIsExtensionPresent(device, "ALC_EXT_EFX"))
            {
                return;
            }
            genFilters = (LPALGENFILTERS)alGetProcAddress("alGenFilters");
            deleteFilters = (LPALDELETEFILTERS)alGetProcAddress("alDeleteFilters");
            filteri = (LPALFILTERI)alGetProcAddress("alFilteri");
            filterf = (LPALFILTERF)alGetProcAddress("alFilterf");
            if (!genFilters || !deleteFilters || !filteri || !filterf)
            {
                return;
            }
            alGetError();
            genFilters(1, &filter);
            if (alGetError() != AL_NO_ERROR || filter == 0)
            {
                filter = 0;
                return;
            }
            filteri(filter, AL_FILTER_TYPE, AL_FILTER_LOWPASS);
            if (alGetError() != AL_NO_ERROR)
            {
                deleteFilters(1, &filter);
                alGetError();
                filter = 0;
                return;
            }
            ok = true;
        }

        // The filter's object is lent to one source after another; a source takes a copy of its values.
        void attach(ALuint source, F32 hf) const
        {
            if (hf >= 0.98f)
            {
                alSourcei(source, AL_DIRECT_FILTER, AL_FILTER_NULL);
                return;
            }
            filterf(filter, AL_LOWPASS_GAIN, 1.f);
            filterf(filter, AL_LOWPASS_GAINHF, hf);
            alSourcei(source, AL_DIRECT_FILTER, (ALint)filter);
        }

        void destroy()
        {
            if (filter && deleteFilters)
            {
                deleteFilters(1, &filter);
            }
            filter = 0;
            ok = false;
        }
    };

    // The audio context the sound's objects were made in.
    class ContextWatch
    {
    public:
        // True while there is a context. When it is not the one the objects were made in (the audio engine
        // started over), `forget` runs first: what was held went with the old one.
        template <class Fn>
        bool ok(Fn forget)
        {
            ALCcontext* current = alcGetCurrentContext();
            if (current != mContext)
            {
                forget();
                mContext = current;
            }
            return current != nullptr;
        }

        ALCcontext* context() const { return mContext; }

        // The context the objects were made in still lives (after the audio engine's own shutdown it is gone,
        // and a call would hit another one).
        bool lives() const { return mContext && mContext == alcGetCurrentContext(); }

    private:
        ALCcontext* mContext = nullptr;
    };

    // The listener's axes, to put a direction in the listener's own frame (the sources are
    // relative to the listener: no world position, so no float trouble far from the origin).
    struct ListenerFrame
    {
        LLVector3 at, up, right;

        void set(const LLVector3& atAxis, const LLVector3& upAxis)
        {
            at = atAxis;
            up = upAxis;
            right = at % up;
            right.normalize();
        }

        // OpenAL's frame: x right, y up, -z ahead.
        LLVector3 local(const LLVector3& v) const
        {
            return LLVector3(v * right, v * up, -(v * at));
        }
    };

    struct Voice
    {
        ALuint source = 0;
        bool playing = false;
        F32 gain = 0.f;
        F32 hf = 1.f;
        F32 seconds = 0.f;          // the loop's length
        LLVector3 position;

        bool create(ALuint buffer, bool loop, F32 loopSeconds)
        {
            seconds = loopSeconds;
            alGenSources(1, &source);
            if (alGetError() != AL_NO_ERROR || source == 0)
            {
                source = 0;
                return false;
            }
            if (buffer)
            {
                alSourcei(source, AL_BUFFER, (ALint)buffer);
            }
            alSourcei(source, AL_LOOPING, loop ? AL_TRUE : AL_FALSE);
            alSourcei(source, AL_SOURCE_RELATIVE, AL_TRUE);
            alSourcef(source, AL_ROLLOFF_FACTOR, 0.f);      // the gains are worked out here
            alSourcef(source, AL_GAIN, 0.f);
            alSource3f(source, AL_POSITION, 0.f, 0.f, 0.f);
            return alGetError() == AL_NO_ERROR;
        }

        void destroy()
        {
            if (source)
            {
                alSourceStop(source);
                alSourcei(source, AL_BUFFER, 0);
                alDeleteSources(1, &source);
            }
            *this = Voice();
        }

        // A loop: starts and stops with its gain (not heard below GAIN_OFF), touched only when the value moved.
        // `phase` (0..1) is where in the loop it starts: three sources on one buffer must not start in step.
        void setLoopGain(F32 g, F32 phase)
        {
            g = llclamp(g, 0.f, 1.f);
            if (!playing)
            {
                if (g < GAIN_ON)
                {
                    return;
                }
                gain = g;
                alSourcef(source, AL_GAIN, g);
                if (seconds > 0.f)
                {
                    alSourcef(source, AL_SEC_OFFSET, llclamp(phase, 0.f, 0.99f) * seconds);
                }
                alSourcePlay(source);
                playing = true;
                return;
            }
            if (g < GAIN_OFF)
            {
                alSourceStop(source);
                playing = false;
                gain = 0.f;
                return;
            }
            if (std::fabs(g - gain) > 0.01f * gain + 0.0005f)
            {
                gain = g;
                alSourcef(source, AL_GAIN, g);
            }
        }

        // A loop the device took away (it was lost and opened again) is stopped for OpenAL while it is
        // still "playing" here: starts it again.
        void revive(F32 phase)
        {
            if (!playing)
            {
                return;
            }
            ALint state = AL_PLAYING;
            alGetSourcei(source, AL_SOURCE_STATE, &state);
            if (state != AL_PLAYING)
            {
                if (seconds > 0.f)
                {
                    alSourcef(source, AL_SEC_OFFSET, llclamp(phase, 0.f, 0.99f) * seconds);     // not all from the start together
                }
                alSourcePlay(source);
            }
        }

        // A one-shot's loudness (and a loop's): touched only when the value moved.
        void setGain(F32 g)
        {
            g = llclamp(g, 0.f, 1.f);
            if (std::fabs(g - gain) > 0.01f * gain + 0.0005f)
            {
                gain = g;
                alSourcef(source, AL_GAIN, g);
            }
        }

        // OpenAL's own word on whether it is sounding (a one-shot ends by itself; a device that was lost stops it too).
        bool sounding() const
        {
            ALint state = AL_STOPPED;
            alGetSourcei(source, AL_SOURCE_STATE, &state);
            return state == AL_PLAYING;
        }

        void setFilter(const Efx& efx, F32 value)
        {
            if (efx.ok && std::fabs(value - hf) > 0.01f)
            {
                hf = value;
                efx.attach(source, value);
            }
        }

        void setPosition(const LLVector3& p)
        {
            if ((p - position).magVecSquared() > 0.0025f)
            {
                position = p;
                alSource3f(source, AL_POSITION, p.mV[0], p.mV[1], p.mV[2]);
            }
        }
    };
}

#endif // PLUS_RAINAUDIO_AL_H
