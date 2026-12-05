/**
 * @file seafft.h
 * @brief The ocean swell's tiles: an FFT sea baked once into two looping tiles
 *        (research/402-shore-waves.md in the sl-viewer repository), and the
 *        small pure functions around them (clock, direction, shifts). No
 *        viewer state here, so a stand-alone test (seafft_test.cpp) covers it.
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

#ifndef PLUS_SEA_SEAFFT_H
#define PLUS_SEA_SEAFFT_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace plus::sea::fft
{
    constexpr int GRID    = 128;    // texels per side of a tile
    constexpr int FRAMES  = 64;     // frames (array layers) of one loop
    constexpr int MIPS    = 8;      // 128, 64, ... 1
    constexpr int CASCADES = 2;     // a wide tile and a narrow one
    constexpr double GRAVITY = 9.81;

    // The two tiles. The side and the period are the unscaled values; the
    // sea's size (PlusSeaSwellScale s) makes the side s times, the period
    // sqrt(s) times (deep water: the period grows with the square root of the
    // wavelength), at run time. All the numbers are for tuning at the first
    // look (research/402 8.3 gate A); none of them is a promise.
    struct Cascade
    {
        double side_m;          // one tile's side
        double period_s;        // the loop: the tile comes back to itself after this
        double wind_mps;        // the sea's wind: sets the longest wave (L = wind^2 / g)
        double min_wavelength;  // the band's short end; raised to the time sampling's limit (see maxWaveNumber)
        double max_wavelength;  // the band's long end
        double rms_slope;       // the slope's root mean square the tile is scaled to (before the run-time strength)
        double choppiness;      // how far the water is pushed sideways (the foam source's strength)
    };
    const Cascade& cascade(int index);

    // The tile's waves, as frames: the shortest wave a loop of FRAMES frames can
    // hold. Between two frames the shader blends linearly, which holds a wave
    // of 4 frames a period or longer; a faster one would fold into a slow
    // wave going the other way. Highest wave number k (rad/m) of the cascade
    // for that, with the angular frequency rounded to whole turns of the loop.
    double maxWaveNumber(const Cascade& c);

    // Frames a texel of the finished tile holds, RGBA16F (half floats):
    //   R, G  the slope dh/dx, dh/dy (the tile's axes)
    //   B     the foam source: 1 - J (J: the Jacobian of the choppy surface), scaled so its
    //         99.5th percentile over the loop is 1, and 0 where the water stretches
    //   A     the slope's variance inside the texel (0 at the base; the mips fill it, as
    //         the mean of the slopes' squares less the square of their mean)
    // Layout of a cascade's bake: the mips one after another (mip 0 first), each mip all
    // FRAMES layers one after another, each layer GRID >> mip rows of texels, 4 halves a texel.
    constexpr int mipSide(int mip) { return GRID >> mip; }
    size_t mipHalfCount(int mip);       // halves in one mip (all frames)
    size_t mipHalfOffset(int mip);      // halves before the mip
    size_t totalHalfCount();            // the whole bake of one cascade

    struct BakeStats
    {
        double rms_slope_before = 0.0;  // before the scaling to the cascade's rms_slope
        double foam_scale = 0.0;        // the divisor that made the 99.5th percentile 1
    };

    // Bakes one cascade (index 0..CASCADES-1) into out (resized). seed: the
    // random sea's seed. cancel: polled between frames (null: never); a bake
    // asked to stop returns false, and out is then empty or half made: not to be used. A failed
    // allocation returns false too (out empty). Safe to run on any thread; makes no use of
    // anything global.
    bool bakeCascade(int index, std::uint64_t seed, std::vector<std::uint16_t>& out,
                     const std::atomic<bool>* cancel, BakeStats* stats);

    // ---- pure helpers the runtime and the test share ----

    // float <-> half (round to nearest even; out of range goes to the largest finite value).
    std::uint16_t floatToHalf(float value);
    float halfToFloat(std::uint16_t value);

    // The world's (x, y) in a tile's own axes, for a swell that travels in the direction of
    // angle (radians, from +x towards +y): q = R p with R = [[c, s], [-s, c]]. A tile's waves
    // travel along its +x, so the world's direction (cos angle, sin angle) is +x in q.
    void toTile(double cos_a, double sin_a, double x, double y, double& qx, double& qy);
    // A slope (gx, gy) in the tile's axes, in the world's: R^T g.
    void slopeToWorld(double cos_a, double sin_a, double gx, double gy, double& wx, double& wy);

    // The frame position (0 up to FRAMES, excluded) of a cascade at a time: the loop
    // is period_s * sqrt(scale) long. F64, so a long session keeps its precision.
    double framePosition(double seconds, double period_s, double scale);

    // x mod side, in [0, side).
    double wrapTo(double value, double side);

    // The angle moved towards target by at most max_step (radians), the short way round.
    double turnTowards(double angle, double target, double max_step);

    // One step of a swell's direction following the water's: the angle turns towards target by
    // at most max_step, about the point (cam_x, cam_y) (the camera's world position): the tile's
    // coordinate there is the same before and after (R old p + extra = R new p + extra), so what
    // is in front of the camera stays and only the far water slides. extra (x, y) is the tile's
    // translation (see tileShift); it is changed by the step. Returns the new angle.
    double followStep(double angle, double target, double max_step, double cam_x, double cam_y,
                      double& extra_x, double& extra_y);

    // The tiles' shift for a cascade: the tile's coordinate of a world point (agent
    // space p, agent origin at global_origin) is q = R p + shift, and shift = wrap(R * global_origin + extra, side).
    void tileShift(double cos_a, double sin_a, double origin_x, double origin_y, double extra_x, double extra_y,
                   double side, double& shift_x, double& shift_y);
}

#endif // PLUS_SEA_SEAFFT_H
