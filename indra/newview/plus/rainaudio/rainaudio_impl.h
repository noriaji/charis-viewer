/**
 * @file rainaudio_impl.h
 * @brief The rain's sound, the parts shared by its files: the synthesised
 *        clips (rainsynth.cpp) and the measuring of the surroundings
 *        (rainprobe.cpp). Nothing in here touches OpenAL.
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

#ifndef PLUS_RAINAUDIO_IMPL_H
#define PLUS_RAINAUDIO_IMPL_H

#include "v3math.h"

#include <atomic>
#include <cmath>
#include <vector>

namespace plus::rainaudio
{
    constexpr U32 SAMPLE_RATE = 22050;

    // What a roof is made of, as far as the sound goes.
    enum RoofKind : U8
    {
        ROOF_METAL = 0,     // metal, glass: hard and ringing
        ROOF_WOOD = 1,      // wood and soft materials: dull
        ROOF_STONE = 2,     // stone, terrain, trees, anything else: a short tick
        ROOF_KINDS = 3
    };

    constexpr U32 DROP_VARIANTS = 8;
    constexpr S32 MAX_OPENINGS = 3;

    // One synthesised sound: 16 bit samples, interleaved when stereo.
    struct Clip
    {
        std::vector<S16> samples;
        U32 channels = 1;
    };

    // Everything the synthesis makes. Loops are made to join without a seam,
    // and their lengths differ (11.0, 12.7, 9.3, 10.0, 10.7 and 9.7 seconds), so the
    // layers' repeats do not line up.
    struct Bank
    {
        Clip floorLight;                // rain on the ground, a drizzle to rain (stereo)
        Clip floorHeavy;                // rain on the ground, a downpour (stereo)
        Clip opening;                   // rain outside, heard through an opening (mono, placed)
        Clip roof[ROOF_KINDS];          // rain on a roof, by what it is made of (mono)
        Clip drops[DROP_VARIANTS];      // a single drop (mono)
    };

    // Synthesis helpers (rainsynth.cpp, thundersynth.cpp).
    constexpr F32 TWO_PI_F = 6.28318530718f;
    constexpr F32 RATE = (F32)SAMPLE_RATE;

    // xorshift32: the same sound every start.
    class Rng
    {
    public:
        explicit Rng(U32 seed) : mState(seed ? seed : 1u) {}
        U32 next()
        {
            mState ^= mState << 13;
            mState ^= mState >> 17;
            mState ^= mState << 5;
            return mState;
        }
        F32 uni() { return (F32)(next() >> 8) * (1.f / 16777216.f); }   // [0, 1)
        F32 sym() { return uni() * 2.f - 1.f; }                          // [-1, 1)
    private:
        U32 mState;
    };

    // Rounds a stretch of samples into 16 bit: scaled to `rms`, softly clipped.
    inline void convert(const std::vector<F32>& left, const std::vector<F32>* right, F32 rms, Clip& out)
    {
        F64 sum = 0.0;
        for (F32 v : left)
        {
            sum += (F64)v * v;
        }
        U32 count = (U32)left.size();
        if (right)
        {
            for (F32 v : *right)
            {
                sum += (F64)v * v;
            }
            count += (U32)right->size();
        }
        const F32 level = count ? (F32)std::sqrt(sum / count) : 0.f;
        const F32 scale = level > 1e-6f ? rms / level : 0.f;

        out.channels = right ? 2 : 1;
        out.samples.resize(left.size() * out.channels);
        for (size_t i = 0; i < left.size(); ++i)
        {
            const F32 l = std::tanh(left[i] * scale);
            out.samples[i * out.channels] = (S16)(l * 30000.f);
            if (right)
            {
                out.samples[i * 2 + 1] = (S16)(std::tanh((*right)[i] * scale) * 30000.f);
            }
        }
    }

    // Worker thread: makes the whole bank (no OpenAL, no viewer state). `cancel`
    // is looked at between clips; the bank is then incomplete and is dropped.
    void synthesizeBank(Bank& out, const std::atomic<bool>& cancel);

    // The thunder (research/401): clips made at the first stroke, on the same kind of worker. None of them loops.
    constexpr U32 CRACK_VARIANTS = 3;       // the sharp crack of a stroke close by
    constexpr U32 RUMBLE_VARIANTS = 4;      // the low roll that follows it (2.8 to 5.8 seconds)
    constexpr U32 DISTANT_VARIANTS = 3;     // a far stroke: the low growl only (6 to 8 seconds)

    struct ThunderBank
    {
        Clip crack[CRACK_VARIANTS];
        Clip rumble[RUMBLE_VARIANTS];
        Clip distant[DISTANT_VARIANTS];
    };

    // Worker thread: makes the whole thunder bank (no OpenAL, no viewer state); as synthesizeBank.
    void synthesizeThunder(ThunderBank& out, const std::atomic<bool>& cancel);

    // A direction the rain is heard from through an opening in the walls.
    struct Opening
    {
        LLVector3 dir;          // unit, world axes, from the ear
        F32 distance = 5.f;     // to the wall around the opening (m)
        F32 weight = 0.f;       // 0..1: the share of the horizon it spans
    };

    // What the surroundings let the rain through (Probe::result()).
    struct Openness
    {
        F32 skyOpen = 1.f;                  // 0..1: how much of the sky above can be seen
        F32 roofHeight = 0.f;               // m: the height of the roof over the ear (0 while there is none)
        F32 roofShare[ROOF_KINDS] = {};     // what the roof is made of; sums to 1 while there is a roof
        S32 openingCount = 0;
        Opening opening[MAX_OPENINGS];
    };

    // The measuring: 20 rays from the ear (12 into the upper half of the sky,
    // 8 along the horizon), 25 m long, 4 of them every 0.2 seconds, one round in a
    // second. Main thread only (it walks the spatial partitions).
    class Probe
    {
    public:
        // The state back to "open air, nothing measured".
        void reset();

        // Every frame. `measure` false (teleporting, no region, off): nothing is
        // cast and the last result stays. `eye` is the ear in agent coordinates.
        void update(F32 dt, bool measure, const LLVector3& eye);

        const Openness& result() const { return mResult; }

        // What was measured may be from somewhere else (the calls stopped for a while): all 20 rays
        // are cast again at the next measure.
        void markStale() { mStale = true; }

        // Bumps when a new result was made (the engine matches openings then).
        U32 serial() const { return mSerial; }

    private:
        void castOne(U32 index, const LLVector3& eye);
        void summarize();

        static constexpr U32 RAYS = 20;
        static constexpr U32 UPPER_RAYS = 12;       // the first 12 look up, the last 8 along the horizon
        static constexpr U32 RAYS_PER_TICK = 4;

        struct Ray
        {
            bool blocked = false;
            F32 distance = 0.f;
            RoofKind kind = ROOF_STONE;
        };

        Ray mRay[RAYS];
        U32 mNext = 0;                  // the next ray to cast
        F32 mTick = 0.f;                // time since the last 4
        bool mStale = true;             // nothing measured yet, or not measured for a while: all 20 are cast at once
        Openness mResult;
        U32 mSerial = 0;
    };

    // The thunder borrows what the rain sound's probe found while the rain sound runs (rainaudio.cpp; both
    // would cast the same rays): false while the rain sound is off or does not look at the walls.
    bool rainOpenness(Openness& out);
}

#endif // PLUS_RAINAUDIO_IMPL_H
