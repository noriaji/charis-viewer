// Stand-alone test of lightningcore.h (not part of the viewer build):
//   cl /nologo /EHsc /std:c++17 /W4 /WX lightning_test.cpp && lightning_test.exe
#include "lightningcore.h"

#include <algorithm>
#include <cstdio>
#include <vector>

using namespace plus::lightning::core;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); ++failures; } } while (0)

// Runs the core at 30 fps from t0 for seconds. Returns the strokes seen (their times) and the onsets of pulses.
struct Run
{
    std::vector<double> strokes;
    std::vector<double> onsets;
    std::vector<float>  distances;
    float maxFlash = 0.f;
    double lastTime = 0.0;
};

static Run run(Core& core, double t0, double seconds, int mode, int rain, bool allowed = true)
{
    Run r;
    double lastStroke = -1.0;
    for (double t = t0; t < t0 + seconds; t += 1.0 / 30.0)
    {
        core.update(t, allowed, mode, rain);
        if (core.state() == State::Flashing && core.strokeTime() != lastStroke)
        {
            lastStroke = core.strokeTime();
            r.strokes.push_back(lastStroke);
            r.distances.push_back(core.distance());
            for (int i = 0; i < core.pulseCount(); ++i)
            {
                r.onsets.push_back(lastStroke + core.pulse(i).start);
            }
        }
        r.maxFlash = std::max(r.maxFlash, core.flash(t));
        r.lastTime = t;
    }
    return r;
}

int main()
{
    // mean intervals
    CHECK(meanSeconds(3, 2) == 25.0);
    CHECK(meanSeconds(2, 2) == 90.0);
    CHECK(meanSeconds(1, 2) == 0.0);
    CHECK(meanSeconds(3, 0) == 0.0);
    CHECK(meanSeconds(3, 1) > meanSeconds(3, 2));
    CHECK(meanSeconds(3, 3) < meanSeconds(3, 2));

    // pulse shape: zero outside, peak reached at the end of the rise, never above the peak
    {
        const Pulse p{ 0.f, 0.1f, 0.8f };
        CHECK(pulseLevel(p, -0.01f) == 0.f);
        CHECK(pulseLevel(p, 0.1f) == 0.f);
        CHECK(std::fabs(pulseLevel(p, 0.02f) - 0.8f) < 1e-5f);
        float top = 0.f;
        for (float x = 0.f; x < 0.1f; x += 0.001f) { top = std::max(top, pulseLevel(p, x)); }
        CHECK(top <= 0.8f + 1e-5f);
    }

    // no rain / drizzle: nothing, for a long time
    {
        Core core(1);
        Run r = run(core, 0.0, 600.0, 2, 1);
        CHECK(r.strokes.empty());
        CHECK(core.state() == State::Off);
        core = Core(1);
        r = run(core, 0.0, 600.0, 2, 0);
        CHECK(r.strokes.empty());
    }

    // the hysteresis: rain 3 is followed only after HOLD_SECONDS; a flap shorter than that is not followed
    {
        Core core(2);
        core.update(0.0, true, 2, 3);
        CHECK(core.heldRain() == 0 && core.state() == State::Off);
        core.update(4.9, true, 2, 3);
        CHECK(core.heldRain() == 0);
        core.update(5.0, true, 2, 3);
        CHECK(core.heldRain() == 3 && core.state() == State::Armed);
        core.update(6.0, true, 2, 0);       // rain drops out ...
        core.update(9.0, true, 2, 3);       // ... and is back within 5 s: still 3, still Armed
        CHECK(core.heldRain() == 3 && core.state() == State::Armed);
        core.update(9.0 + 4.9, true, 2, 1);
        CHECK(core.heldRain() == 3);
        core.update(9.0 + 4.9 + 5.1, true, 2, 1);
        CHECK(core.heldRain() == 1 && core.state() == State::Off);
    }

    // downpour, standard mode: the mean interval is near 25 s (sample of 2 hours), strokes come
    {
        Core core(3);
        const Run r = run(core, 0.0, 7200.0, 2, 3);
        const double mean = r.strokes.size() > 1 ? (r.strokes.back() - r.strokes.front()) / (double)(r.strokes.size() - 1) : 0.0;
        CHECK(r.strokes.size() > 100);
        CHECK(mean > 20.0 && mean < 32.0);
        // the rain level 2 is slower
        Core core2(3);
        const Run r2 = run(core2, 0.0, 7200.0, 2, 2);
        const double mean2 = (r2.strokes.back() - r2.strokes.front()) / (double)(r2.strokes.size() - 1);
        CHECK(mean2 > 70.0 && mean2 < 115.0);
    }

    // distance: always 0.5 - 8 km; near ones (< 2 km) are a minority in mode 2; none in mode 1
    {
        Core core(4);
        const Run r = run(core, 0.0, 20000.0, 2, 3);
        std::size_t near = 0;
        for (float d : r.distances)
        {
            CHECK(d >= MIN_DISTANCE * 0.999f && d <= MAX_DISTANCE * 1.001f);
            near += d < NEAR_DISTANCE ? 1 : 0;
        }
        CHECK(r.distances.size() > 500);
        CHECK(near > 0 && (double)near / (double)r.distances.size() < 0.3);
        Core core1(4);
        const Run r1 = run(core1, 0.0, 20000.0, 1, 3);
        for (float d : r1.distances) { CHECK(d >= NEAR_DISTANCE * 0.999f); }
        // log-uniform: the 2 - 8 km half has about as many as the 0.5 - 2 km half would (mode 3, near allowed more)
        Core core3(4);
        const Run r3 = run(core3, 0.0, 20000.0, 3, 3);
        std::size_t near3 = 0;
        for (float d : r3.distances) { near3 += d < NEAR_DISTANCE ? 1 : 0; }
        CHECK(near3 > near);
    }

    // photosensitivity: never more than 3 pulse onsets in any 1 s window; a train is under 1 s; peaks bounded
    {
        for (std::uint32_t seed = 1; seed <= 20; ++seed)
        {
            Core core(seed);
            const Run r = run(core, 0.0, 3000.0, 3, 3);
            CHECK(r.maxFlash <= 1.f);
            for (std::size_t i = 0; i < r.onsets.size(); ++i)
            {
                std::size_t in = 0;
                for (std::size_t j = i; j < r.onsets.size() && r.onsets[j] < r.onsets[i] + 1.0; ++j) { ++in; }
                CHECK(in <= 3);
            }
            for (std::size_t i = 1; i < r.strokes.size(); ++i)
            {
                // the next stroke is at least MIN_GAP after the last train ended (a train is < 1 s)
                CHECK(r.strokes[i] - r.strokes[i - 1] >= MIN_GAP_SECONDS);
            }
        }
    }

    // the thunder queue: one per stroke, due = time + distance / 340 (at most 20 s), sorted, popped when due
    {
        Core core(5);
        double t = 0.0;
        std::size_t seen = 0;
        std::size_t popped = 0;
        double lastDue = -1.0;
        for (; t < 4000.0; t += 1.0 / 30.0)
        {
            const State before = core.state();
            const double beforeStroke = core.strokeTime();
            core.update(t, true, 3, 3);
            if (core.state() == State::Flashing && (before != State::Flashing || core.strokeTime() != beforeStroke))
            {
                ++seen;
            }
            CHECK(core.thunderCount() <= QUEUE_MAX);
            for (std::size_t i = 1; i < core.thunderCount(); ++i)
            {
                CHECK(core.thunderAt(i - 1).due <= core.thunderAt(i).due);
            }
            Thunder th;
            while (core.popDueThunder(t, th))
            {
                ++popped;
                CHECK(th.due <= t);
                CHECK(th.due >= lastDue - 20.0);
                lastDue = th.due;
                CHECK(th.distance >= MIN_DISTANCE * 0.999f && th.distance <= MAX_DISTANCE * 1.001f);
                CHECK(th.azimuth >= 0.f && th.azimuth < 6.2832f);
                CHECK(th.strength > 0.f && th.strength <= 1.f);
            }
        }
        CHECK(seen > 50);
        CHECK(popped + core.thunderCount() == seen);
    }

    // the delay: a 8 km stroke is due 20 s (8000 / 340 = 23.5, capped) after, a 1 km stroke 2.9 s after
    {
        Core core(6);
        Run r;
        double t = 0.0;
        bool farChecked = false, nearChecked = false;
        for (; t < 20000.0 && !(farChecked && nearChecked); t += 1.0 / 30.0)
        {
            core.update(t, true, 3, 3);
            if (core.state() == State::Flashing && core.thunderCount() > 0)
            {
                // the newest thunder is the one of this stroke: find it by its stroke time
                for (std::size_t i = 0; i < core.thunderCount(); ++i)
                {
                    const Thunder& th = core.thunderAt(i);
                    const double delay = th.due - core.strokeTime();
                    if (th.distance == core.distance())
                    {
                        const double want = std::min((double)th.distance / SOUND_SPEED, MAX_THUNDER_DELAY);
                        CHECK(std::fabs(delay - want) < 1e-6);
                        farChecked = farChecked || delay >= MAX_THUNDER_DELAY - 1e-6;
                        nearChecked = nearChecked || th.distance < 1200.f;
                    }
                }
            }
            Thunder taken;
            while (core.popDueThunder(t, taken)) {}     // the queue is full at 8 otherwise (tested below)
        }
        CHECK(farChecked && nearChecked);
    }

    // the queue is full at 8: a 9th is dropped (strokes faster than the thunder is taken)
    {
        Core core(7);
        double t = 0.0;
        for (; t < 6000.0; t += 1.0 / 30.0)
        {
            core.update(t, true, 3, 3);        // never popped
            CHECK(core.thunderCount() <= QUEUE_MAX);
        }
        CHECK(core.thunderCount() == QUEUE_MAX);
    }

    // exits: the rain stops (held level < 2): a train in progress plays out, the queue is kept, then Off
    {
        Core core(8);
        double t = 0.0;
        while (core.state() != State::Flashing && t < 2000.0)
        {
            core.update(t, true, 3, 3);
            t += 1.0 / 30.0;
        }
        CHECK(core.state() == State::Flashing);
        const std::size_t queued = core.thunderCount();
        CHECK(queued >= 1);
        // the level goes at once to 0 but is held for 5 s: the train is long over by then, Armed goes Off
        const double until = t + 6.0;
        for (; t < until; t += 1.0 / 30.0)
        {
            core.update(t, true, 3, 0);
        }
        CHECK(core.state() == State::Off && core.heldRain() == 0);
        CHECK(core.thunderCount() == queued);       // not dropped by the rain stopping
        CHECK(core.flash(t) == 0.f);
    }

    // exits: not allowed (frozen, photo mode, setting off) cuts a train at once and keeps the queue; then
    // arms again from a fresh draw (no stroke the instant it is allowed again)
    {
        Core core(9);
        double t = 0.0;
        while (core.state() != State::Flashing && t < 2000.0)
        {
            core.update(t, true, 3, 3);
            t += 1.0 / 30.0;
        }
        CHECK(core.state() == State::Flashing);
        const std::size_t queued = core.thunderCount();
        core.update(t, false, 3, 3);
        CHECK(core.state() == State::Off && core.flash(t) == 0.f);
        CHECK(core.thunderCount() == queued);
        core.update(t + 100.0, true, 3, 3);                 // allowed again
        CHECK(core.state() != State::Flashing);
        core.update(t + 100.0, true, 0, 3);                 // the setting 0: no thunder kept either
        CHECK(core.state() == State::Off);
        CHECK(core.thunderCount() == 0);
    }

    // exits: reset (teleport, logout) empties the queue and the held level
    {
        Core core(10);
        double t = 0.0;
        while (core.thunderCount() == 0 && t < 2000.0)
        {
            core.update(t, true, 3, 3);
            t += 1.0 / 30.0;
        }
        CHECK(core.thunderCount() > 0);
        core.reset();
        CHECK(core.thunderCount() == 0 && core.state() == State::Off && core.heldRain() == 0);
        core.update(t, true, 3, 3);
        CHECK(core.state() == State::Off);                  // held again for 5 s
        core.update(t + 5.1, true, 3, 3);
        CHECK(core.state() == State::Armed);
    }

    // thunder long past its time is dropped when asked for, not played at once with the rest
    {
        Core core(16);
        double t = 0.0;
        while (core.thunderCount() < 3 && t < 5000.0)
        {
            core.update(t, true, 3, 3);
            t += 1.0 / 30.0;
        }
        CHECK(core.thunderCount() >= 1);
        Thunder th;
        std::size_t got = 0;
        while (core.popDueThunder(t + 600.0, th)) { ++got; }        // 10 minutes of frozen clock later
        CHECK(got == 0 && core.thunderCount() == 0);
        // a due one within the stale window is still given
        Core c2(17);
        double u = 0.0;
        while (c2.thunderCount() == 0 && u < 5000.0) { c2.update(u, true, 3, 3); u += 1.0 / 30.0; }
        const double due = c2.thunderAt(0).due;
        CHECK(c2.popDueThunder(due + 2.5, th));             // the spec's 3 s as a number, not through the constant
        Core c3(17);
        double w = 0.0;
        while (c3.thunderCount() == 0 && w < 5000.0) { c3.update(w, true, 3, 3); w += 1.0 / 30.0; }
        CHECK(!c3.popDueThunder(c3.thunderAt(0).due + 3.5, th));
    }

    // a train is shorter than MAX_TRAIN_SECONDS
    {
        for (std::uint32_t seed = 30; seed < 50; ++seed)
        {
            Core core(seed);
            const double end = 4000.0;
            for (double t = 0.0; t < end; t += 1.0 / 30.0)
            {
                core.update(t, true, 3, 3);
                if (core.state() == State::Flashing) { CHECK(core.trainSeconds() < MAX_TRAIN_SECONDS); }
            }
        }
    }

    // not allowed and allowed again: the rain level is held for 5 s from the return (the candidate is forgotten)
    {
        Core core(18);
        core.update(0.0, true, 3, 3);
        core.update(5.1, true, 3, 3);
        CHECK(core.heldRain() == 3);
        core.update(100.0, true, 3, 0);                     // rain stops, not 5 s yet
        core.update(102.0, false, 3, 0);                    // photo mode
        core.update(200.0, true, 3, 0);                     // back, still dry
        CHECK(core.heldRain() == 3);                        // held again from here
        core.update(204.9, true, 3, 0);
        CHECK(core.heldRain() == 3);
        core.update(205.2, true, 3, 0);
        CHECK(core.heldRain() == 0 && core.state() == State::Off);
    }

    // a stale stroke (no ticks for a long while) is not played late
    {
        Core core(11);
        core.update(0.0, true, 3, 3);
        core.update(5.0, true, 3, 3);
        CHECK(core.state() == State::Armed);
        const double next = core.nextTime();
        core.update(next + 60.0, true, 3, 3);
        CHECK(core.state() == State::Armed && core.nextTime() > next + 60.0);
    }

    // the rate follows a change of level or mode: drawn again from now
    {
        Core core(12);
        core.update(0.0, true, 3, 3);
        core.update(5.0, true, 3, 3);
        const double first = core.nextTime();
        core.update(5.5, true, 1, 3);
        CHECK(core.state() == State::Armed);
        CHECK(core.nextTime() != first);
    }

    // the same seed gives the same strokes (so the test is a test); another seed another
    {
        Core a(13), b(13), c(14);
        const Run ra = run(a, 0.0, 600.0, 2, 3);
        const Run rb = run(b, 0.0, 600.0, 2, 3);
        const Run rc = run(c, 0.0, 600.0, 2, 3);
        CHECK(ra.strokes == rb.strokes);
        CHECK(ra.strokes != rc.strokes);
    }

    // a clock that goes back does not leave the core stuck
    {
        Core core(15);
        core.update(100.0, true, 3, 3);
        core.update(50.0, true, 3, 3);
        core.update(55.0, true, 3, 3);
        CHECK(core.heldRain() == 3);
    }

    if (failures == 0)
    {
        std::printf("lightning_test: all passed\n");
    }
    return failures == 0 ? 0 : 1;
}
