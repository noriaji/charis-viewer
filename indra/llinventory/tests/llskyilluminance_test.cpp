// Stand-alone test of llskyilluminance.cpp (not part of the viewer build). It is built with a small stand-in
// for LLSD (illuminance_stubs/), so it needs nothing else:
//   cl /nologo /EHsc /std:c++17 /W4 /WX /Iilluminance_stubs /I.. llskyilluminance_test.cpp && llskyilluminance_test.exe
#include "../llskyilluminance.cpp"

#include <cstdio>
#include <limits>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); ++failures; } } while (0)
static bool near(double a, double b, double eps = 1e-3) { return std::fabs(a - b) <= eps * std::fabs(b) + 1e-12; }

int main()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // no map, a map of too many keys, a map that is not a map: nothing
    CHECK(!LLSkyIlluminance::fromLLSD(LLSD()).any());
    CHECK(!LLSkyIlluminance::fromLLSD(LLSD("sun")).any());
    {
        LLSD big = LLSD::emptyMap();
        big["sun"] = 5000.0;
        big["k1"] = 1; big["k2"] = 1; big["k3"] = 1; big["k4"] = 1; big["k5"] = 1; big["k6"] = 1; big["k7"] = 1; big["k8"] = 1;
        big["k9"] = 1; big["k10"] = 1; big["k11"] = 1; big["k12"] = 1; big["k13"] = 1; big["k14"] = 1; big["k15"] = 1; big["k16"] = 1;
        CHECK(!LLSkyIlluminance::fromLLSD(big).any());    // 17 keys: malformed
    }

    // reading: clamped to the range, bad types and bad numbers are "no key", unknown keys dropped
    {
        LLSD m = LLSD::emptyMap();
        m["sun"] = 20000.0;
        m["moon"] = 1e12;
        m["ambient"] = nan;
        m["other"] = 5.0;
        const LLSkyIlluminance v = LLSkyIlluminance::fromLLSD(m);
        CHECK(near(v.sun, 20000.0));
        CHECK(v.moon == LLSkyIlluminance::MAX_LUX);
        CHECK(v.ambient == 0.f);
        CHECK(!v.fromLand);
        LLSD n = LLSD::emptyMap();
        n["sun"] = -5.0; n["moon"] = 0.0; n["ambient"] = inf;
        CHECK(!LLSkyIlluminance::fromLLSD(n).any());
        LLSD s = LLSD::emptyMap();
        s["sun"] = "5000";                                  // a string: no key
        CHECK(!LLSkyIlluminance::fromLLSD(s).any());
        LLSD tiny = LLSD::emptyMap();
        tiny["moon"] = 1e-9;                                // below the range: held up to the minimum, still a key
        CHECK(LLSkyIlluminance::fromLLSD(tiny).moon == LLSkyIlluminance::MIN_LUX);
    }

    // writing reads back unchanged; only keys that are there; land is kept
    {
        LLSkyIlluminance v;
        v.sun = 20000.f;
        v.ambient = 0.003f;
        v.fromLand = true;
        const LLSD out = v.toLLSD();
        CHECK(out.has("sun") && out.has("ambient") && !out.has("moon") && out.has("land"));
        const LLSkyIlluminance back = LLSkyIlluminance::fromLLSD(out);
        CHECK(back == v);
        CHECK(LLSkyIlluminance().toLLSD().size() == 0);
        // clamped(): the same as reading what was written
        LLSkyIlluminance w;
        w.sun = -3.f; w.moon = 1e12f; w.ambient = 5.f;
        const LLSkyIlluminance c = w.clamped();
        CHECK(c.sun == 0.f && c.moon == LLSkyIlluminance::MAX_LUX && c.ambient == 5.f);
    }

    // blending: by the logarithm; the ends are the ends; one side without the key takes the reference
    {
        LLSkyIlluminance a, b;
        a.sun = 100.f;  b.sun = 10000.f;
        CHECK(near(LLSkyIlluminance::lerp(a, b, 0.5f).sun, 1000.0));
        CHECK(near(LLSkyIlluminance::lerp(a, b, 0.f).sun, 100.0));
        CHECK(near(LLSkyIlluminance::lerp(a, b, 1.f).sun, 10000.0));
        CHECK(near(LLSkyIlluminance::lerp(a, b, 7.f).sun, 10000.0));       // t held to 0..1
        CHECK(near(LLSkyIlluminance::lerp(a, b, (float)nan).sun, 100.0));
        CHECK(LLSkyIlluminance::lerp(a, b, 0.5f).any());
        CHECK(LLSkyIlluminance::lerp(a, b, 0.5f).moon == 0.f);              // neither side: not in the blend
        LLSkyIlluminance none, day;
        day.sun = 1000.f;
        CHECK(near(LLSkyIlluminance::lerp(none, day, 0.5f).sun, std::sqrt(100000.0 * 1000.0)));   // the reference is the other side
        CHECK(near(LLSkyIlluminance::lerp(none, day, 0.f).sun, LLSkyIlluminance::BLEND_SUN_LUX));
        CHECK(!LLSkyIlluminance::lerp(none, none, 0.5f).any());
        // with no references given: a side without the ambient light takes the other side's value (a night's 0.003 stays)
        LLSkyIlluminance night, plain;
        night.ambient = 0.003f;
        CHECK(near(LLSkyIlluminance::lerp(plain, night, 0.5f).ambient, 0.003));
        CHECK(near(LLSkyIlluminance::lerp(night, plain, 0.25f).ambient, 0.003));
        CHECK(near(LLSkyIlluminance::lerp(plain, night, 0.f).ambient, 0.003));
        // with the references of the two skies (the side without it takes ITS sky's): a geometric mean with the reference
        CHECK(near(LLSkyIlluminance::lerp(plain, night, 0.5f, 4000.f, 0.06f).ambient, std::sqrt(4000.0 * 0.003)));
        CHECK(near(LLSkyIlluminance::lerp(plain, night, 0.f, 4000.f, 0.06f).ambient, 4000.0));
        CHECK(near(LLSkyIlluminance::lerp(night, plain, 1.f, 0.06f, 4000.f).ambient, 4000.0));
        // the ambient reference by the sun's height: the night's below the band, the day's from the horizon up (the sun is up
        // there), a smooth step in the logarithm over the band
        CHECK(near(LLSkyIlluminance::ambientReference(-1.f), 0.06));
        CHECK(near(LLSkyIlluminance::ambientReference(1.f), 20000.0));
        CHECK(near(LLSkyIlluminance::ambientReference(-0.15f), 0.06));
        CHECK(near(LLSkyIlluminance::ambientReference(0.f), 20000.0) && near(LLSkyIlluminance::ambientReference(0.05f), 20000.0));
        CHECK(near(LLSkyIlluminance::ambientReference(-0.075f), 0.2 * std::sqrt(100000.0 * 0.3)));      // the middle: the geometric mean
        CHECK(near(LLSkyIlluminance::ambientReference(-0.1125f), 0.2 * 0.3 * std::pow(100000.0 / 0.3, 0.15625)));   // a quarter: a smooth step
        CHECK(LLSkyIlluminance::ambientReference(-0.01f) > 0.06f && LLSkyIlluminance::ambientReference(-0.01f) < 20000.f);
        CHECK(LLSkyIlluminance::ambientReference((float)nan) == LLSkyIlluminance::ambientReference(-1.f));  // not a number: the night's (as getIsSunUp())
        CHECK(near(LLSkyIlluminance::ambientReference((float)inf), 20000.0) && near(LLSkyIlluminance::ambientReference((float)-inf), 0.06));
        // the night: 0.3 lux against 100000 lux halfway is far under a straight blend
        LLSkyIlluminance n1, n2;
        n1.sun = 100000.f; n2.sun = 0.3f;
        CHECK(LLSkyIlluminance::lerp(n1, n2, 0.5f).sun < 1000.f);
        // land: in between it is marked if either side is; the ends are the ends
        LLSkyIlluminance l1, l2;
        l1.sun = 10.f; l2.sun = 20.f; l2.fromLand = true;
        CHECK(!LLSkyIlluminance::lerp(l1, l2, 0.f).fromLand);
        CHECK(LLSkyIlluminance::lerp(l1, l2, 0.5f).fromLand);
        CHECK(LLSkyIlluminance::lerp(l1, l2, 1.f).fromLand);
    }

    // stripping from a day cycle: only the "illuminance" of each frame
    {
        LLSD day = LLSD::emptyMap();
        day["frames"]["a"]["illuminance"]["sun"] = 5.0;
        day["frames"]["a"]["weather"]["rain"] = 0.5;
        day["frames"]["b"]["gamma"] = 1.0;
        LLSkyIlluminance::stripFromDayCycle(day);
        CHECK(!day["frames"]["a"].has("illuminance") && day["frames"]["a"].has("weather") && day["frames"]["b"].has("gamma"));
        LLSD not_a_day = LLSD("x");
        LLSkyIlluminance::stripFromDayCycle(not_a_day);                       // nothing happens
        LLSD no_frames = LLSD::emptyMap();
        LLSkyIlluminance::stripFromDayCycle(no_frames);
    }

    // marking a sky as LLSD: normalised and marked; no map: untouched
    {
        LLSD sky = LLSD::emptyMap();
        sky["illuminance"]["sun"] = 5000.0;
        LLSkyIlluminance::markSkyLLSDFromLand(sky);
        CHECK(LLSkyIlluminance::fromLLSD(sky["illuminance"]).fromLand && near(LLSkyIlluminance::fromLLSD(sky["illuminance"]).sun, 5000.0));
        LLSD plain = LLSD::emptyMap();
        plain["gamma"] = 1.0;
        LLSkyIlluminance::markSkyLLSDFromLand(plain);
        CHECK(!plain.has("illuminance"));
    }

    if (failures == 0)
    {
        std::printf("llskyilluminance_test: all passed\n");
    }
    return failures == 0 ? 0 : 1;
}
