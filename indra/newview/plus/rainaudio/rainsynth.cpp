/**
 * @file rainsynth.cpp
 * @brief The rain's sound is made, not recorded (research/400): noise shaped into
 *        the hiss of rain on the ground, impulses ringing as drops on a roof,
 *        and single drops. Runs once on a worker thread.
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

#include "llviewerprecompiledheaders.h"

#include "rainaudio_impl.h"

#include <cmath>

namespace plus::rainaudio
{
namespace
{
    // A loop of `length` samples from a stretch of `length + join` that goes on past its end:
    // the first `join` samples fade over to the stretch's tail, so the end runs into the start
    // without a seam.
    std::vector<F32> loopOf(const std::vector<F32>& stretch, U32 length, U32 join)
    {
        std::vector<F32> out(stretch.begin(), stretch.begin() + length);
        for (U32 i = 0; i < join; ++i)
        {
            const F32 t = 1.5707963f * (F32)i / (F32)join;
            out[i] = stretch[i] * std::sin(t) + stretch[length + i] * std::cos(t);
        }
        return out;
    }

    // What one stretch of rain on the ground is made of.
    struct FloorShape
    {
        F32 body;           // pink noise: the sheet of rain
        F32 hiss;           // high noise: the drops' sizzle
        F32 rumble;         // low noise: heavy rain's roar
        F32 clickRate;      // drops per second that stand out
        F32 clickLevel;
        F32 swell;          // the slow swelling and fading, 0..1
    };

    std::vector<F32> floorChannel(F32 seconds, const FloorShape& shape, U32 seed)
    {
        Rng rng(seed);
        const U32 length = (U32)(seconds * RATE);
        const U32 join = SAMPLE_RATE / 2;
        const U32 total = length + join;
        std::vector<F32> x(total);

        const F32 phase1 = rng.uni() * TWO_PI_F;
        const F32 phase2 = rng.uni() * TWO_PI_F;
        F32 b0 = 0.f, b1 = 0.f, b2 = 0.f, b3 = 0.f, b4 = 0.f, b5 = 0.f, b6 = 0.f;   // pink noise (Kellet)
        F32 previous = 0.f;
        F32 hissLow = 0.f;
        F32 rumbleLow = 0.f;
        for (U32 i = 0; i < total; ++i)
        {
            const F32 w = rng.sym();
            b0 = 0.99886f * b0 + w * 0.0555179f;
            b1 = 0.99332f * b1 + w * 0.0750759f;
            b2 = 0.96900f * b2 + w * 0.1538520f;
            b3 = 0.86650f * b3 + w * 0.3104856f;
            b4 = 0.55000f * b4 + w * 0.5329522f;
            b5 = -0.7616f * b5 - w * 0.0168980f;
            const F32 pink = b0 + b1 + b2 + b3 + b4 + b5 + b6 + w * 0.5362f;
            b6 = w * 0.115926f;

            hissLow += 0.55f * ((w - previous) - hissLow);      // the differenced noise, its top rounded off
            previous = w;
            rumbleLow += 0.03f * (w - rumbleLow);               // about 100 Hz

            const F32 t = (F32)i / RATE;
            const F32 swell = 1.f + shape.swell * (0.6f * std::sin(TWO_PI_F * 0.31f * t + phase1) + 0.4f * std::sin(TWO_PI_F * 0.83f * t + phase2));
            x[i] = (pink * shape.body * 0.25f + hissLow * shape.hiss + rumbleLow * shape.rumble * 4.f) * swell;
        }

        // Drops that stand out: a click, each its own size and brightness.
        const U32 clickLength = 48;
        const F32 chance = shape.clickRate / RATE;
        for (U32 i = 0; i < total; ++i)
        {
            if (rng.uni() >= chance)
            {
                continue;
            }
            const F32 a = shape.clickLevel * (0.1f + rng.uni() * rng.uni());
            const F32 decay = 3.f + rng.uni() * 7.f;            // 3 to 10 samples
            F32 lowpass = 0.f;
            const F32 bright = 0.3f + rng.uni() * 0.7f;
            for (U32 k = 0; k < clickLength && i + k < total; ++k)
            {
                lowpass += bright * (rng.sym() - lowpass);
                x[i + k] += a * lowpass * std::exp(-(F32)k / decay);
            }
        }
        return loopOf(x, length, join);
    }

    void makeFloor(Clip& out, F32 seconds, const FloorShape& shape, U32 seed)
    {
        const std::vector<F32> left = floorChannel(seconds, shape, seed);
        const std::vector<F32> right = floorChannel(seconds, shape, seed * 2654435761u + 17u);
        convert(left, &right, 0.2f, out);
    }

    void makeOpening(Clip& out, F32 seconds, const FloorShape& shape, U32 seed)
    {
        convert(floorChannel(seconds, shape, seed), nullptr, 0.2f, out);
    }

    // What drops ring like on a roof.
    struct RoofShape
    {
        F32 hitsPerSecond;
        F32 baseHz[3];          // the ringing's tones (0: none)
        F32 tau[3];             // each one's decay (seconds)
        F32 tick;               // the noise tick's level
        F32 tickBright;         // 0..1: how bright the tick is
        F32 bed;                // the faint hiss between the hits
    };

    void ring(std::vector<F32>& out, U32 at, F32 hz, F32 tau, F32 amp)
    {
        const U32 length = (U32)(tau * 5.f * RATE);
        const U32 size = (U32)out.size();
        for (U32 k = 0; k < length; ++k)
        {
            const F32 t = (F32)k / RATE;
            out[(at + k) % size] += amp * std::sin(TWO_PI_F * hz * t) * std::exp(-t / tau);
        }
    }

    void makeRoof(Clip& out, F32 seconds, const RoofShape& shape, U32 seed)
    {
        Rng rng(seed);
        const U32 length = (U32)(seconds * RATE);
        std::vector<F32> x(length, 0.f);

        const U32 hits = (U32)(shape.hitsPerSecond * seconds);
        for (U32 h = 0; h < hits; ++h)
        {
            const U32 at = rng.next() % length;
            const F32 cube = rng.uni();
            const F32 amp = 0.08f + cube * cube * cube;         // many soft hits, a few loud ones
            for (U32 m = 0; m < 3; ++m)
            {
                if (shape.baseHz[m] > 0.f)
                {
                    const F32 hz = shape.baseHz[m] * (0.92f + rng.uni() * 0.16f);
                    ring(x, at, hz, shape.tau[m] * (0.8f + rng.uni() * 0.4f), amp / (1.f + (F32)m * 0.6f));
                }
            }
            F32 lowpass = 0.f;
            const F32 bright = 0.15f + shape.tickBright * 0.8f;
            for (U32 k = 0; k < 40; ++k)
            {
                lowpass += bright * (rng.sym() - lowpass);
                x[(at + k) % length] += amp * shape.tick * lowpass * std::exp(-(F32)k / 6.f);
            }
        }

        F32 previous = 0.f;
        F32 hiss = 0.f;
        for (U32 i = 0; i < length; ++i)
        {
            const F32 w = rng.sym();
            hiss += 0.4f * ((w - previous) - hiss);
            previous = w;
            x[i] += hiss * shape.bed;
        }
        // The bed above is not periodic at the seam, but it is white: a step in noise is not heard.
        convert(x, nullptr, 0.16f, out);
    }

    // A single drop: a short tone that rises as the water closes over it.
    void makeDrop(Clip& out, U32 variant)
    {
        Rng rng(0x5eed + variant * 7919u);
        const U32 length = (U32)(0.2f * RATE);
        std::vector<F32> x(length, 0.f);
        const F32 base = 900.f + (F32)variant * 170.f;
        const F32 tau = 0.014f + 0.005f * (F32)(variant % 3);
        F32 phase = 0.f;
        for (U32 i = 0; i < length; ++i)
        {
            const F32 t = (F32)i / RATE;
            const F32 hz = base * (1.f + 0.9f * (1.f - std::exp(-t / 0.02f)));
            phase += TWO_PI_F * hz / RATE;
            const F32 attack = 1.f - std::exp(-t / 0.0008f);
            F32 v = std::sin(phase) * std::exp(-t / tau) * attack;
            if (i < 24)
            {
                v += 0.4f * rng.sym() * std::exp(-(F32)i / 5.f);    // the tick as it lands
            }
            const U32 left = length - i;
            if (left < 220)
            {
                v *= (F32)left / 220.f;                             // the end must not click
            }
            x[i] = v;
        }
        convert(x, nullptr, 0.25f, out);
    }
}

void synthesizeBank(Bank& out, const std::atomic<bool>& cancel)
{
    // A drizzle: the hiss on top, few drops standing out. A downpour: a body and a roar under it, many drops.
    const FloorShape light = { 0.8f, 0.55f, 0.15f, 60.f, 0.9f, 0.12f };
    const FloorShape heavy = { 1.3f, 0.7f, 0.9f, 260.f, 0.8f, 0.2f };
    const FloorShape distant = { 1.0f, 0.5f, 0.45f, 120.f, 0.5f, 0.18f };
    makeFloor(out.floorLight, 11.0f, light, 0x1001u);
    if (cancel.load(std::memory_order_relaxed)) { return; }
    makeFloor(out.floorHeavy, 12.7f, heavy, 0x2002u);
    if (cancel.load(std::memory_order_relaxed)) { return; }
    makeOpening(out.opening, 9.3f, distant, 0x3003u);
    if (cancel.load(std::memory_order_relaxed)) { return; }

    // Metal and glass ring high and long, wood is dull and short, stone is a tick.
    const RoofShape metal = { 75.f, { 1500.f, 2350.f, 3400.f }, { 0.030f, 0.020f, 0.012f }, 0.5f, 0.9f, 0.10f };
    const RoofShape wood  = { 60.f, { 420.f, 780.f, 0.f },     { 0.012f, 0.007f, 0.f },     0.7f, 0.3f, 0.06f };
    const RoofShape stone = { 90.f, { 150.f, 0.f, 0.f },       { 0.012f, 0.f, 0.f },        1.0f, 0.6f, 0.04f };
    makeRoof(out.roof[ROOF_METAL], 10.0f, metal, 0x4004u);
    makeRoof(out.roof[ROOF_WOOD], 10.7f, wood, 0x5005u);
    makeRoof(out.roof[ROOF_STONE], 9.7f, stone, 0x6006u);
    for (U32 v = 0; v < DROP_VARIANTS; ++v)
    {
        if (cancel.load(std::memory_order_relaxed)) { return; }
        makeDrop(out.drops[v], v);
    }
}
}
