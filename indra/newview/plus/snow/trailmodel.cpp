/**
 * @file trailmodel.cpp
 * @brief Snow: the footprint texture's reference model on the CPU (research/424, redo-2 and S1): the unsigned
 *        encoding of a height, the formulas of a texel's value, the circular window and its band clears, the CPU
 *        replay of a write, and the sweep and tracking table of the feet.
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

#include "trailmodel.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
    constexpr F64 WORLD_LIMIT = 1.0e6;      // m: a camera further than this from the origin is not a place
    constexpr F64 CELL_LIMIT = 1.0e9;       // the cell numbers stay inside S32

    S32 floorDiv(S32 v, S32 d)
    {
        const S32 q = v / d;
        return (v % d != 0 && ((v < 0) != (d < 0))) ? q - 1 : q;
    }

    S32 snapBlock(S32 v)
    {
        return floorDiv(v, plus::snow::tm::BLOCK) * plus::snow::tm::BLOCK;
    }

    // The cells [lo, hi) of one axis as bands of texels (two when they run over the texture's end).
    void appendBand(plus::snow::tm::ClearPlan& plan, S32 lo, S32 hi, S32 n, bool columns)
    {
        using namespace plus::snow::tm;
        const S32 first = texelIndex(lo, n);
        const S32 length = hi - lo;
        auto add = [&](S32 from, S32 to)
        {
            Rect r;
            if (columns)
            {
                r.x0 = from;
                r.x1 = to;
                r.y0 = 0;
                r.y1 = n;
            }
            else
            {
                r.x0 = 0;
                r.x1 = n;
                r.y0 = from;
                r.y1 = to;
            }
            plan.rects.push_back(r);
        };
        if (first + length <= n)
        {
            add(first, first + length);
        }
        else
        {
            add(first, n);
            add(0, first + length - n);
        }
    }

    bool finiteFoot(const plus::snow::tm::Foot& f)
    {
        return std::isfinite(f.a[0]) && std::isfinite(f.a[1]) && std::isfinite(f.b[0]) && std::isfinite(f.b[1]) &&
               std::isfinite(f.z) && std::isfinite(f.radius) && f.radius > 0.f && f.radius <= plus::snow::tm::MAX_RADIUS &&
               std::hypot((F64)f.b[0] - f.a[0], (F64)f.b[1] - f.a[1]) <= plus::snow::tm::MAX_LENGTH + plus::snow::tm::LENGTH_SLACK;
    }

    F64 middle(const plus::snow::tm::Foot& f, S32 axis)
    {
        return 0.5 * ((F64)f.a[axis] + (F64)f.b[axis]);
    }

    F32 mix(F32 from, F32 to, F32 t)
    {
        return from * (1.f - t) + to * t;       // (t = 1 gives 'to' exactly)
    }
}

namespace plus::snow::tm
{
    // ---- 1. the unsigned encoding ----
    U32 encode(F32 f)
    {
        U32 u;
        std::memcpy(&u, &f, sizeof(u));
        return (u & 0x80000000u) != 0u ? ~u : (u | 0x80000000u);
    }

    F32 decode(U32 e)
    {
        const U32 u = (e & 0x80000000u) != 0u ? (e & 0x7fffffffu) : ~e;
        F32 f;
        std::memcpy(&f, &u, sizeof(f));
        return f;
    }

    bool writable(F32 f)
    {
        return std::fabs(f) < WRITABLE_LIMIT;       // (a NaN is not less than anything)
    }

    // ---- 2. the value of a texel ----
    F32 edgeShare(F32 dist, F32 radius, F32 edge)
    {
        const F32 t = std::min(std::max((dist - radius) / edge, 0.f), 1.f);
        return t * t * (3.f - 2.f * t);
    }

    F32 fEff(F32 floor_z, F32 land, F32 H, F32 w)
    {
        return floor_z + w * (land + H - floor_z);
    }

    F32 baseOf(F32 f_eff, F32 fill)
    {
        return f_eff - fill;
    }

    F32 readTop(F32 und, F32 base, F32 fill, F32 land)
    {
        return std::min(und, std::max(base + fill, land));
    }

    F32 roundFloor(F32 z_axis, F32 d, F32 r)
    {
        return d < r ? z_axis - std::sqrt(r * r - d * d) : NO_FLOOR;
    }

    F32 limbFloor(F32 z_axis, F32 d, F32 radius, F32 own)
    {
        const F32 shrunk = d * (own / radius);
        return shrunk < own ? roundFloor(z_axis, shrunk, own) : z_axis;
    }

    // ---- 3. when a texel is written ----
    bool landKnown(F32 land)
    {
        return land > UNKNOWN_BELOW;        // (a NaN is not known)
    }

    bool mayWrite(F32 floor_z, bool land_known, F32 land, F32 H, bool in_air)
    {
        if (in_air)
        {
            return false;
        }
        if (!land_known)
        {
            return true;
        }
        return !(floor_z < land - BELOW) && !(floor_z > land + H + ABOVE);
    }

    // ---- 4. the layers and the window ----
    LayerSpec layerSpec(S32 k, F32 range)
    {
        k = std::min(std::max(k, 0), (S32)LLRHI::SNOW_RINGS - 1);
        range = (range >= RANGE_MIN && range <= RANGE_MAX) ? range : RANGE;        // (a NaN, 0, negative or huge: the default)
        LayerSpec spec;
        spec.cell = LLRHI::SNOW_TEXEL * (F32)(1 << k);
        spec.reach = (S32)std::ceil((F64)range / (F64)spec.cell);
        const S32 cells = (S32)std::ceil(2.0 * (F64)range / (F64)spec.cell) + MARGIN;
        spec.n = (cells + BLOCK - 1) / BLOCK * BLOCK;
        return spec;
    }

    S32 cellIndex(F64 world, F32 cell)
    {
        F64 c = std::floor(world / (F64)cell);
        c = (c > -CELL_LIMIT) ? c : -CELL_LIMIT;        // (a NaN is not over it: the limit's negative, not a place)
        c = (c < CELL_LIMIT) ? c : CELL_LIMIT;
        return (S32)c;
    }

    S32 texelIndex(S32 i, S32 n)
    {
        const S32 m = i % n;
        return m < 0 ? m + n : m;
    }

    bool Window::contains(S32 i, S32 j) const
    {
        return mPlaced && i >= mI0 && i < mI0 + mSpec.n && j >= mJ0 && j < mJ0 + mSpec.n;
    }

    ClearPlan Window::update(F64 cam_x, F64 cam_y)
    {
        ClearPlan plan;
        if (!(std::fabs(cam_x) < WORLD_LIMIT) || !(std::fabs(cam_y) < WORLD_LIMIT) || mSpec.n <= 0)
        {
            return plan;
        }
        const S32 n = mSpec.n;
        const S32 ci = cellIndex(cam_x, mSpec.cell);
        const S32 cj = cellIndex(cam_y, mSpec.cell);
        if (!mPlaced)
        {
            mPlaced = true;
            mI0 = snapBlock(ci - n / 2);
            mJ0 = snapBlock(cj - n / 2);
            ++mGeneration;
            plan.full = true;
            return plan;
        }
        // The camera's reach must stay inside; if it does not, the window is centred on the camera again.
        const bool out_i = ci - mSpec.reach < mI0 || ci + mSpec.reach >= mI0 + n;
        const bool out_j = cj - mSpec.reach < mJ0 || cj + mSpec.reach >= mJ0 + n;
        const S32 new_i = out_i ? snapBlock(ci - n / 2) : mI0;
        const S32 new_j = out_j ? snapBlock(cj - n / 2) : mJ0;
        if (new_i == mI0 && new_j == mJ0)
        {
            return plan;
        }
        const S32 di = new_i - mI0;
        const S32 dj = new_j - mJ0;
        if (std::abs(di) >= n || std::abs(dj) >= n)
        {
            plan.full = true;
        }
        else
        {
            if (di > 0)
            {
                appendBand(plan, mI0 + n, new_i + n, n, true);
            }
            else if (di < 0)
            {
                appendBand(plan, new_i, mI0, n, true);
            }
            if (dj > 0)
            {
                appendBand(plan, mJ0 + n, new_j + n, n, false);
            }
            else if (dj < 0)
            {
                appendBand(plan, new_j, mJ0, n, false);
            }
        }
        mI0 = new_i;
        mJ0 = new_j;
        ++mGeneration;
        return plan;
    }

    // ---- 5. the replay of a write ----
    F64 nodeWorld(S32 i, F32 cell)
    {
        return (F64)i * (F64)cell;
    }

    Layer::Layer(const LayerSpec& spec) : mSpec(spec), mTexels((size_t)std::max(spec.n, 0) * (size_t)std::max(spec.n, 0), EMPTY)
    {
    }

    void Layer::clear(const ClearPlan& plan)
    {
        const S32 n = mSpec.n;
        if (plan.full)
        {
            std::fill(mTexels.begin(), mTexels.end(), EMPTY);
            return;
        }
        for (const Rect& r : plan.rects)
        {
            for (S32 y = std::max(r.y0, 0); y < std::min(r.y1, n); ++y)
            {
                for (S32 x = std::max(r.x0, 0); x < std::min(r.x1, n); ++x)
                {
                    mTexels[(size_t)y * (size_t)n + (size_t)x] = EMPTY;
                }
            }
        }
    }

    size_t Layer::at(S32 i, S32 j) const
    {
        return (size_t)texelIndex(j, mSpec.n) * (size_t)mSpec.n + (size_t)texelIndex(i, mSpec.n);
    }

    U32 Layer::raw(S32 i, S32 j) const
    {
        return mTexels[at(i, j)];
    }

    void Layer::store(S32 i, S32 j, U32 value)
    {
        mTexels[at(i, j)] = value;
    }

    F32 Layer::baseAt(S32 i, S32 j) const
    {
        return decode(raw(i, j));
    }

    void Layer::stamp(const Element& e, const Window& window, F32 fill, const LandFn& land, F32 H, const Frame& frame)
    {
        const bool finite = std::isfinite(e.a[0]) && std::isfinite(e.a[1]) && std::isfinite(e.b[0]) &&
                            std::isfinite(e.b[1]) && std::isfinite(e.z_a) && std::isfinite(e.z_b) &&
                            std::isfinite(e.radius) && std::isfinite(fill) && std::isfinite(H) &&
                            std::isfinite(frame.x) && std::isfinite(frame.y);
        if (!window.placed() || window.spec().n != mSpec.n || window.spec().cell != mSpec.cell || !finite || !(e.radius > 0.f) ||
            e.radius > MAX_RADIUS || std::hypot((F64)e.b[0] - e.a[0], (F64)e.b[1] - e.a[1]) > MAX_LENGTH + LENGTH_SLACK)
        {
            return;
        }
        const S32 n = mSpec.n;
        const F32 cell = mSpec.cell;
        // A dent smaller than a cell is widened so that a node falls in it; its depth stays its own (a round section is
        // as deep as its own radius, not the widened one).
        const F32 radius = std::max(e.radius, LLRHI::SNOW_DENT_CELL_SHARE * cell);
        const F32 edge = LLRHI::SNOW_DENT_EDGE_CELL_SHARE * cell;
        const F64 reach = (F64)radius + (F64)edge;
        // The cells the element's box reaches, inside the window.
        const S32 i_lo = std::max(cellIndex(frame.x + (F64)std::min(e.a[0], e.b[0]) - reach, cell), window.originI());
        const S32 i_hi = std::min(cellIndex(frame.x + (F64)std::max(e.a[0], e.b[0]) + reach, cell), window.originI() + n - 1);
        const S32 j_lo = std::max(cellIndex(frame.y + (F64)std::min(e.a[1], e.b[1]) - reach, cell), window.originJ());
        const S32 j_hi = std::min(cellIndex(frame.y + (F64)std::max(e.a[1], e.b[1]) + reach, cell), window.originJ() + n - 1);
        const F32 ab[2] = { e.b[0] - e.a[0], e.b[1] - e.a[1] };
        const F32 length2 = ab[0] * ab[0] + ab[1] * ab[1];
        for (S32 j = j_lo; j <= j_hi; ++j)
        {
            for (S32 i = i_lo; i <= i_hi; ++i)
            {
                const F64 world_x = nodeWorld(i, cell);
                const F64 world_y = nodeWorld(j, cell);
                const F32 px = (F32)(world_x - frame.x);
                const F32 py = (F32)(world_y - frame.y);
                // the nearest point of the segment
                const F32 t = length2 > 0.f
                                  ? std::min(std::max(((px - e.a[0]) * ab[0] + (py - e.a[1]) * ab[1]) / length2, 0.f), 1.f)
                                  : 0.f;
                const F32 dx = px - (e.a[0] + t * ab[0]);
                const F32 dy = py - (e.a[1] + t * ab[1]);
                const F32 d = std::sqrt(dx * dx + dy * dy);
                if (!(d < radius + edge))
                {
                    continue;
                }
                const F32 z_axis = mix(e.z_a, e.z_b, t);
                const F32 floor_z = (e.type == 1 && d < radius) ? limbFloor(z_axis, d, radius, e.radius) : z_axis;
                const F32 land_z = land(world_x, world_y);
                const bool known = landKnown(land_z);
                if (!mayWrite(floor_z, known, land_z, H, false))
                {
                    continue;
                }
                const F32 w = edgeShare(d, radius, edge);
                const F32 base = baseOf(fEff(floor_z, known ? land_z : floor_z, H, w), fill);
                if (!writable(base))
                {
                    continue;
                }
                U32& texel = mTexels[at(i, j)];
                texel = std::min(texel, encode(base));       // imageAtomicMin
                ++mWrites;
            }
        }
    }

    // ---- 6. the sweep and the tracking table ----
    void Sweeper::forceRewrite(U32 generation)
    {
        if (mHasGeneration && generation == mGeneration)
        {
            return;
        }
        mHasGeneration = true;
        mGeneration = generation;
        for (auto& pair : mTable)
        {
            pair.second.force = true;
        }
    }

    void Sweeper::plan(const Foot* feet, size_t count, F64 now, F64 cam_x, F64 cam_y, std::vector<Element>& out,
                       size_t max_elements, S32 max_segments)
    {
        out.clear();
        if (!std::isfinite(now) || !std::isfinite(cam_x) || !std::isfinite(cam_y))
        {
            return;     // (not a frame: the table is left as it was)
        }
        mScratch.clear();
        mGroups.clear();
        ++mFrame;
        max_segments = std::max(max_segments, 1);
        size_t total = 0;
        for (size_t index = 0; index < count; ++index)
        {
            const Foot& foot = feet[index];
            if (!finiteFoot(foot))
            {
                continue;
            }
            Entry& entry = mTable[Key{ foot.id, foot.number }];
            Group group{ &entry, foot, mScratch.size(), 1, std::hypot(middle(foot, 0) - cam_x, middle(foot, 1) - cam_y), true };
            bool swept = false;
            if (entry.has_written && !entry.force)
            {
                const Foot& before = entry.written;
                const F64 moved = std::hypot(middle(foot, 0) - middle(before, 0), middle(foot, 1) - middle(before, 1));
                // (the ends, not the middle: a foot that turns where it stands moves its ends and not its middle, and
                // the middle's move is never more than the ends')
                const F64 ends = std::max(std::hypot((F64)foot.a[0] - before.a[0], (F64)foot.a[1] - before.a[1]),
                                          std::hypot((F64)foot.b[0] - before.b[0], (F64)foot.b[1] - before.b[1]));
                const bool same = ends < SAME_MOVE && std::fabs((F64)foot.z - (F64)before.z) < SAME_RISE &&
                                  std::fabs((F64)foot.radius - (F64)before.radius) < SAME_RISE;
                const F64 gap = now - entry.seen_at;
                const bool followed = entry.seen_frame + 1 == mFrame && gap >= 0.0 && !(gap > SWEEP_MAX_GAP_SECONDS) &&
                                      !(moved > SWEEP_MAX_MOVE);
                if (same)
                {
                    group.count = 0;
                }
                else if (followed)
                {
                    // A move of up to a quarter of the radius is one element; a longer one is cut so that the
                    // middles are at most half a radius apart (ceil(moved / (half a radius)) is 1 up to half a radius).
                    swept = true;
                    group.count = (S32)std::min((F64)max_segments, std::max(1.0, std::ceil(moved / (SWEEP_STEP_SHARE * (F64)foot.radius))));
                    for (S32 k = 1; k <= group.count; ++k)
                    {
                        const F32 t = (F32)k / (F32)group.count;
                        Element element;
                        element.a[0] = mix(before.a[0], foot.a[0], t);
                        element.a[1] = mix(before.a[1], foot.a[1], t);
                        element.b[0] = mix(before.b[0], foot.b[0], t);
                        element.b[1] = mix(before.b[1], foot.b[1], t);
                        element.z_a = element.z_b = mix(before.z, foot.z, t);
                        element.radius = mix(before.radius, foot.radius, t);
                        mScratch.push_back(element);
                    }
                }
            }
            if (group.count == 1 && !swept)     // the foot alone: no sweep
            {
                Element element;
                element.a[0] = foot.a[0];
                element.a[1] = foot.a[1];
                element.b[0] = foot.b[0];
                element.b[1] = foot.b[1];
                element.z_a = element.z_b = foot.z;
                element.radius = foot.radius;
                mScratch.push_back(element);
            }
            entry.seen_at = now;
            entry.seen_frame = mFrame;
            total += (size_t)group.count;
            mGroups.push_back(group);
        }
        if (total > max_elements)
        {
            // Over the limit: the feet nearest the camera, whole.
            mOrder.resize(mGroups.size());
            for (size_t k = 0; k < mOrder.size(); ++k)
            {
                mOrder[k] = k;
            }
            std::sort(mOrder.begin(), mOrder.end(), [this](size_t x, size_t y)
                      { return mGroups[x].distance != mGroups[y].distance ? mGroups[x].distance < mGroups[y].distance : x < y; });
            size_t used = 0;
            for (size_t k : mOrder)
            {
                Group& group = mGroups[k];
                group.kept = used + (size_t)group.count <= max_elements;
                used += group.kept ? (size_t)group.count : 0;
            }
        }
        for (Group& group : mGroups)
        {
            if (!group.kept)
            {
                group.entry->has_written = false;       // (written again from where it is, not swept)
                continue;
            }
            if (group.count > 0)
            {
                out.insert(out.end(), mScratch.begin() + (std::ptrdiff_t)group.first,
                           mScratch.begin() + (std::ptrdiff_t)group.first + group.count);
                group.entry->written = group.foot;
                group.entry->has_written = true;
                group.entry->force = false;
            }
        }
        for (auto it = mTable.begin(); it != mTable.end();)
        {
            if (now - it->second.seen_at > LOST_SECONDS)
            {
                it = mTable.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
}
