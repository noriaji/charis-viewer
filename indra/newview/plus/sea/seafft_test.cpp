// A stand-alone test of seafft.cpp (not built with the viewer). From this folder:
//   cl /nologo /EHsc /O2 /std:c++17 seafft_test.cpp seafft.cpp && seafft_test
// Prints one line per check and exits 1 when any fails. SEAFFT_TEST_QUICK=1 bakes the narrow tile only.
#include "seafft.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace plus::sea::fft;

static int sFailed = 0;
static void check(bool ok, const char* what, double a = 0.0, double b = 0.0)
{
    std::printf("%s  %s  (%g, %g)\n", ok ? "ok  " : "FAIL", what, a, b);
    if (!ok)
    {
        ++sFailed;
    }
}

static float texel(const std::vector<std::uint16_t>& bake, int mip, int frame, int x, int y, int channel)
{
    const int side = mipSide(mip);
    const size_t i = mipHalfOffset(mip) + (((size_t)frame * side + y) * side + x) * 4 + channel;
    return halfToFloat(bake[i]);
}

static void testHalf()
{
    check(floatToHalf(0.f) == 0, "half: zero");
    check(floatToHalf(1.f) == 0x3C00, "half: one");
    check(floatToHalf(-2.f) == 0xC000, "half: minus two");
    check(floatToHalf(1e9f) == 0x7BFF, "half: too large goes to the largest finite");
    check(floatToHalf(-1e9f) == 0xFBFF, "half: too large, negative");
    check(halfToFloat(0x3C00) == 1.f && halfToFloat(0xC000) == -2.f, "half: back");
    double worst = 0.0;
    for (int i = -4000; i <= 4000; ++i)
    {
        const float v = (float)i * 0.00037f;
        const float back = halfToFloat(floatToHalf(v));
        worst = std::fmax(worst, std::fabs(back - v) / std::fmax(std::fabs(v), 6.2e-5f));
    }
    check(worst < 0.0006, "half: round trip within the format's precision", worst);
    // subnormals
    const float tiny = 3.0e-6f;
    check(std::fabs(halfToFloat(floatToHalf(tiny)) - tiny) < 6.0e-8f, "half: a subnormal", halfToFloat(floatToHalf(tiny)), tiny);
}

static void testHelpers()
{
    check(plus::sea::fft::wrapTo(-1.0, 256.0) == 255.0, "wrapTo: negative");
    check(plus::sea::fft::wrapTo(512.0, 256.0) == 0.0, "wrapTo: a whole number of sides");
    const double p0 = framePosition(0.0, 32.0, 1.0);
    const double p1 = framePosition(32.0, 32.0, 1.0);
    check(p0 == 0.0 && p1 == 0.0, "framePosition: the loop closes after its period");
    check(std::fabs(framePosition(16.0, 32.0, 1.0) - 32.0) < 1e-9, "framePosition: half way");
    // size 4 x: the period doubles (sqrt), so after 32 s a loop of 64 s is half done
    check(std::fabs(framePosition(32.0, 32.0, 4.0) - 32.0) < 1e-9, "framePosition: size 4 doubles the period", framePosition(32.0, 32.0, 4.0));
    check(framePosition(-5.0, 32.0, 1.0) >= 0.0 && framePosition(-5.0, 32.0, 1.0) < 64.0, "framePosition: before zero stays in range");
    // a day of seconds keeps its precision
    const double day = framePosition(86400.0 * 3 + 0.25, 27.0, 1.0);
    check(day >= 0.0 && day < 64.0, "framePosition: after days", day);

    check(std::fabs(turnTowards(0.0, 0.5, 0.1) - 0.1) < 1e-12, "turnTowards: a step");
    check(turnTowards(0.0, 0.05, 0.1) == 0.05, "turnTowards: arrives");
    const double across = turnTowards(3.1, -3.1, 0.05);    // the short way round goes through pi
    check(across > 3.1 || across < -3.1 + 0.05, "turnTowards: the short way round", across);
    check(std::fabs(turnTowards(-3.1, 3.1, 0.05)) > 3.1, "turnTowards: the short way round, the other side");

    // a swell that travels along (cos a, sin a): +x of the tile
    for (double a = -3.0; a < 3.2; a += 0.7)
    {
        double q0x, q0y, q1x, q1y;
        toTile(std::cos(a), std::sin(a), 10.0, -4.0, q0x, q0y);
        toTile(std::cos(a), std::sin(a), 10.0 + std::cos(a), -4.0 + std::sin(a), q1x, q1y);
        check(std::fabs(q1x - q0x - 1.0) < 1e-12 && std::fabs(q1y - q0y) < 1e-12, "toTile: a step along the direction is +1 along the tile's x", a);
        double wx, wy;
        slopeToWorld(std::cos(a), std::sin(a), 1.0, 0.0, wx, wy);
        check(std::fabs(wx - std::cos(a)) < 1e-12 && std::fabs(wy - std::sin(a)) < 1e-12, "slopeToWorld: the tile's +x slope is the direction's", a);
    }

    // The tile's coordinate of a world point does not depend on where the agent's origin is:
    // a point p (agent space) with the origin O is p - d with O + d.
    for (double a = -3.0; a < 3.2; a += 0.9)
    {
        const double c = std::cos(a);
        const double s = std::sin(a);
        const double side = 64.0;
        double sx0, sy0, sx1, sy1, qx0, qy0, qx1, qy1;
        tileShift(c, s, 256.0 * 1000.0 + 17.0, 256.0 * 999.0 + 5.0, 0.3, 0.7, side, sx0, sy0);
        tileShift(c, s, 256.0 * 1000.0 + 17.0 + 256.0, 256.0 * 999.0 + 5.0 - 256.0, 0.3, 0.7, side, sx1, sy1);
        toTile(c, s, 100.0, 60.0, qx0, qy0);
        toTile(c, s, 100.0 - 256.0, 60.0 + 256.0, qx1, qy1);
        const double u0 = wrapTo(qx0 + sx0, side) / side;
        const double u1 = wrapTo(qx1 + sx1, side) / side;
        const double v0 = wrapTo(qy0 + sy0, side) / side;
        const double v1 = wrapTo(qy1 + sy1, side) / side;
        const double du = std::fabs(u0 - u1);
        const double dv = std::fabs(v0 - v1);
        check((du < 1e-9 || du > 1.0 - 1e-9) && (dv < 1e-9 || dv > 1.0 - 1e-9), "tileShift: the tile is fixed to the world when the origin moves", du, dv);
    }
}

// The tile's coordinate (0..1 over the side) of an agent-space point, for the direction and extra given.
static void tileUv(double angle, double ex, double ey, double ox, double oy, double px, double py, double side, double& u, double& v)
{
    double sx, sy, qx, qy;
    tileShift(std::cos(angle), std::sin(angle), ox, oy, ex, ey, side, sx, sy);
    toTile(std::cos(angle), std::sin(angle), px, py, qx, qy);
    u = wrapTo(qx + sx, side) / side;
    v = wrapTo(qy + sy, side) / side;
}

static void testFollow()
{
    const double side = 64.0;
    const double ox = 256.0 * 1000.0 + 17.0, oy = 256.0 * 999.0 + 5.0;     // the agent's origin in the world
    const double cx = 120.0, cy = -35.0;                                   // the camera, agent space
    double angle = 0.4, ex = 0.3, ey = 0.7;
    for (int step = 0; step < 40; ++step)
    {
        double u0, v0, u1, v1;
        tileUv(angle, ex, ey, ox, oy, cx, cy, side, u0, v0);
        const double target = step < 20 ? 2.5 : -2.9;
        const double next = followStep(angle, target, 0.035, ox + cx, oy + cy, ex, ey);
        tileUv(next, ex, ey, ox, oy, cx, cy, side, u1, v1);
        const double du = std::fabs(u0 - u1), dv = std::fabs(v0 - v1);
        const bool same = (du < 1e-9 || du > 1.0 - 1e-9) && (dv < 1e-9 || dv > 1.0 - 1e-9);
        if (!same)
        {
            check(false, "followStep: the tile under the camera stays when the direction turns one step", du, dv);
            return;
        }
        angle = next;
    }
    check(std::fabs(angle - 1.8) < 1e-9, "followStep: the direction turns the short way round (through pi) to the second target", angle);
    // a far point does slide (the step is a turn, not nothing)
    double u0, v0, u1, v1;
    double ex2 = 0.0, ey2 = 0.0;
    tileUv(0.0, ex2, ey2, ox, oy, 5000.0, 0.0, side, u0, v0);
    const double next = followStep(0.0, 1.0, 0.035, ox + cx, oy + cy, ex2, ey2);
    tileUv(next, ex2, ey2, ox, oy, 5000.0, 0.0, side, u1, v1);
    check(next == 0.035 && (std::fabs(u0 - u1) > 1e-6 || std::fabs(v0 - v1) > 1e-6), "followStep: far water slides", next);
    check(followStep(1.0, 1.0, 0.035, 0.0, 0.0, ex2, ey2) == 1.0, "followStep: no step when there already");
}

static void testBake(int index, std::vector<std::uint16_t>& bake)
{
    const Cascade& c = cascade(index);
    BakeStats stats;
    check(bakeCascade(index, 0x5EA5EEDull, bake, nullptr, &stats), "bake: finishes");
    check(bake.size() == totalHalfCount(), "bake: size", (double)bake.size(), (double)totalHalfCount());
    if (bake.size() != totalHalfCount())
    {
        return;
    }
    // finite everywhere
    size_t bad = 0;
    for (std::uint16_t h : bake)
    {
        if ((h & 0x7C00) == 0x7C00)
        {
            ++bad;
        }
    }
    check(bad == 0, "bake: no infinity or NaN", (double)bad);

    // the slopes' root mean square at frame 0 is the cascade's
    double sum = 0.0;
    for (int y = 0; y < GRID; ++y)
    {
        for (int x = 0; x < GRID; ++x)
        {
            const double sx = texel(bake, 0, 0, x, y, 0);
            const double sy = texel(bake, 0, 0, x, y, 1);
            sum += sx * sx + sy * sy;
        }
    }
    const double rms = std::sqrt(sum / (GRID * GRID));
    check(std::fabs(rms / c.rms_slope - 1.0) < 0.01, "bake: the slopes' rms is the cascade's", rms, c.rms_slope);

    // the loop's seam: frame 63 -> 0 moves as much as frame 0 -> 1 (no jump)
    auto step = [&](int a, int b)
    {
        double d = 0.0;
        for (int y = 0; y < GRID; ++y)
        {
            for (int x = 0; x < GRID; ++x)
            {
                const double dx = texel(bake, 0, a, x, y, 0) - texel(bake, 0, b, x, y, 0);
                const double dy = texel(bake, 0, a, x, y, 1) - texel(bake, 0, b, x, y, 1);
                d += dx * dx + dy * dy;
            }
        }
        return std::sqrt(d / (GRID * GRID));
    };
    const double typical = (step(0, 1) + step(20, 21) + step(40, 41)) / 3.0;
    const double seam = step(63, 0);
    check(seam < 1.5 * typical && seam > 0.5 * typical, "bake: the loop's seam is a step like any other", seam, typical);
    // and frame 32 is not frame 0 (not a still picture): the waves that make an even number of
    // turns are back in step at the half, so a third of two unrelated seas' distance (sqrt(2) x rms) will do
    check(step(0, 32) > 0.3 * std::sqrt(2.0) * c.rms_slope, "bake: the sea moves", step(0, 32), c.rms_slope);

    // the waves travel along +x (the wind): a feature of frame 0 at x is at x + shift in frame 1, shift > 0
    double best_corr = -1e30;
    int best_shift = 0;
    for (int shift = -12; shift <= 12; ++shift)
    {
        double corr = 0.0;
        for (int y = 0; y < GRID; ++y)
        {
            for (int x = 0; x < GRID; ++x)
            {
                corr += texel(bake, 0, 0, x, y, 0) * texel(bake, 0, 1, (x + shift + GRID) % GRID, y, 0);
            }
        }
        if (corr > best_corr)
        {
            best_corr = corr;
            best_shift = shift;
        }
    }
    check(best_shift > 0, "bake: the waves travel towards +x", best_shift);

    // The foam source is where the surface is a crest (the slope falls along x/y): it
    // correlates with minus the slopes' divergence.
    double sab = 0.0, saa = 0.0, sbb = 0.0;
    size_t over = 0;
    size_t count = 0;
    for (int f = 0; f < FRAMES; f += 4)
    {
        for (int y = 0; y < GRID; ++y)
        {
            for (int x = 0; x < GRID; ++x)
            {
                const double div = (texel(bake, 0, f, (x + 1) % GRID, y, 0) - texel(bake, 0, f, (x + GRID - 1) % GRID, y, 0)) * 0.5
                                 + (texel(bake, 0, f, x, (y + 1) % GRID, 1) - texel(bake, 0, f, x, (y + GRID - 1) % GRID, 1)) * 0.5;
                const double foam = texel(bake, 0, f, x, y, 2);
                sab += -div * foam;
                saa += div * div;
                sbb += foam * foam;
                over += foam >= 1.0f ? 1 : 0;
                ++count;
            }
        }
    }
    const double correlation = sab / std::sqrt(saa * sbb + 1e-30);
    check(correlation > 0.2, "bake: the foam source sits on the crests (positive with minus the divergence)", correlation);
    const double over_share = (double)over / (double)count;
    check(over_share > 0.001 && over_share < 0.02, "bake: about half a percent of the texels reach foam 1", over_share);
    check(stats.foam_scale > 0.0, "bake: the foam scale was found", stats.foam_scale);

    // the mips: the mean slope is kept, the variance is not negative and grows with the mip
    double v1 = 0.0, v4 = 0.0, mean_err = 0.0;
    for (int y = 0; y < 8; ++y)
    {
        for (int x = 0; x < 8; ++x)
        {
            v4 += texel(bake, 4, 5, x, y, 3);
            const float m = texel(bake, 4, 5, x, y, 0);
            double mean0 = 0.0;
            for (int dy = 0; dy < 16; ++dy)
            {
                for (int dx = 0; dx < 16; ++dx)
                {
                    mean0 += texel(bake, 0, 5, x * 16 + dx, y * 16 + dy, 0);
                }
            }
            mean_err = std::fmax(mean_err, std::fabs(mean0 / 256.0 - m));
        }
    }
    for (int y = 0; y < 64; ++y)
    {
        for (int x = 0; x < 64; ++x)
        {
            v1 += texel(bake, 1, 5, x, y, 3);
        }
    }
    check(texel(bake, 0, 5, 3, 3, 3) == 0.f, "mips: the base has no variance");
    check(mean_err < 0.002, "mips: the mean slope is the mean of the texels", mean_err);
    check(v4 / 64.0 > v1 / 4096.0, "mips: the variance grows with the mip", v4 / 64.0, v1 / 4096.0);

    // the same seed makes the same sea
    std::vector<std::uint16_t> again;
    check(bakeCascade(index, 0x5EA5EEDull, again, nullptr, nullptr) && again == bake, "bake: the same seed, the same tile");
    std::vector<std::uint16_t> other;
    bakeCascade(index, 0x1234ull, other, nullptr, nullptr);
    check(other != bake, "bake: another seed, another tile");
}

static void testCancel()
{
    std::atomic<bool> stop{ true };
    std::vector<std::uint16_t> out;
    check(!bakeCascade(1, 1, out, &stop, nullptr), "bake: stopped on request");
}

int main()
{
    testHalf();
    testHelpers();
    testFollow();
    testCancel();
    std::vector<std::uint16_t> bake;
    testBake(1, bake);
    if (!std::getenv("SEAFFT_TEST_QUICK"))
    {
        testBake(0, bake);
    }
    std::printf(sFailed ? "FAILED: %d\n" : "all ok\n", sFailed);
    return sFailed ? 1 : 0;
}
