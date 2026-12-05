// Stand-alone test of physmath.h (not part of the viewer build):
//   cl /nologo /EHsc /std:c++17 /W4 /WX physmath_test.cpp && physmath_test.exe
#include "physmath.h"

#include <cstdio>
#include <limits>

using namespace plus::physlight;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); ++failures; } } while (0)
static bool near(double a, double b, double eps = 1e-9) { return std::fabs(a - b) < eps; }

int main()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // sanitizeLux: a bad value is the fallback (no key: the reference), a good one is held to the range
    CHECK(sanitizeLux(nan, 7.0) == 7.0 && sanitizeLux(inf, 7.0) == 7.0 && sanitizeLux(-inf, 7.0) == 7.0);
    CHECK(sanitizeLux(0.0, 7.0) == 7.0 && sanitizeLux(-5.0, 7.0) == 7.0);
    CHECK(sanitizeLux(1e-9, 7.0) == MIN_LUX && sanitizeLux(1e9, 7.0) == MAX_LUX && sanitizeLux(250.0, 7.0) == 250.0);
    // clamps
    CHECK(clampBias(9.0) == MAX_BIAS_STOPS && clampBias(-9.0) == -MAX_BIAS_STOPS && clampBias(nan) == 0.0);
    CHECK(clampAdaptSpeed(0.0) == MIN_ADAPT_SPEED && clampAdaptSpeed(99.0) == MAX_ADAPT_SPEED && clampAdaptSpeed(nan) == DEFAULT_ADAPT_SPEED);
    CHECK(clampFactor(0.0) == MIN_FACTOR && clampFactor(1e9) == MAX_FACTOR && clampFactor(nan) == 1.0 && clampFactor(inf) == 1.0);

    // THE invariant: a sky with no keys is the classic picture (every factor 1, target 0), whichever
    // light is up
    for (int s = 0; s < 2; ++s)
    {
        for (int m = 0; m < 2; ++m)
        {
            const Factors f = computeFactors(SkyLux(), Sky{ s != 0, m != 0 }, 0.0);
            CHECK(f.sun == 1.0 && f.moon == 1.0 && f.ambient == 1.0);
            CHECK(f.hasTarget == (s != 0 || m != 0));
            CHECK(f.targetEv == 0.0);
        }
    }
    // also with keys that are not usable
    {
        const Factors f = computeFactors(SkyLux{ nan, -1.0, 0.0 }, Sky{ true, false }, 0.0);
        CHECK(f.sun == 1.0 && f.moon == 1.0 && f.ambient == 1.0 && f.targetEv == 0.0);
    }

    // keys: the factor is P / ref; the moon's light by day is at the sun's factor (it is the main light's)
    {
        const Factors f = computeFactors(SkyLux{ 20000.0, 0.03, 4000.0 }, Sky{ true, false }, 0.0);
        CHECK(near(f.sun, 0.2) && near(f.moon, f.sun));
        CHECK(near(computeFactors(SkyLux{ 20000.0, 0.03, 4000.0 }, Sky{ false, true }, 0.0).moon, 0.1));   // at night its own
        CHECK(near(f.ambient, 4000.0 / 20000.0));            // the ambient reference: a fifth of the sun's
        CHECK(f.hasTarget && near(f.targetEv, std::log2(0.2)));
        CHECK(near(exposureRatio(f.targetEv), 5.0));          // a sky 2.3 stops dimmer is brought up 5 times
    }
    // the ambient reference follows the main light: at night it is a fifth of the moon's
    {
        const Factors f = computeFactors(SkyLux{ 0.0, 0.3, 0.003 }, Sky{ false, true }, 0.0);
        CHECK(near(f.ambient, 0.003 / 0.06) && near(f.moon, 1.0));
        CHECK(near(f.targetEv, 0.0));
        const Factors none = computeFactors(SkyLux{ 0.0, 0.3, 0.003 }, Sky{ false, false }, 0.0);
        CHECK(near(none.ambient, 0.003 / 0.06) && !none.hasTarget);   // neither up: the night's reference
    }
    // in the twilight band the sun is still part of the main light, with no moon too: there is a target, the mixed one; below
    // the band with no moon there is none
    {
        const SkyLux keys{ 20000.0, 0.03, 0.0 };
        const Sky dusk{ false, false, 0.5 * AMBIENT_BAND_LOW };
        const Factors f = computeFactors(keys, dusk, 0.0);
        CHECK(f.hasTarget && near(f.targetEv, 0.5 * (std::log2(0.2) + std::log2(0.1))) && near(f.moon, std::sqrt(0.2 * 0.1)));
        CHECK(!computeFactors(keys, Sky{ false, false, AMBIENT_BAND_LOW - 0.01 }, 0.0).hasTarget);
    }
    // the main light is the sun whenever it is up, not the brighter factor
    {
        const Factors f = computeFactors(SkyLux{ 1000.0, 3.0, 0.0 }, Sky{ true, true }, 0.0);   // moon factor 10, sun 0.01
        CHECK(near(f.targetEv, -MAX_EV_STOPS));                                    // the sun's own 1/100: log2 is -6.6, held to -6
    }
    // the compensation brightens (the exposure goes down) under a sky that gives illuminances, and does nothing under one that
    // does not (the picture is the classic one then); the exposure and a factor are held to six stops
    {
        const Factors f = computeFactors(SkyLux{ 100000.0, 0.0, 0.0 }, Sky{ true, false }, 2.0);
        CHECK(near(f.targetEv, -2.0) && near(exposureRatio(f.targetEv), 4.0) && near(f.restEv, -2.0));
        const Factors g = computeFactors(SkyLux{ 100000.0, 0.0, 0.0 }, Sky{ true, false }, 99.0);
        CHECK(near(g.targetEv, -MAX_BIAS_STOPS));
        const Factors none = computeFactors(SkyLux{ 0.0, 0.0, 0.0 }, Sky{ true, false }, 2.0);
        CHECK(none.targetEv == 0.0 && none.restEv == 0.0 && none.sun == 1.0);                 // no keys: the bias is not used
        const Factors h = computeFactors(SkyLux{ 1.0, 0.0, 0.0 }, Sky{ true, false }, 0.0);    // 1 lux sun: 17 stops under
        CHECK(h.sun == MIN_FACTOR);
        CHECK(near(h.targetEv, -MAX_EV_STOPS) || near(h.targetEv, MAX_EV_STOPS));              // the target is held to six stops
        const Factors lo = computeFactors(SkyLux{ 1e-4, 0.0, 0.0 }, Sky{ true, false }, 0.0);
        CHECK(near(lo.targetEv, -MAX_EV_STOPS));                                               // -29.9 stops of light: held to -6 (the ratio up 64)
        const Factors hi = computeFactors(SkyLux{ 1e6, 0.0, 0.0 }, Sky{ true, false }, -4.0);
        CHECK(hi.targetEv >= -MAX_EV_STOPS && hi.targetEv <= MAX_EV_STOPS);
        CHECK(exposureRatio(20.0) == MIN_FACTOR && exposureRatio(-20.0) == MAX_FACTOR);
        CHECK(exposureRatio(nan) == 1.0);
        CHECK(std::isfinite(computeFactors(SkyLux{ nan, nan, nan }, Sky{ true, true }, nan).targetEv));
        // an ambient light a thousandfold the reference is held to 64 (M1 of the review)
        CHECK(computeFactors(SkyLux{ 0.0, 0.0, 1e6 }, Sky{ false, false }, 0.0).ambient == MAX_FACTOR);
        CHECK(computeFactors(SkyLux{ 0.0, 0.0, 1e-4 }, Sky{ true, false }, 0.0).ambient == MIN_FACTOR);
    }
    // a factor held with the exposure it is seen at: factor times ratio stays within six stops
    for (double ev : { -6.0, -3.0, 0.0, 3.0, 6.0 })
    {
        for (double f : { 1e-4, 1.0 / 64.0, 0.3, 1.0, 20.0, 64.0, 1e4 })
        {
            const double g = clampFactorAtEv(f, ev);
            CHECK(g >= MIN_FACTOR && g <= MAX_FACTOR);
            CHECK(g * exposureRatio(ev) <= MAX_FACTOR * (1.0 + 1e-9) && g * exposureRatio(ev) >= MIN_FACTOR * (1.0 - 1e-9));
        }
    }
    CHECK(clampFactorAtEv(1.0, 0.0) == 1.0 && clampFactorAtEv(0.5, 0.0) == 0.5);               // no change at the classic exposure
    CHECK(clampFactorAtEv(nan, 0.0) >= MIN_FACTOR);

    // the main light's reference (and the ambient light's, a fifth of it) follows the sun's height: the day's from the horizon
    // up, the night's below the twilight band, a smooth step in the logarithm over the band, continuous, never down
    {
        static_assert(AMBIENT_BAND_HIGH == 0.0 && AMBIENT_BAND_LOW < 0.0, "the band is below the horizon only");
        CHECK(near(ambientRef(Sky{ true, false, -1.0 }), AMBIENT_REF_RATIO * REF_MOON_LUX));   // known height wins over sunUp
        CHECK(near(ambientRef(Sky{ false, true, 1.0 }), AMBIENT_REF_RATIO * REF_SUN_LUX));
        CHECK(near(ambientRef(Sky{ false, true, 0.0 }), ambientRef(Sky{ true, false, 0.0 })));  // by the height only
        CHECK(near(ambientRef(Sky{ true, false }), AMBIENT_REF_RATIO * REF_SUN_LUX));           // not known: the sun being up decides
        CHECK(near(ambientRef(Sky{ false, true }), AMBIENT_REF_RATIO * REF_MOON_LUX));
        CHECK(sunWeight(Sky{ true, false, nan }) == 0.0 && sunWeight(Sky{ false, true, nan }) == 0.0);   // not a number: the night (as getIsSunUp())
        // all of the day's while the sun is up (the exposure is measured against the sun then)
        for (double h : { 0.0, 1e-6, 0.05, 0.1, 0.25, 0.5, 1.0 })
        {
            CHECK(sunWeight(Sky{ true, false, h }) == 1.0 && refDominant(Sky{ true, false, h }) == REF_SUN_LUX);
        }
        CHECK(sunWeight(Sky{ false, true, AMBIENT_BAND_LOW }) == 0.0 && refDominant(Sky{ false, true, -0.5 }) == REF_MOON_LUX);
        // a smooth step: 0.15625 at a quarter of the band (a straight line would be 0.25), the geometric mean in the middle
        CHECK(near(sunWeight(Sky{ false, true, AMBIENT_BAND_LOW + 0.25 * (AMBIENT_BAND_HIGH - AMBIENT_BAND_LOW) }), 0.15625));
        CHECK(near(refDominant(Sky{ false, true, 0.5 * (AMBIENT_BAND_LOW + AMBIENT_BAND_HIGH) }), std::sqrt(REF_SUN_LUX * REF_MOON_LUX), 1e-6));
        double previous = ambientRef(Sky{ false, true, -1.0 });
        for (int i = 1; i <= 100000; ++i)
        {
            const double h = -1.0 + i * 0.00002;                                                // -1 to 1; the band is 7500 steps
            const double now = ambientRef(Sky{ h >= 0.0, h < 0.0, h });
            CHECK(now >= previous * (1.0 - 1e-12));
            CHECK(now / previous < 1.01);                                                       // no step bigger than 1% (the most is 0.26%)
            previous = now;
        }
    }
    // THROUGH A SUNSET (the review's high and middle ones): what the screen shows of the main light (the shaders light by the
    // sun while it is up, else by the moon), of the ambient light and of a local light. None of them jumps, at the swap
    // either; with the exposure caught up (a day cycle's speed) the main light is the classic one times the compensation.
    {
        const SkyLux skies[] = { { 20000.0, 0.3, 2000.0 }, { 1000.0, 0.3, 400.0 }, { 100000.0, 0.03, 20000.0 }, { 100000.0, 0.3, 20000.0 } };
        // the sun's height per second: the review's probe (0.015, the band in 10 s), and a 4 hour day near the horizon
        for (double perSecond : { 0.015, 2.0 * 3.14159265358979 / 14400.0 })
        {
            for (double bias : { 0.0, 1.0 })
            {
                for (const SkyLux& keys : skies)
                {
                    Tracker t;
                    double pMain = 0.0, pAmb = 0.0, pLocal = 0.0;
                    bool pUp = true;
                    double worst = 1.0, swap = 0.0, offSteady = 1.0, offClassic = 1.0;
                    const double dt = 1.0 / 60.0;
                    for (double h = 0.3; h >= -0.3; h -= perSecond * dt)
                    {
                        const Sky up{ h >= 0.0, true, h };
                        t.update(keys, up, bias, dt, 1.0);
                        const double main  = (up.sunUp ? t.factors.sun : t.factors.moon) * t.ratio;
                        const double amb   = t.factors.ambient * t.ratio;
                        const double local = lightColorScale(DEFAULT_LIGHT_CD, up) * t.ratio;
                        if (pMain > 0.0)
                        {
                            worst = std::max({ worst, main / pMain, pMain / main, amb / pAmb, pAmb / amb, local / pLocal, pLocal / local });
                            if (up.sunUp != pUp)
                            {
                                swap = std::max(main / pMain, pMain / main);
                            }
                        }
                        // the main light with the exposure at its target (the factor held as at that exposure)
                        const Factors aim = computeFactors(keys, up, bias);
                        const double steady = clampFactorAtEv(up.sunUp ? aim.sun : aim.moon, aim.targetEv) * exposureRatio(aim.targetEv);
                        offSteady  = std::max({ offSteady, main / steady, steady / main });
                        offClassic = std::max({ offClassic, main / std::exp2(bias), std::exp2(bias) / main });
                        pMain = main; pAmb = amb; pLocal = local; pUp = up.sunUp;
                    }
                    CHECK(worst < 1.05);                        // at most 5% from one frame to the next, every light
                    CHECK(swap > 0.0 && swap < 1.002);          // the swap of the sun for the moon: no step (it was 4.9 to 63 times)
                    if (perSecond < 0.001)
                    {
                        CHECK(offSteady < 1.01);                // a day cycle: the exposure keeps up, the main light is where it aims
                        if (keys.sun >= 2000.0)
                        {
                            CHECK(offClassic < 1.01);           // which is the classic one times 2^bias (the 1000 lux sun is held at six stops)
                        }
                    }
                }
            }
        }
    }
    // the steady state while the sun is up: the ambient light on the screen is 5 P_amb / P_sun (measured against the main
    // light, as the exposure is) whatever the height; the main light is the classic one, a local light cd / P_sun
    {
        const SkyLux keys{ 20000.0, 0.3, 3000.0 };
        for (double h : { 1.0, 0.5, 0.25, 0.1, 0.02, 0.0 })
        {
            Tracker t;
            const Sky up{ true, true, h };
            for (int i = 0; i < 200; ++i) { t.update(keys, up, 0.0, 0.1, 8.0); }
            CHECK(near(t.factors.ambient * t.ratio, 5.0 * keys.ambient / keys.sun, 1e-9));
            CHECK(near(t.factors.sun * t.ratio, 1.0, 1e-9));
            CHECK(near(lightColorScale(DEFAULT_LIGHT_CD, up) * t.ratio, DEFAULT_LIGHT_CD / keys.sun, 1e-12));
        }
        // in the band, against the main light of that height (the sun's and the moon's mixed in the logarithm)
        for (double h : { -0.02, -0.075, -0.13 })
        {
            Tracker t;
            const Sky up{ false, true, h };
            const SkyLux dusk{ 2000.0, 0.3, 0.5 * ambientRef(up) };                             // an ambient light the factor range holds
            for (int i = 0; i < 200; ++i) { t.update(dusk, up, 0.0, 0.1, 8.0); }
            const double mainLux = refDominant(up) * mixLog(dusk.moon / REF_MOON_LUX, dusk.sun / REF_SUN_LUX, sunWeight(up));
            CHECK(near(t.factors.ambient * t.ratio, 5.0 * dusk.ambient / mainLux, 1e-9));
            CHECK(near(t.factors.moon * t.ratio, 1.0, 1e-9));
        }
    }
    // the adapter: first update takes the target; then it moves at most speed * dt
    ExposureAdapter a;
    CHECK(!a.valid);
    CHECK(near(a.update(10.0, 0.016, 1.0), 10.0) && a.valid);
    CHECK(near(a.update(-3.0, 0.1, 1.0), 9.9));
    CHECK(near(a.update(-3.0, 0.1, 2.0), 9.7));
    CHECK(near(a.update(9.75, 0.1, 1.0), 9.75));
    CHECK(near(a.update(20.0, 0.1, 1.0), 9.85));
    CHECK(near(a.update(20.0, 100.0, 1.0), 9.85 + MAX_ADAPT_DT));   // a long frame counts as a short one
    CHECK(near(a.update(20.0, -1.0, 1.0), 9.85 + MAX_ADAPT_DT));    // time does not go back
    CHECK(near(a.update(20.0, nan, 1.0), 9.85 + MAX_ADAPT_DT));
    const double kept = a.ev;
    CHECK(near(a.update(nan, 0.1, 1.0), kept) && a.valid);          // not a number: stays
    a.snap(-5.0);
    CHECK(near(a.ev, -5.0));                                         // snap: at once
    a.snap(nan);
    CHECK(near(a.ev, -5.0));
    a.reset();
    CHECK(!a.valid && near(a.update(-2.0, 0.016, 1.0), -2.0));
    CHECK(near(a.update(30.0, 1.0, nan), -2.0 + DEFAULT_ADAPT_SPEED * MAX_ADAPT_DT));   // a bad speed is the default

    // the tracker: no keys, day then night then day again: the ratio stays 1 all through
    {
        Tracker t;
        for (int i = 0; i < 50; ++i) { t.update(SkyLux(), Sky{ true, false }, 0.0, 0.016, 1.0); CHECK(t.ratio == 1.0); }
        for (int i = 0; i < 50; ++i) { t.update(SkyLux(), Sky{ false, true }, 0.0, 0.016, 1.0); CHECK(t.ratio == 1.0); }
        for (int i = 0; i < 2000; ++i) { t.update(SkyLux(), Sky{ false, false }, 0.0, 0.016, 1.0); CHECK(t.ratio == 1.0); }
        for (int i = 0; i < 50; ++i) { t.update(SkyLux(), Sky{ true, true }, 0.0, 0.016, 1.0); CHECK(t.ratio == 1.0); }
    }
    // the tracker: keyed sky. The first frame is at once; a change of the target is followed slowly; the swap too
    {
        const SkyLux keys{ 20000.0, 0.03, 0.0 };
        Tracker t;
        t.update(keys, Sky{ true, false }, 0.0, 0.016, 1.0);
        CHECK(near(t.adapter.ev, std::log2(0.2)) && near(t.ratio, 5.0, 1e-9));
        t.update(SkyLux{ 100000.0, 0.03, 0.0 }, Sky{ true, false }, 0.0, 0.1, 1.0);     // the sky gets brighter: 2.3 stops
        CHECK(near(t.adapter.ev, std::log2(0.2) + 0.1));                                  // 1 stop/s: not at once
        const double before = t.adapter.ev;
        t.update(keys, Sky{ false, true }, 0.0, 0.1, 1.0);                                // the moon takes over: 1 stop/s as well
        CHECK(near(std::fabs(t.adapter.ev - before), 0.1));
        CHECK(near(t.factors.moon, 0.1));
    }
    // the tracker: neither light up: the exposure stays for HOLD_SECONDS, then goes back to the rest (the compensation alone)
    {
        const SkyLux keys{ 20000.0, 0.03, 0.0 };
        Tracker t;
        t.update(keys, Sky{ true, false }, 2.0, 0.016, 1.0);
        const double ev0 = t.adapter.ev;
        for (int i = 0; i < 20; ++i) { t.update(keys, Sky{ false, false }, 2.0, 0.2, 1.0); }    // 4 s
        CHECK(near(t.adapter.ev, ev0));
        for (int i = 0; i < 5; ++i) { t.update(keys, Sky{ false, false }, 2.0, 0.2, 1.0); }     // 5 s more
        CHECK(t.adapter.ev != ev0);                                                               // started back
        for (int i = 0; i < 200; ++i) { t.update(keys, Sky{ false, false }, 2.0, 0.2, 1.0); }
        CHECK(near(t.adapter.ev, -2.0) && near(t.ratio, 4.0));                                    // to the compensation, not to 0 (M5)
        // a light in between starts the wait again (M2)
        Tracker w;
        w.update(keys, Sky{ true, false }, 0.0, 0.016, 1.0);
        const double wev = w.adapter.ev;
        for (int i = 0; i < 20; ++i) { w.update(keys, Sky{ false, false }, 0.0, 0.2, 1.0); }    // 4 s
        w.update(keys, Sky{ true, false }, 0.0, 0.0, 1.0);                                        // a light for a moment
        for (int i = 0; i < 20; ++i) { w.update(keys, Sky{ false, false }, 0.0, 0.2, 1.0); }    // 4 s again: 8 in all, but not in a row
        CHECK(near(w.adapter.ev, wev));
        // reset starts the wait again (M3)
        Tracker r;
        r.update(keys, Sky{ true, false }, 0.0, 0.016, 1.0);
        for (int i = 0; i < 20; ++i) { r.update(keys, Sky{ false, false }, 0.0, 0.2, 1.0); }    // 4 s
        r.reset();
        for (int i = 0; i < 20; ++i) { r.update(keys, Sky{ false, false }, 2.0, 0.2, 1.0); }    // 4 s: the wait is not over (it is 4 s in all if reset forgot it)
        CHECK(r.adapter.ev == 0.0 && !r.adapter.valid);
    }
    // the tracker: a factor and the ratio together stay within six stops, whatever the sky says
    {
        const SkyLux wild{ 1e-4, 1e-4, 1e6 };
        Tracker t;
        for (int i = 0; i < 400; ++i)
        {
            t.update(wild, Sky{ true, false }, 0.0, 0.1, 8.0);
            CHECK(t.factors.ambient * t.ratio <= MAX_FACTOR * (1.0 + 1e-9));
            CHECK(t.factors.sun * t.ratio >= MIN_FACTOR * (1.0 - 1e-9) && t.factors.sun * t.ratio <= MAX_FACTOR * (1.0 + 1e-9));
            CHECK(t.factors.moon * t.ratio >= MIN_FACTOR * (1.0 - 1e-9) && t.factors.moon * t.ratio <= MAX_FACTOR * (1.0 + 1e-9));
        }
        const SkyLux night{ 1e6, 1e-4, 0.0 };                                                  // the moon leads, the sun's key is huge
        Tracker n;
        for (int i = 0; i < 400; ++i)
        {
            n.update(night, Sky{ false, true }, 0.0, 0.1, 8.0);
            CHECK(n.factors.sun * n.ratio <= MAX_FACTOR * (1.0 + 1e-9));
        }
    }
    // ... and while the exposure is still on its way: a sky six stops dark, then one six stops bright (and back), each light
    // on its own (the moon at night, the sun by day): the first frames are held, not 4096 times
    {
        // (the brightest sun, MAX_LUX, is ten times the reference: the compensation takes the exposure the rest of the way)
        const double dark = std::exp2(-8.0), bright = std::exp2(8.0);
        struct Case { SkyLux from, to; Sky up; double bias; int light; };
        const Case cases[] = {
            { { REF_SUN_LUX * dark, 0.0, 0.0 }, { MAX_LUX, 0.0, 0.0 }, Sky{ true, false, 1.0 }, 0.0, 0 },
            { { MAX_LUX, 0.0, 0.0 }, { REF_SUN_LUX * dark, 0.0, 0.0 }, Sky{ true, false, 1.0 }, -MAX_BIAS_STOPS, 0 },
            { { 0.0, REF_MOON_LUX * dark, 0.0 }, { 0.0, REF_MOON_LUX * bright, 0.0 }, Sky{ false, true, -1.0 }, 0.0, 1 },
            { { 0.0, REF_MOON_LUX * bright, 0.0 }, { 0.0, REF_MOON_LUX * dark, 0.0 }, Sky{ false, true, -1.0 }, 0.0, 1 },
            { { REF_SUN_LUX * dark, 0.0, 0.0 }, { REF_SUN_LUX * dark, 0.0, 1e6 }, Sky{ true, false, 1.0 }, 0.0, 2 },
            { { MAX_LUX, 0.0, 0.0 }, { MAX_LUX, 0.0, 1e-4 }, Sky{ true, false, 1.0 }, -MAX_BIAS_STOPS, 2 },
        };
        for (const Case& c : cases)
        {
            Tracker t;
            for (int i = 0; i < 100; ++i) { t.update(c.from, c.up, c.bias, 0.1, 8.0); }
            CHECK(std::fabs(t.adapter.ev) == MAX_EV_STOPS);
            t.update(c.to, c.up, c.bias, 0.016, 1.0);
            const double f = c.light == 0 ? t.factors.sun : (c.light == 1 ? t.factors.moon : t.factors.ambient);
            CHECK(f * t.ratio <= MAX_FACTOR * (1.0 + 1e-9) && f * t.ratio >= MIN_FACTOR * (1.0 - 1e-9));
        }
    }
    // the tracker: no keys, the compensation does nothing at all
    {
        Tracker t;
        for (int i = 0; i < 50; ++i) { t.update(SkyLux(), Sky{ true, false }, 3.0, 0.016, 1.0); CHECK(t.ratio == 1.0 && t.factors.ambient == 1.0); }
    }
    // the tracker: a sky that stops giving illuminances is the classic picture AT ONCE (the review's middle one: an exposure
    // of -6 took 6 s to come back), and the next keyed sky starts at its own target
    {
        Tracker t;
        for (int i = 0; i < 100; ++i) { t.update(SkyLux{ 1000.0, 0.3, 200.0 }, Sky{ true, false, 1.0 }, 0.0, 0.1, 1.0); }
        CHECK(near(t.adapter.ev, -MAX_EV_STOPS) && near(t.ratio, 64.0));
        t.update(SkyLux(), Sky{ true, false, 1.0 }, 2.0, 0.016, 1.0);
        CHECK(t.ratio == 1.0 && t.factors.sun == 1.0 && t.factors.moon == 1.0 && t.factors.ambient == 1.0 && !t.adapter.valid);
        t.update(SkyLux{ nan, -1.0, 0.0 }, Sky{ true, false, 1.0 }, 2.0, 0.016, 1.0);              // keys that are not usable: none
        CHECK(t.ratio == 1.0 && !t.adapter.valid);
        t.update(SkyLux{ 50000.0, 0.3, 10000.0 }, Sky{ true, false, 1.0 }, 0.0, 0.016, 1.0);
        CHECK(near(t.ratio, 2.0));                                                                  // its own target, not 64 on the way
    }
    // the tracker: a neutral spell keeps the exposure for HOLD_SECONDS, then forgets it (the review's middle one: r 63 on the
    // first frame of a keyed sky after a long classic one); a keyed frame in between starts the count again
    {
        const SkyLux dim{ 1000.0, 0.3, 200.0 };
        const Sky noon{ true, false, 1.0 };
        Tracker t;
        for (int i = 0; i < 100; ++i) { t.update(dim, noon, 0.0, 0.1, 1.0); }
        const double ev = t.adapter.ev;
        for (int i = 0; i < 20; ++i) { t.neutral(0.2); }                                          // 4 s
        CHECK(t.adapter.valid && t.adapter.ev == ev);
        t.update(dim, noon, 0.0, 0.0, 1.0);                                                       // a keyed frame: the count starts again
        for (int i = 0; i < 20; ++i) { t.neutral(0.2); }                                          // 4 s again
        CHECK(t.adapter.valid && t.adapter.ev == ev);
        for (int i = 0; i < 10; ++i) { t.neutral(0.2); }                                          // 6 s in a row
        CHECK(!t.adapter.valid && t.ratio == 1.0);
        t.update(SkyLux{ 100000.0, 0.3, 20000.0 }, noon, 0.0, 0.016, 1.0);
        CHECK(near(t.ratio, 1.0));                                                                  // at its own target at once
        t.neutral(100.0);                                                                         // a long frame counts as a short one
        t.neutral(-100.0);                                                                        // time does not go back
        t.neutral(nan);
        CHECK(t.adapter.valid);
    }
    // the tracker: reset forgets everything
    {
        Tracker t;
        t.update(SkyLux{ 20000.0, 0.0, 0.0 }, Sky{ true, false }, 0.0, 0.016, 1.0);
        t.reset();
        CHECK(t.ratio == 1.0 && !t.adapter.valid && t.factors.sun == 1.0 && !t.factors.hasTarget);
    }

    // ---- local lights (research/417) ----
    // the main light's reference: the sun's when it is up (the shaders use it whenever it is up), the moon's below the
    // twilight band (also with no moon), between them in the band (the lights do not all come on at once at sunset)
    CHECK(refDominant(Sky{ true, false }) == REF_SUN_LUX && refDominant(Sky{ true, true }) == REF_SUN_LUX);
    CHECK(refDominant(Sky{ false, true }) == REF_MOON_LUX && refDominant(Sky{ false, false }) == REF_MOON_LUX);
    CHECK(refDominant(Sky{ true, false, 0.0 }) == REF_SUN_LUX && refDominant(Sky{ false, false, -0.2 }) == REF_MOON_LUX);
    CHECK(refDominant(Sky{ false, true, -0.05 }) < REF_SUN_LUX && refDominant(Sky{ false, true, -0.05 }) > REF_MOON_LUX);
    CHECK(near(ambientRef(Sky{ true, false }), AMBIENT_REF_RATIO * REF_SUN_LUX));   // still a fifth of it
    CHECK(near(ambientRef(Sky{ false, true, -0.05 }), AMBIENT_REF_RATIO * refDominant(Sky{ false, true, -0.05 })));

    // the colour scale: candela per strength over the reference; a bad value is the default; held to the range
    CHECK(near(lightColorScale(10.0, Sky{ true, false }), 10.0 / 100000.0));
    CHECK(near(lightColorScale(10.0, Sky{ false, true }), 10.0 / 0.3));
    CHECK(near(lightColorScale(0.0, Sky{ true, false }), MIN_LIGHT_CD / 100000.0));
    CHECK(near(lightColorScale(1e9, Sky{ true, false }), MAX_LIGHT_CD / 100000.0));
    CHECK(near(lightColorScale(nan, Sky{ true, false }), DEFAULT_LIGHT_CD / 100000.0));
    // what the picture shows (the exposure ratio is ref_dom / P_dom): illuminance over the sky's main illuminance
    {
        const double cd = 10.0, d = 3.0, sky_lux = 20000.0;
        const Sky up{ true, false };
        const double scene = cd * lightInverseSquare(d) * lightWindow(d, 15.0) * lightColorScale(DEFAULT_LIGHT_CD, up) / DEFAULT_LIGHT_CD;
        const double ratio = exposureRatio(std::log2(sky_lux / REF_SUN_LUX));
        CHECK(near(scene * ratio, (cd / (d * d)) * lightWindow(d, 15.0) / sky_lux, 1e-9));
    }

    // the window: 1 at the light, 0 at the reach and beyond, smooth, never negative; bad inputs are 0
    CHECK(near(lightWindow(0.0, 15.0), 1.0));
    CHECK(near(lightWindow(15.0, 15.0), 0.0) && lightWindow(15.0001, 15.0) == 0.0 && lightWindow(1e9, 15.0) == 0.0);
    CHECK(near(lightWindow(7.5, 15.0), std::pow(1.0 - std::pow(0.5, 4.0), 2.0)));
    CHECK(lightWindow(14.0, 15.0) < lightWindow(13.0, 15.0) && lightWindow(13.0, 15.0) < lightWindow(1.0, 15.0));
    CHECK(lightWindow(-3.0, 15.0) == lightWindow(3.0, 15.0));
    CHECK(lightWindow(3.0, 0.0) == 0.0 && lightWindow(3.0, -1.0) == 0.0 && lightWindow(nan, 15.0) == 0.0 && lightWindow(3.0, nan) == 0.0);
    // the inverse square: 1/d2 beyond the bulb's size, finite at 0, never above 1/0.25^2
    CHECK(near(lightInverseSquare(2.0), 0.25) && near(lightInverseSquare(10.0), 0.01));
    CHECK(near(lightInverseSquare(0.0), 16.0) && near(lightInverseSquare(0.1), 16.0) && near(lightInverseSquare(0.25), 16.0));
    CHECK(lightInverseSquare(0.5) < 16.0 && near(lightInverseSquare(-2.0), 0.25) && std::isfinite(lightInverseSquare(nan)));
    // the hold with no main light counts the frame's seconds as the exposure does (0..MAX_ADAPT_DT), not the raw dt: 4 s held, then one
    // frame of dt = 100 (a hitch) is a quarter of a second, the wait is not over (the review's 3rd round, C)
    {
        const SkyLux keys{ 20000.0, 0.03, 0.0 };
        Tracker t;
        t.update(keys, Sky{ true, false }, 2.0, 0.016, 1.0);
        const double ev0 = t.adapter.ev;
        for (int i = 0; i < 20; ++i) { t.update(keys, Sky{ false, false }, 2.0, 0.2, 1.0); }    // 4 s
        t.update(keys, Sky{ false, false }, 2.0, 100.0, 1.0);                                      // one frame of 100 s: 4.25 in all
        CHECK(near(t.adapter.ev, ev0));
        t.update(keys, Sky{ false, false }, 2.0, -100.0, 1.0);                                     // time does not go back, nor does it count
        CHECK(near(t.adapter.ev, ev0));
        for (int i = 0; i < 4; ++i) { t.update(keys, Sky{ false, false }, 2.0, 0.2, 1.0); }      // 4.25 + 0.8: over 5
        CHECK(t.adapter.ev != ev0);
    }

    // the sun's factor while the sun is down is the main light's (the cloud shader lights by the sun's colour at night too, the
    // exposure follows the moon): at night they are the same, by day it is the sun's own, and over the horizon nothing steps (3rd round, middle)
    {
        const SkyLux nightSkies[] = { { 100000.0, 0.03, 0.0 }, { 20000.0, 0.3, 2000.0 }, { 1000.0, 0.3, 400.0 }, { 1e6, 1e-4, 0.0 }, { 1e-4, 0.3, 0.0 } };
        for (const SkyLux& k : nightSkies)
        {
            const Factors n = computeFactors(k, Sky{ false, true, -0.8 }, 0.0);
            CHECK(n.sun == n.moon);                                                            // night: the one main light's factor
            const Factors m = computeFactors(k, Sky{ false, true, -0.07 }, 0.0);               // in the band, the sun down
            CHECK(m.sun == m.moon);
            const Factors d = computeFactors(k, Sky{ true, false, 0.6 }, 0.0);                 // by day: its own
            CHECK(near(d.sun, clampFactor(sanitizeLux(k.sun, REF_SUN_LUX) / REF_SUN_LUX)));
            // over the horizon: the sun's and the moon's factors step by nothing (sun up just above, down just below)
            const Factors up   = computeFactors(k, Sky{ true, false, 0.0 }, 0.0);
            const Factors down = computeFactors(k, Sky{ false, true, -1e-9 }, 0.0);
            CHECK(near(up.sun, down.sun, 1e-6 * up.sun) && near(up.moon, down.moon, 1e-6 * up.moon));
            // through the band (the sun down) f_sun is the main light's, which the exposure follows: f_sun * r steady is 1, and no step
            double prev = 0.0;
            for (int i = 0; i <= 150; ++i)
            {
                const double h = -1e-9 - 0.15 * i / 150.0;
                const Factors f = computeFactors(k, Sky{ false, true, h }, 0.0);
                const double steady = f.sun * exposureRatio(f.targetEv);
                CHECK(f.hasTarget);
                if (f.sun > MIN_FACTOR && f.sun < MAX_FACTOR && std::fabs(f.targetEv) < MAX_EV_STOPS) { CHECK(near(steady, 1.0, 1e-9)); }
                if (i > 0) { CHECK(f.sun / prev < 1.2 && prev / f.sun < 1.2); }
                prev = f.sun;
            }
        }
    }

    // the same with no moon up (a night with no moon, and the band with the sun down): the sun's factor is the main light's as well
    {
        const SkyLux skies[] = { { 100000.0, 0.03, 0.0 }, { 20000.0, 0.3, 2000.0 }, { 1000.0, 0.3, 400.0 }, { 1e6, 1e-4, 0.0 } };
        for (const SkyLux& k : skies)
        {
            const Factors n = computeFactors(k, Sky{ false, false, -0.8 }, 0.0);
            CHECK(n.sun == n.moon && !n.hasTarget);                                            // night, no moon: no main light, the one factor
            const Factors b = computeFactors(k, Sky{ false, false, -0.07 }, 0.0);
            CHECK(b.sun == b.moon && b.hasTarget);                                             // the band: the sun's remains are the main light
            const Factors u = computeFactors(k, Sky{ false, false }, 0.0);                     // no height known, sun down
            CHECK(u.sun == u.moon);
        }
    }

    // where the factors go (research/416 s29): the colours are sRGB and the shaders make them linear, so the factor goes on the LINEAR light
    // (screenOfLight: colour -> linear -> times f -> times r, the shaders' order). Under the exposure ratio the light is the classic one times
    // f * r: 1 for the main light, 5 P_amb / P_sun for the ambient light. A factor on the sRGB colour (screenOfLightOnSrgb: what it was) is
    // off by f^2.2 to f^2.4 (the review's 4th round: 0.19 times the ground's sun at noon with r = 5, 0.12 at dusk with r = 64, 21 times
    // with a sun of 1e6)
    {
        // the transfer function (the sRGB standard: 0.5 is 0.2140, 0.8 is 0.6038; 0.04045 is where the line meets the curve)
        CHECK(near(srgbToLinear(0.5), 0.21404114, 1e-7) && near(srgbToLinear(0.8), 0.60382734, 1e-7) && near(srgbToLinear(0.02), 0.02 / 12.92, 1e-12));
        // off: the classic picture, to the last bit
        for (double c : { 0.0, 0.02, 0.2, 0.5, 0.8, 1.0, 1.7 })
        {
            CHECK(screenOfLight(c, 1.0, 1.0) == srgbToLinear(c));
        }
        // a factor and its ratio take each other back whatever the colour is
        for (double f : { MIN_FACTOR, 0.1, 0.2, 0.5, 5.0, 20.0, MAX_FACTOR })
        {
            for (double c : { 0.05, 0.3, 0.6, 0.9, 1.4 })
            {
                CHECK(near(screenOfLight(c, f, 1.0 / f), srgbToLinear(c), 1e-12));
            }
        }
        const SkyLux skies[] = { { 20000.0, 0.3, 2000.0 }, { 1000.0, 0.3, 400.0 }, { 1e6, 0.3, 2e5 }, { 100000.0, 0.3, 20000.0 }, { 40000.0, 0.3, 6000.0 } };
        for (const SkyLux& k : skies)
        {
            Tracker t;
            t.update(k, Sky{ true, false, 0.5 }, 0.0, 0.016, 1.0);
            const double r = t.ratio, fSun = t.factors.sun, fAmb = t.factors.ambient;
            const bool inRange = fSun > MIN_FACTOR && fSun < MAX_FACTOR && std::fabs(t.adapter.ev) < MAX_EV_STOPS;
            for (double c : { 0.2, 0.5, 0.8 })
            {
                // the ground's sun (sunlit): the classic one at steady state; a ground in the sun is what the light is
                if (inRange) { CHECK(near(screenOfLight(c, fSun, r), srgbToLinear(c), 1e-9)); }
                // the ambient light (amblit): 5 P_amb / P_sun times the classic one (its factor over the main's)
                CHECK(near(screenOfLight(c, fAmb, r), srgbToLinear(c) * fAmb * r, 1e-12));
                // the old way (the factor on the sRGB colour) is off by about f^2.2: the sun, where it is not 1
                if (inRange && std::fabs(fSun - 1.0) > 0.5)
                {
                    const double old = screenOfLightOnSrgb(c, fSun, r) / srgbToLinear(c);
                    CHECK(old < 0.7 || old > 1.4);
                }
            }
        }
        // the review's three: noon with r = 5 (0.19 times), dusk with r = 64 (0.12), a sun of 1e6 with r = 0.1 (21 times)
        CHECK(screenOfLightOnSrgb(0.8, 0.2, 5.0) / srgbToLinear(0.8) < 0.3);
        CHECK(screenOfLightOnSrgb(0.8, 0.01, 64.0) / srgbToLinear(0.8) < 0.3);
        CHECK(screenOfLightOnSrgb(0.5, 10.0, 0.1) / srgbToLinear(0.5) > 5.0);
        CHECK(near(screenOfLight(0.8, 0.2, 5.0), srgbToLinear(0.8), 1e-12) && near(screenOfLight(0.8, 0.01, 64.0), srgbToLinear(0.8) * 0.64, 1e-12) &&
              near(screenOfLight(0.5, 10.0, 0.1), srgbToLinear(0.5), 1e-12));
        // at night the main light is the moon's (the cloud shader and the haze take the sun's colour then): its factor is the main one
        {
            const SkyLux k{ 100000.0, 0.03, 0.0 };
            Tracker t;
            t.update(k, Sky{ false, true, -0.8 }, 0.0, 0.016, 1.0);
            CHECK(near(screenOfLight(0.6, t.factors.sun, t.ratio), srgbToLinear(0.6), 1e-9));
            CHECK(near(screenOfLight(0.6, t.factors.moon, t.ratio), srgbToLinear(0.6), 1e-9));
        }
    }
    // the pixels of the sky are times the main light's factor after sky_hdr_scale (softenLightF.glsl); what divides the exposure and
    // plus_sky_hdr_scale out to show what it shows (the stars, the Milky Way, the night clouds: plusSkyLight; the lightning's flash) has to
    // divide the factor out as well (research/416 s30): sent with the factor, the screen shows what the shader meant; without, f times it
    {
        auto shown = [&](double wanted, double hdr, double f, double exposureWithRatio, bool factorSent)
        {
            const double kept = wanted / (exposureWithRatio * hdr * (factorSent ? f : 1.0));     // plusSkyLight(): what the shader writes
            return kept * hdr * f * exposureWithRatio;                                          // softenLightF (sRGB made linear aside), then the tone mapping
        };
        for (double f : { MIN_FACTOR, 0.1, 0.2, 1.0, 5.0, MAX_FACTOR })
        {
            for (double r : { MIN_FACTOR, 0.1, 1.0, 5.0, MAX_FACTOR })
            {
                CHECK(near(shown(0.3, 2.0, f, r * 1.5, true), 0.3, 1e-9));                          // exposure 1.5 under the ratio r
                if (std::fabs(f - 1.0) > 0.05) { CHECK(!near(shown(0.3, 2.0, f, r * 1.5, false), 0.3, 1e-3)); }   // the old way: f times it
            }
        }
    }

    if (failures == 0)
    {
        std::printf("physmath_test: all passed\n");
    }
    return failures == 0 ? 0 : 1;
}
