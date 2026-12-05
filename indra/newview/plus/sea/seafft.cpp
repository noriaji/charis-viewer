/**
 * @file seafft.cpp
 * @brief The ocean swell's tiles: an FFT sea baked into looping tiles
 *        (research/402-shore-waves.md in the sl-viewer repository).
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

// The sea: waves of a Phillips spectrum (the spectrum is the textbook one; the
// code is written for this viewer, nothing is copied) with the angular
// frequencies rounded to whole turns of the loop, so that FRAMES frames close
// the loop exactly. Per frame three inverse FFTs give the slopes (two real
// fields in one complex transform) and the choppy surface's second derivatives
// (the foam source). Pure: no viewer headers.

#include "seafft.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <new>
#include <random>

namespace plus::sea::fft
{
    namespace
    {
        using Complex = std::complex<double>;
        constexpr double PI = 3.14159265358979323846;
        constexpr int FOAM_SAMPLE_STRIDE = 5;       // every fifth texel decides the foam's scale
        constexpr double FOAM_PERCENTILE = 0.995;
        constexpr float FOAM_MAX = 8.f;             // what the foam source is clamped to after its scaling
        constexpr double DIRECTION_POWER = 2.0;     // the spectrum's spread: (cos angle)^(2 x this)
        constexpr double AGAINST_WIND = 0.07;       // the share of the waves that go against the wind
        constexpr int MAX_TURNS_PER_LOOP = 16;      // 4 frames a period of 64: the shortest the blend can hold

        const Cascade CASCADES_TABLE[CASCADES] = {
            //  side  period  wind  min_wl  max_wl  rms_slope  choppiness
            { 256.0, 32.0, 24.0, 24.0, 256.0, 0.060, 2.0 },     // wide: the swell itself
            {  64.0, 27.0, 11.0,  4.0,  24.0, 0.080, 2.5 },     // narrow: the shorter waves on it
        };

        // A fixed-size 2-D inverse FFT (e^{+i k x}, not normalised: a spectrum's sum).
        class Fft2D
        {
        public:
            Fft2D() : mReverse(GRID), mTwiddle(GRID / 2), mColumn(GRID)
            {
                int bits = 0;
                while ((1 << bits) < GRID)
                {
                    ++bits;
                }
                for (int i = 0; i < GRID; ++i)
                {
                    int r = 0;
                    for (int b = 0; b < bits; ++b)
                    {
                        r |= ((i >> b) & 1) << (bits - 1 - b);
                    }
                    mReverse[i] = r;
                }
                for (int i = 0; i < GRID / 2; ++i)
                {
                    mTwiddle[i] = std::polar(1.0, 2.0 * PI * i / GRID);
                }
            }

            // data: GRID x GRID, row iy at data[iy * GRID]. row_used[iy] == 0: that row is all zero
            // (left as it is: the transform of zeros), which saves the rows' pass most of its work.
            void inverse(Complex* data, const char* row_used)
            {
                for (int iy = 0; iy < GRID; ++iy)
                {
                    if (row_used[iy])
                    {
                        transform(data + (size_t)iy * GRID);
                    }
                }
                for (int ix = 0; ix < GRID; ++ix)
                {
                    for (int iy = 0; iy < GRID; ++iy)
                    {
                        mColumn[iy] = data[(size_t)iy * GRID + ix];
                    }
                    transform(mColumn.data());
                    for (int iy = 0; iy < GRID; ++iy)
                    {
                        data[(size_t)iy * GRID + ix] = mColumn[iy];
                    }
                }
            }

        private:
            // 1-D, in place, GRID points.
            void transform(Complex* a)
            {
                for (int i = 0; i < GRID; ++i)
                {
                    const int j = mReverse[i];
                    if (i < j)
                    {
                        std::swap(a[i], a[j]);
                    }
                }
                for (int len = 2; len <= GRID; len <<= 1)
                {
                    const int half = len / 2;
                    const int step = GRID / len;
                    for (int start = 0; start < GRID; start += len)
                    {
                        for (int k = 0; k < half; ++k)
                        {
                            const Complex w = mTwiddle[(size_t)k * step];
                            const Complex u = a[start + k];
                            const Complex v = a[start + k + half] * w;
                            a[start + k] = u + v;
                            a[start + k + half] = u - v;
                        }
                    }
                }
            }

            std::vector<int> mReverse;
            std::vector<Complex> mTwiddle;
            std::vector<Complex> mColumn;
        };

        // The same normal numbers on every machine for one seed: a Box-Muller from the raw bits
        // of a 64-bit Mersenne twister (std::normal_distribution is the library's to define).
        class Gaussian
        {
        public:
            explicit Gaussian(std::uint64_t seed) : mEngine(seed) {}
            void pair(double& a, double& b)
            {
                const double u1 = unit();
                const double u2 = unit();
                const double r = std::sqrt(-2.0 * std::log(u1));
                a = r * std::cos(2.0 * PI * u2);
                b = r * std::sin(2.0 * PI * u2);
            }

        private:
            double unit()   // (0, 1]
            {
                return ((double)(mEngine() >> 11) + 1.0) / 9007199254740992.0;
            }
            std::mt19937_64 mEngine;
        };

        struct Mode
        {
            int ix = 0;
            int iy = 0;
            double kx = 0.0;
            double ky = 0.0;
            double kk = 0.0;        // |k|
            int turns = 1;          // the angular frequency, in whole turns of the loop
            Complex a;              // the wave going the way of k
            Complex a_minus;        // the wave going the way of -k (conjugated when used)
        };

        double phillips(double kx, double ky, double kk, double wind)
        {
            const double big_l = wind * wind / GRAVITY;
            const double along = kx / kk;       // the wind blows along +x
            double p = std::exp(-1.0 / ((kk * big_l) * (kk * big_l))) / (kk * kk * kk * kk) * std::pow(along * along, DIRECTION_POWER);
            if (along < 0.0)
            {
                p *= AGAINST_WIND;
            }
            return p;
        }

        // The tile's waves: every grid wave number inside the band.
        std::vector<Mode> makeModes(int index, std::uint64_t seed)
        {
            const Cascade& c = cascade(index);
            Gaussian gauss(seed + 0x9E3779B97F4A7C15ull * (std::uint64_t)(index + 1));
            // a random number pair for every grid point, in a fixed order, band or not
            std::vector<Complex> noise((size_t)GRID * GRID);
            for (auto& value : noise)
            {
                double re = 0.0;
                double im = 0.0;
                gauss.pair(re, im);
                value = Complex(re, im) * std::sqrt(0.5);
            }
            const double k_min = 2.0 * PI / c.max_wavelength;
            const double k_max = std::min(2.0 * PI / c.min_wavelength, maxWaveNumber(c));
            const double split = 2.0 * PI / cascade(0).min_wavelength;     // the wide tile ends where the narrow one begins
            const double omega0 = 2.0 * PI / c.period_s;
            std::vector<Mode> modes;
            for (int iy = 0; iy < GRID; ++iy)
            {
                for (int ix = 0; ix < GRID; ++ix)
                {
                    const int nx = ix < GRID / 2 ? ix : ix - GRID;
                    const int ny = iy < GRID / 2 ? iy : iy - GRID;
                    if (nx == -GRID / 2 || ny == -GRID / 2)
                    {
                        continue;   // the Nyquist row and column have no partner: never in a band
                    }
                    const double kx = 2.0 * PI * nx / c.side_m;
                    const double ky = 2.0 * PI * ny / c.side_m;
                    const double kk = std::sqrt(kx * kx + ky * ky);
                    if (kk < k_min || kk > k_max || (index == 0 && kk >= split) || (index > 0 && kk < split))
                    {
                        continue;
                    }
                    const int turns = (int)std::lround(std::sqrt(GRAVITY * kk) / omega0);
                    if (turns < 1 || turns > MAX_TURNS_PER_LOOP)
                    {
                        continue;
                    }
                    const int mx = (GRID - ix) % GRID;
                    const int my = (GRID - iy) % GRID;
                    const double amplitude = std::sqrt(phillips(kx, ky, kk, c.wind_mps));
                    const double amplitude_minus = std::sqrt(phillips(-kx, -ky, kk, c.wind_mps));
                    Mode m;
                    m.ix = ix;
                    m.iy = iy;
                    m.kx = kx;
                    m.ky = ky;
                    m.kk = kk;
                    m.turns = turns;
                    m.a = noise[(size_t)iy * GRID + ix] * amplitude;
                    m.a_minus = noise[(size_t)my * GRID + mx] * amplitude_minus;
                    modes.push_back(m);
                }
            }
            return modes;
        }

        // The spectra of one frame into the three arrays (the caller cleared them and the row
        // flags). frame: 0..FRAMES-1; amplitude: the cascade's scaling.
        void fillSpectra(const std::vector<Mode>& modes, int frame, double amplitude,
                         Complex* slopes, Complex* second_a, Complex* second_b,
                         char* rows_slopes, char* rows_second_a, char* rows_second_b, bool with_second)
        {
            for (const Mode& m : modes)
            {
                const double phase = 2.0 * PI * (double)(((long long)m.turns * frame) % FRAMES) / FRAMES;
                const Complex forward = std::polar(1.0, -phase);
                const Complex backward = std::polar(1.0, phase);
                const Complex h = amplitude * (m.a * forward + std::conj(m.a_minus) * backward);
                const size_t cell = (size_t)m.iy * GRID + m.ix;
                // the slopes: dh/dx = IFFT(i kx H), dh/dy = IFFT(i ky H), as one complex field sx + i sy
                slopes[cell] = Complex(0.0, 1.0) * h * Complex(m.kx, m.ky);
                rows_slopes[m.iy] = 1;
                if (with_second)
                {
                    // the choppy surface moves by D = IFFT(i k/|k| H): its derivatives are
                    // Dxx = -kx^2/|k| h, Dyy = -ky^2/|k| h, Dxy = -kx ky/|k| h
                    const Complex scaled = h / m.kk;
                    second_a[cell] = -scaled * Complex(m.kx * m.kx, m.ky * m.ky);
                    second_b[cell] = -scaled * (m.kx * m.ky);
                    rows_second_a[m.iy] = 1;
                    rows_second_b[m.iy] = 1;
                }
            }
        }

        // One level down: the mean of 2 x 2 texels with the wrap (the sizes are powers of two).
        struct MipLevel
        {
            int side = 0;
            std::vector<float> sx, sy, foam, square;    // square: the mean of sx^2 + sy^2
        };

        void downsample(const MipLevel& from, MipLevel& to)
        {
            to.side = from.side / 2;
            const size_t count = (size_t)to.side * to.side;
            to.sx.assign(count, 0.f);
            to.sy.assign(count, 0.f);
            to.foam.assign(count, 0.f);
            to.square.assign(count, 0.f);
            for (int y = 0; y < to.side; ++y)
            {
                for (int x = 0; x < to.side; ++x)
                {
                    const size_t i0 = (size_t)(2 * y) * from.side + 2 * x;
                    const size_t i1 = i0 + 1;
                    const size_t i2 = i0 + from.side;
                    const size_t i3 = i2 + 1;
                    const size_t o = (size_t)y * to.side + x;
                    to.sx[o] = 0.25f * (from.sx[i0] + from.sx[i1] + from.sx[i2] + from.sx[i3]);
                    to.sy[o] = 0.25f * (from.sy[i0] + from.sy[i1] + from.sy[i2] + from.sy[i3]);
                    to.foam[o] = 0.25f * (from.foam[i0] + from.foam[i1] + from.foam[i2] + from.foam[i3]);
                    to.square[o] = 0.25f * (from.square[i0] + from.square[i1] + from.square[i2] + from.square[i3]);
                }
            }
        }

        void writeLevel(const MipLevel& level, int mip, int frame, std::uint16_t* out)
        {
            const size_t side2 = (size_t)level.side * level.side;
            std::uint16_t* dst = out + mipHalfOffset(mip) + (size_t)frame * side2 * 4;
            for (size_t i = 0; i < side2; ++i)
            {
                const float mean_square = level.sx[i] * level.sx[i] + level.sy[i] * level.sy[i];
                const float variance = mip == 0 ? 0.f : std::max(0.f, level.square[i] - mean_square);
                dst[i * 4 + 0] = floatToHalf(level.sx[i]);
                dst[i * 4 + 1] = floatToHalf(level.sy[i]);
                dst[i * 4 + 2] = floatToHalf(level.foam[i]);
                dst[i * 4 + 3] = floatToHalf(variance);
            }
        }
    }

    const Cascade& cascade(int index)
    {
        return CASCADES_TABLE[std::min(std::max(index, 0), CASCADES - 1)];
    }

    double maxWaveNumber(const Cascade& c)
    {
        const double omega = (double)MAX_TURNS_PER_LOOP * 2.0 * PI / c.period_s;
        return omega * omega / GRAVITY;
    }

    size_t mipHalfCount(int mip)
    {
        const size_t side = (size_t)mipSide(mip);
        return (size_t)FRAMES * side * side * 4;
    }

    size_t mipHalfOffset(int mip)
    {
        size_t offset = 0;
        for (int m = 0; m < mip; ++m)
        {
            offset += mipHalfCount(m);
        }
        return offset;
    }

    size_t totalHalfCount()
    {
        return mipHalfOffset(MIPS);
    }

    bool bakeCascade(int index, std::uint64_t seed, std::vector<std::uint16_t>& out,
                     const std::atomic<bool>* cancel, BakeStats* stats)
    {
        const auto stopped = [cancel]() { return cancel && cancel->load(std::memory_order_relaxed); };
        try
        {
            const Cascade& c = cascade(index);
            const std::vector<Mode> modes = makeModes(index, seed);
            if (modes.empty())
            {
                return false;
            }
            const size_t cells = (size_t)GRID * GRID;
            Fft2D fft;
            std::vector<Complex> slopes(cells), second_a(cells), second_b(cells);
            std::vector<char> rows_slopes(GRID), rows_second_a(GRID), rows_second_b(GRID);

            // The scaling: the slopes' root mean square of frame 0 made the cascade's rms_slope.
            double amplitude = 1.0;
            {
                std::fill(rows_slopes.begin(), rows_slopes.end(), 0);
                fillSpectra(modes, 0, 1.0, slopes.data(), nullptr, nullptr, rows_slopes.data(), nullptr, nullptr, false);
                fft.inverse(slopes.data(), rows_slopes.data());
                double sum = 0.0;
                for (size_t i = 0; i < cells; ++i)
                {
                    sum += std::norm(slopes[i]);
                }
                const double rms = std::sqrt(sum / (double)cells);
                if (!(rms > 0.0) || !std::isfinite(rms))
                {
                    return false;
                }
                amplitude = c.rms_slope / rms;
                if (stats)
                {
                    stats->rms_slope_before = rms;
                }
            }

            // Every frame's slopes and raw foam source; the foam's scale needs all of them.
            std::vector<float> fields((size_t)FRAMES * cells * 3);
            for (int frame = 0; frame < FRAMES; ++frame)
            {
                if (stopped())
                {
                    return false;
                }
                std::fill(slopes.begin(), slopes.end(), Complex());
                std::fill(second_a.begin(), second_a.end(), Complex());
                std::fill(second_b.begin(), second_b.end(), Complex());
                std::fill(rows_slopes.begin(), rows_slopes.end(), 0);
                std::fill(rows_second_a.begin(), rows_second_a.end(), 0);
                std::fill(rows_second_b.begin(), rows_second_b.end(), 0);
                fillSpectra(modes, frame, amplitude, slopes.data(), second_a.data(), second_b.data(),
                            rows_slopes.data(), rows_second_a.data(), rows_second_b.data(), true);
                fft.inverse(slopes.data(), rows_slopes.data());
                fft.inverse(second_a.data(), rows_second_a.data());
                fft.inverse(second_b.data(), rows_second_b.data());
                float* dst = fields.data() + (size_t)frame * cells * 3;
                for (size_t i = 0; i < cells; ++i)
                {
                    const double dxx = second_a[i].real();
                    const double dyy = second_a[i].imag();
                    const double dxy = second_b[i].real();
                    const double jacobian = (1.0 + c.choppiness * dxx) * (1.0 + c.choppiness * dyy) - c.choppiness * c.choppiness * dxy * dxy;
                    dst[i * 3 + 0] = (float)slopes[i].real();
                    dst[i * 3 + 1] = (float)slopes[i].imag();
                    dst[i * 3 + 2] = (float)std::max(0.0, 1.0 - jacobian);
                }
            }

            // The foam source's scale: its 99.5th percentile (a sample of the texels) becomes 1.
            double foam_scale = 1.0;
            {
                std::vector<float> sample;
                sample.reserve(fields.size() / 3 / FOAM_SAMPLE_STRIDE + 1);
                for (size_t i = 0; i < fields.size() / 3; i += FOAM_SAMPLE_STRIDE)
                {
                    sample.push_back(fields[i * 3 + 2]);
                }
                const size_t rank = std::min(sample.size() - 1, (size_t)((double)sample.size() * FOAM_PERCENTILE));
                std::nth_element(sample.begin(), sample.begin() + (std::ptrdiff_t)rank, sample.end());
                if (sample[rank] > 1e-6f)
                {
                    foam_scale = sample[rank];
                }
            }
            if (stats)
            {
                stats->foam_scale = foam_scale;
            }

            out.assign(totalHalfCount(), 0);
            MipLevel levels[MIPS];
            for (int frame = 0; frame < FRAMES; ++frame)
            {
                if (stopped())
                {
                    return false;
                }
                MipLevel& base = levels[0];
                base.side = GRID;
                base.sx.resize(cells);
                base.sy.resize(cells);
                base.foam.resize(cells);
                base.square.resize(cells);
                const float* src = fields.data() + (size_t)frame * cells * 3;
                for (size_t i = 0; i < cells; ++i)
                {
                    base.sx[i] = src[i * 3 + 0];
                    base.sy[i] = src[i * 3 + 1];
                    base.foam[i] = std::min(FOAM_MAX, (float)(src[i * 3 + 2] / foam_scale));
                    base.square[i] = base.sx[i] * base.sx[i] + base.sy[i] * base.sy[i];
                }
                writeLevel(base, 0, frame, out.data());
                for (int mip = 1; mip < MIPS; ++mip)
                {
                    downsample(levels[mip - 1], levels[mip]);
                    writeLevel(levels[mip], mip, frame, out.data());
                }
            }
            return true;
        }
        catch (const std::bad_alloc&)
        {
            std::vector<std::uint16_t>().swap(out);
            return false;
        }
    }

    std::uint16_t floatToHalf(float value)
    {
        std::uint32_t x;
        std::memcpy(&x, &value, sizeof(x));
        const std::uint32_t sign = (x >> 16) & 0x8000u;
        const std::int32_t exponent = (std::int32_t)((x >> 23) & 0xFFu);
        std::uint32_t mantissa = x & 0x7FFFFFu;
        if (exponent == 0xFF)
        {
            return mantissa ? (std::uint16_t)0 : (std::uint16_t)(sign | 0x7BFFu);     // NaN: 0; infinity: the largest
        }
        const std::int32_t e = exponent - 127 + 15;
        if (e >= 31)
        {
            return (std::uint16_t)(sign | 0x7BFFu);
        }
        if (e <= 0)
        {
            if (e < -10)
            {
                return (std::uint16_t)sign;
            }
            mantissa |= 0x800000u;
            const std::uint32_t shift = (std::uint32_t)(14 - e);
            std::uint32_t half = mantissa >> shift;
            const std::uint32_t rest = mantissa & ((1u << shift) - 1u);
            const std::uint32_t middle = 1u << (shift - 1);
            if (rest > middle || (rest == middle && (half & 1u)))
            {
                ++half;
            }
            return (std::uint16_t)(sign | half);
        }
        std::uint32_t half = sign | ((std::uint32_t)e << 10) | (mantissa >> 13);
        const std::uint32_t rest = mantissa & 0x1FFFu;
        if (rest > 0x1000u || (rest == 0x1000u && (half & 1u)))
        {
            ++half;
        }
        if ((half & 0x7FFFu) >= 0x7C00u)
        {
            return (std::uint16_t)(sign | 0x7BFFu);
        }
        return (std::uint16_t)half;
    }

    float halfToFloat(std::uint16_t value)
    {
        const std::uint32_t sign = ((std::uint32_t)value & 0x8000u) << 16;
        const std::uint32_t exponent = (value >> 10) & 0x1Fu;
        const std::uint32_t mantissa = value & 0x3FFu;
        std::uint32_t bits;
        if (exponent == 0)
        {
            if (mantissa == 0)
            {
                bits = sign;
            }
            else
            {
                // a subnormal: normalise it
                int shift = 0;
                std::uint32_t m = mantissa;
                while (!(m & 0x400u))
                {
                    m <<= 1;
                    ++shift;
                }
                m &= 0x3FFu;
                bits = sign | ((std::uint32_t)(127 - 15 - shift + 1) << 23) | (m << 13);
            }
        }
        else if (exponent == 31)
        {
            bits = sign | 0x7F800000u | (mantissa << 13);
        }
        else
        {
            bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
        }
        float result;
        std::memcpy(&result, &bits, sizeof(result));
        return result;
    }

    void toTile(double cos_a, double sin_a, double x, double y, double& qx, double& qy)
    {
        qx = cos_a * x + sin_a * y;
        qy = -sin_a * x + cos_a * y;
    }

    void slopeToWorld(double cos_a, double sin_a, double gx, double gy, double& wx, double& wy)
    {
        wx = cos_a * gx - sin_a * gy;
        wy = sin_a * gx + cos_a * gy;
    }

    double wrapTo(double value, double side)
    {
        double r = std::fmod(value, side);
        if (r < 0.0)
        {
            r += side;
        }
        return r >= side ? 0.0 : r;     // -tiny + side can round to side
    }

    double framePosition(double seconds, double period_s, double scale)
    {
        const double period = period_s * std::sqrt(scale);
        const double position = wrapTo(seconds, period) / period * (double)FRAMES;
        return position >= (double)FRAMES ? 0.0 : position;
    }

    double turnTowards(double angle, double target, double max_step)
    {
        double diff = std::fmod(target - angle, 2.0 * PI);
        if (diff > PI)
        {
            diff -= 2.0 * PI;
        }
        else if (diff < -PI)
        {
            diff += 2.0 * PI;
        }
        if (std::fabs(diff) <= max_step)
        {
            return target;
        }
        double next = angle + (diff > 0.0 ? max_step : -max_step);
        if (next > PI)
        {
            next -= 2.0 * PI;
        }
        else if (next < -PI)
        {
            next += 2.0 * PI;
        }
        return next;
    }

    double followStep(double angle, double target, double max_step, double cam_x, double cam_y,
                      double& extra_x, double& extra_y)
    {
        const double turned = turnTowards(angle, target, max_step);
        if (turned == angle)
        {
            return angle;
        }
        double old_x, old_y, new_x, new_y;
        toTile(std::cos(angle), std::sin(angle), cam_x, cam_y, old_x, old_y);
        toTile(std::cos(turned), std::sin(turned), cam_x, cam_y, new_x, new_y);
        extra_x += old_x - new_x;
        extra_y += old_y - new_y;
        return turned;
    }

    void tileShift(double cos_a, double sin_a, double origin_x, double origin_y, double extra_x, double extra_y,
                   double side, double& shift_x, double& shift_y)
    {
        double rx = 0.0;
        double ry = 0.0;
        toTile(cos_a, sin_a, origin_x, origin_y, rx, ry);
        shift_x = wrapTo(rx + extra_x, side);
        shift_y = wrapTo(ry + extra_y, side);
    }
}
