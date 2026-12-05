/**
 * @file thundersynth.cpp
 * @brief The thunder is made, not recorded (research/401): a crack (a few bursts of bright noise, a
 *        thump), a low roll (noise through a falling low-pass, under a string of swells) and a far
 *        growl (the same, lower and slower). Runs once on a worker thread.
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
    // The two-pole low-pass's coefficient for a corner frequency.
    F32 coefficient(F32 hz)
    {
        return 1.f - std::exp(-TWO_PI_F * hz / RATE);
    }

    // A swell: rises over `attack`, falls back over `decay` (seconds); 0 before it starts.
    F32 swell(F32 since, F32 attack, F32 decay)
    {
        return since < 0.f ? 0.f : (1.f - std::exp(-since / attack)) * std::exp(-since / decay);
    }

    // The last `seconds` of a clip fade to nothing (a clip that ends on a step clicks).
    void fadeOut(std::vector<F32>& x, F32 seconds)
    {
        const U32 length = llmin((U32)(seconds * RATE), (U32)x.size());
        for (U32 i = 0; i < length; ++i)
        {
            const F32 t = (F32)i / (F32)length;
            x[x.size() - 1 - i] *= 0.5f - 0.5f * std::cos(3.14159265f * t);
        }
    }

    // The crack: the stroke's own sound. The channel breaks into a string of bursts of noise in the first
    // third of a second (the jagged tearing), a thump under it, and a short bright tail.
    void makeCrack(Clip& out, U32 variant)
    {
        Rng rng(0x7001u + variant * 104729u);
        const F32 seconds = 1.1f + 0.15f * (F32)variant;
        const U32 length = (U32)(seconds * RATE);
        std::vector<F32> x(length, 0.f);

        const U32 bursts = 5 + variant * 2;
        for (U32 b = 0; b < bursts; ++b)
        {
            const U32 start = b == 0 ? 0 : (U32)(rng.uni() * 0.34f * RATE);
            const F32 amp = b == 0 ? 1.f : 0.7f * (0.3f + 0.7f * rng.uni()) / (1.f + 0.15f * (F32)b);
            const F32 tau = 0.012f + 0.04f * rng.uni();
            const F32 bright = 0.35f + 0.55f * rng.uni();
            F32 lowpass = 0.f;
            const U32 run = (U32)(tau * 6.f * RATE);
            for (U32 i = 0; i < run && start + i < length; ++i)
            {
                const F32 t = (F32)i / RATE;
                lowpass += bright * (rng.sym() - lowpass);
                x[start + i] += amp * lowpass * (1.f - std::exp(-t / 0.0007f)) * std::exp(-t / tau);
            }
        }

        F32 a = 0.f, c = 0.f;                       // the tail: noise through a low-pass that closes
        F32 phase = 0.f;
        for (U32 i = 0; i < length; ++i)
        {
            const F32 t = (F32)i / RATE;
            const F32 k = coefficient(250.f + 650.f * std::exp(-t / 0.25f));
            a += k * (rng.sym() - a);
            c += k * (a - c);
            const F32 hz = 45.f + 50.f * std::exp(-t / 0.08f);
            phase += TWO_PI_F * hz / RATE;
            x[i] += 3.f * c * std::exp(-t / 0.28f) + 0.35f * std::sin(phase) * std::exp(-t / 0.12f) * (1.f - std::exp(-t / 0.002f));
        }
        fadeOut(x, 0.15f);
        convert(x, nullptr, 0.1f, out);
    }

    // The roll and the growl: noise through two low-pass poles whose corner falls over the clip, shaped by a
    // string of swells (each its own size) under a slow decay. `lowStart` to `lowEnd` is the corner in Hz.
    struct RollShape
    {
        F32 seconds;
        U32 swells;
        F32 lowStart;
        F32 lowEnd;
        F32 attackMin, attackMax;       // a swell's rise (seconds)
        F32 decayMin, decayMax;         // and its fall
        F32 onset;                      // the clip's own rise at the start
        F32 spread;                     // the swells start within this share of the clip
        F32 outro;                      // seconds of fade at the end
    };

    void makeRoll(Clip& out, const RollShape& shape, U32 seed, F32 rms)
    {
        Rng rng(seed);
        const U32 length = (U32)(shape.seconds * RATE);

        struct Swell { F32 start, amp, attack, decay; };
        std::vector<Swell> swells(shape.swells);
        for (U32 s = 0; s < shape.swells; ++s)
        {
            swells[s].start = s == 0 ? 0.05f : rng.uni() * shape.spread * shape.seconds;
            swells[s].amp = 0.4f + 0.6f * rng.uni();
            swells[s].attack = shape.attackMin + (shape.attackMax - shape.attackMin) * rng.uni();
            swells[s].decay = shape.decayMin + (shape.decayMax - shape.decayMin) * rng.uni();
        }
        const F32 flutterPhase = rng.uni() * TWO_PI_F;

        std::vector<F32> x(length);
        F32 a = 0.f, b = 0.f;
        for (U32 i = 0; i < length; ++i)
        {
            const F32 t = (F32)i / RATE;
            const F32 along = t / shape.seconds;
            const F32 hz = shape.lowStart * std::pow(shape.lowEnd / shape.lowStart, along);
            const F32 k = coefficient(hz);
            a += k * (rng.sym() - a);
            b += k * (a - b);

            F32 level = 0.15f;
            for (const Swell& s : swells)
            {
                level += s.amp * swell(t - s.start, s.attack, s.decay);
            }
            const F32 flutter = 1.f + 0.15f * std::sin(TWO_PI_F * 1.3f * t + flutterPhase);
            x[i] = b * level * flutter * std::exp(-t / (0.7f * shape.seconds)) * (1.f - std::exp(-t / shape.onset));
        }
        fadeOut(x, shape.outro);
        convert(x, nullptr, rms, out);
    }
}

void synthesizeThunder(ThunderBank& out, const std::atomic<bool>& cancel)
{
    for (U32 v = 0; v < CRACK_VARIANTS; ++v)
    {
        makeCrack(out.crack[v], v);
        if (cancel.load(std::memory_order_relaxed)) { return; }
    }
    // A roll under a crack: swells of a few tenths of a second, a corner that falls to a deep rumble.
    for (U32 v = 0; v < RUMBLE_VARIANTS; ++v)
    {
        const RollShape roll = { 2.8f + (F32)v, 3 + v * 2, 260.f, 70.f, 0.12f, 0.35f, 0.5f, 1.1f, 0.02f, 0.7f, 0.4f };
        makeRoll(out.rumble[v], roll, 0x7101u + v * 7919u, 0.22f);
        if (cancel.load(std::memory_order_relaxed)) { return; }
    }
    // A far stroke: only the deep part is left, slow to rise and slow to go.
    for (U32 v = 0; v < DISTANT_VARIANTS; ++v)
    {
        const RollShape growl = { 6.f + (F32)v, 3 + v, 110.f, 50.f, 0.4f, 0.9f, 1.2f, 2.2f, 0.35f, 0.6f, 0.8f };
        makeRoll(out.distant[v], growl, 0x7201u + v * 7919u, 0.25f);
        if (cancel.load(std::memory_order_relaxed)) { return; }
    }
}
}
