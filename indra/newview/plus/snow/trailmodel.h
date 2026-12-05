/**
 * @file trailmodel.h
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

#ifndef PLUS_SNOW_TRAILMODEL_H
#define PLUS_SNOW_TRAILMODEL_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include "llrhisnow.h"

// No GPU, no viewer state (tools/snowtrail-test builds it on its own). The Vulkan stage (T2) writes the same formulas
// in GLSL; each small function below is the one a GLSL function is copied from (the list is in the hand-over). The
// positions are the world's, in metres: a cell's number is floor(world / cell) (not the agent's), so that a change of
// the region's origin changes nothing.
namespace plus::snow::tm
{
    // ---- 1. the unsigned encoding (S1 section 2; GLSL: encode, decode) ----
    // A height, as an unsigned integer that sorts the way the height does (imageAtomicMin on it is a min of heights).
    constexpr U32 EMPTY = 0xFFFFFFFFu;      // a texel nobody wrote: not what encode gives to a writable value
    constexpr F32 WRITABLE_LIMIT = 1.0e6f;  // |f| below this is written (a NaN or an infinity is not)

    U32 encode(F32 f);
    F32 decode(U32 e);
    bool writable(F32 f);                   // GLSL: abs(f) < 1e6 (isnan, isinf may be optimized away)

    // ---- 2. the value of a texel (S1 section 2) ----
    // w = smoothstep(radius, radius + edge, dist); edge > 0.
    F32 edgeShare(F32 dist, F32 radius, F32 edge);
    // The floor the texel is pulled to: floor + w x (land + H - floor). land is the base surface's height (the land
    // now, the placed prims' floors and roofs later); H is the snow's greatest height (PlusSnowHeight x the cover).
    F32 fEff(F32 floor_z, F32 land, F32 H, F32 w);
    // What is stored: the floor less the fill clock (the snow that has fallen back since the dent was made).
    F32 baseOf(F32 f_eff, F32 fill);
    // What the vertex takes: the dent, risen with the fill, never under the land and never over its own snow (und).
    F32 readTop(F32 und, F32 base, F32 fill, F32 land);
    // A round cross-section (a body's limb): the floor at distance d from the axis (z_axis the axis's height, r its
    // radius); d >= r is no floor (NO_FLOOR).
    constexpr F32 NO_FLOOR = 1.0e30f;
    F32 roundFloor(F32 z_axis, F32 d, F32 r);
    // A round limb whose dent was widened to `radius` (a cell's share) for a node to fall in it: d is the node's
    // distance in the widened dent (d < radius), the depth is the limb's own radius `own` at the same share of the way
    // out. The shrunk distance is judged, not d: where it rounds to `own` the floor is the axis's (no hole).
    F32 limbFloor(F32 z_axis, F32 d, F32 radius, F32 own);

    // ---- 3. when a texel is written (S1 section 2, the three conditions; GLSL: mayWrite) ----
    constexpr F32 BELOW = 0.5f;             // a floor more than this under the land is a floor under the ground: skipped
    constexpr F32 ABOVE = 0.05f;            // a floor more than this over land + H is out of the snow: skipped
    // land is unknown (the map does not reach it, or there is no land there) when it is not over UNKNOWN_BELOW.
    constexpr F32 UNKNOWN_LAND = -1.0e9f;
    constexpr F32 UNKNOWN_BELOW = -1.0e5f;
    bool landKnown(F32 land);
    // (1) the map does not know the land: write (the foot stands on it), unless the avatar is in the air; else (2) not
    // far under the land, (3) not far over the snow.
    bool mayWrite(F32 floor_z, bool land_known, F32 land, F32 H, bool in_air);

    // ---- 4. the layers and the window (S1 section 3) ----
    constexpr S32 BLOCK = 32;               // the window moves in steps of this many cells
    constexpr S32 MARGIN = 2 * BLOCK;       // the window's cells beyond the reach: two steps
    constexpr F32 RANGE = 80.f;             // m: the window reaches this far from the camera in every layer
    constexpr F32 RANGE_MIN = 1.f;          // m: layerSpec takes a range from here to RANGE_MAX (else RANGE)
    constexpr F32 RANGE_MAX = 200.f;
    // The biggest element a write or the sweep takes (a foot, a limb: the radius and the length are the ledger's
    // keepable() ones). The
    // compute shader's one group reaches 16 cells; cutting a longer one into pieces is the caller's (T2), not the
    // sweep's.
    constexpr F32 MAX_RADIUS = 1.f;         // m
    constexpr F32 MAX_LENGTH = 2.f;         // m: of the segment a to b
    constexpr F32 LENGTH_SLACK = 0.001f;    // m: the roundings of a segment at the limit (and of a swept one) do not drop it

    struct LayerSpec
    {
        F32 cell = 0.f;     // m
        S32 n = 0;          // cells (and texels) on a side: a multiple of BLOCK
        S32 reach = 0;      // cells from the camera that must be inside the window
    };
    // Layer 0, 1, 2: the ring's cells 9.375, 18.75 and 37.5 cm. n = the cells of 2 x range plus MARGIN, up to a multiple
    // of BLOCK.
    LayerSpec layerSpec(S32 k, F32 range = RANGE);
    S32 cellIndex(F64 world, F32 cell);     // floor(world / cell)
    S32 texelIndex(S32 i, S32 n);           // i mod n, never negative

    struct Rect                             // texels [x0, x1) x [y0, y1)
    {
        S32 x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    };
    struct ClearPlan
    {
        bool full = false;                  // the whole layer (then rects is empty)
        std::vector<Rect> rects;            // the bands to empty (they may overlap, where a column band meets a row band)
    };

    // The cells [i0, i0 + n) x [j0, j0 + n) a layer holds; a cell's texel is (i mod n, j mod n).
    class Window
    {
    public:
        explicit Window(const LayerSpec& spec) : mSpec(spec) {}
        // Moves the window to cover the camera (world metres) and says which texels to empty. The first call and a
        // jump of n cells or more on an axis empty everything. A camera that is not a number or is out of the world
        // changes nothing.
        ClearPlan update(F64 cam_x, F64 cam_y);
        bool contains(S32 i, S32 j) const;
        const LayerSpec& spec() const { return mSpec; }
        bool placed() const { return mPlaced; }
        S32 originI() const { return mI0; }
        S32 originJ() const { return mJ0; }
        U32 generation() const { return mGeneration; }  // up by one at each move

    private:
        LayerSpec mSpec;
        bool mPlaced = false;
        S32 mI0 = 0;
        S32 mJ0 = 0;
        U32 mGeneration = 0;
    };

    // ---- 5. the replay of a write (what the compute shader does, for the tests) ----
    struct Element
    {
        F32 a[2] = {};
        F32 b[2] = {};
        F32 z_a = 0.f;
        F32 z_b = 0.f;
        F32 radius = 0.f;
        U32 type = 0;       // 0: a flat floor (the foot), 1: a round section (the limb)
    };
    // The world position a texel of a layer stands for: a node of the cell lattice, (i, j) x cell.
    F64 nodeWorld(S32 i, F32 cell);
    // The land's height at a world position (UNKNOWN_LAND where it is not known).
    using LandFn = std::function<F32(F64, F64)>;
    // Where an element's local coordinates start in the world (a region's origin, say).
    struct Frame
    {
        F64 x = 0.0;
        F64 y = 0.0;
    };
    class Layer
    {
    public:
        explicit Layer(const LayerSpec& spec);
        void clear(const ClearPlan& plan);
        // imageAtomicMin of every texel the element reaches in the window (one nearer than a cell's 0.75 share of the
        // radius, a 0.35 share of the cell for the edge): a texel outside the window is not written.
        void stamp(const Element& e, const Window& window, F32 fill, const LandFn& land, F32 H, const Frame& frame = Frame());
        U32 raw(S32 i, S32 j) const;                // the texel of cell (i, j)
        void store(S32 i, S32 j, U32 value);        // imageStore (the clear's way; for the tests)
        bool isEmpty(S32 i, S32 j) const { return raw(i, j) == EMPTY; }
        F32 baseAt(S32 i, S32 j) const;             // decode(raw) (not for an empty texel)
        const LayerSpec& spec() const { return mSpec; }
        size_t writes() const { return mWrites; }   // texels a stamp has written (a count for the tests)

    private:
        size_t at(S32 i, S32 j) const;              // the texel's place in mTexels
        LayerSpec mSpec;
        std::vector<U32> mTexels;
        size_t mWrites = 0;
    };

    // ---- 6. the sweep and the tracking table (S1 section 5) ----
    constexpr F64 SWEEP_MAX_GAP_SECONDS = 0.25;     // a foot last seen longer ago than this is not swept from
    constexpr F64 SWEEP_MAX_MOVE = 0.5;             // m: a foot that moved further is not swept (it was moved)
    constexpr F64 SWEEP_STEP_SHARE = 0.5;           // x radius: the most between two elements' middles
    constexpr S32 SWEEP_MAX_SEGMENTS = 4;
    constexpr F64 LOST_SECONDS = 1.0;               // a foot not seen this long leaves the table
    constexpr F64 SAME_MOVE = 0.005;                // m: a foot that moved less (and rose less than SAME_RISE) is not written
    constexpr F64 SAME_RISE = 0.002;                // m
    constexpr size_t MAX_ELEMENTS = 512;

    struct Foot
    {
        uint64_t id = 0;        // the avatar (the first 64 bits of its UUID)
        U32 number = 0;         // 0, 1: the foot
        F32 a[2] = {};
        F32 b[2] = {};
        F32 z = 0.f;
        F32 radius = 0.f;
    };
    class Sweeper
    {
    public:
        // The elements to write this frame for the feet that are to be written now (the ones in the air are not
        // given). Call it every frame, with none too: a foot that was not given the frame before is not swept from.
        // A now, cam_x or cam_y that is not a number is no frame: nothing is planned and the table is not touched.
        // At most max_elements: the feet are taken nearest the camera first, each whole if it still fits (else it is
        // dropped and the next, smaller, one may still fit); a dropped foot is
        // written again from its place the next time. cam_x, cam_y, and the feet, are in the same coordinates.
        void plan(const Foot* feet, size_t count, F64 now, F64 cam_x, F64 cam_y, std::vector<Element>& out,
                  size_t max_elements = MAX_ELEMENTS, S32 max_segments = SWEEP_MAX_SEGMENTS);
        // Every foot is written once more at its next time (a window that was moved, a layer that was emptied): call it
        // with the windows' generations' sum; a number it has seen does nothing.
        void forceRewrite(U32 generation);
        size_t tracked() const { return mTable.size(); }

    private:
        struct Key
        {
            uint64_t id;
            U32 number;
            bool operator==(const Key& o) const { return id == o.id && number == o.number; }
        };
        struct KeyHash
        {
            size_t operator()(const Key& k) const { return (size_t)(k.id * 0x9E3779B97F4A7C15ull ^ k.number); }
        };
        struct Entry
        {
            Foot written;           // the pose last written (the sweep's start, the 'same' comparison's)
            bool has_written = false;
            F64 seen_at = 0.0;
            uint64_t seen_frame = 0;
            bool force = false;
        };
        struct Group
        {
            Entry* entry;
            Foot foot;
            size_t first;           // in mScratch
            S32 count;              // elements (0: nothing to write)
            F64 distance;
            bool kept;
        };

        std::unordered_map<Key, Entry, KeyHash> mTable;
        std::vector<Element> mScratch;
        std::vector<Group> mGroups;
        std::vector<size_t> mOrder;
        uint64_t mFrame = 0;
        U32 mGeneration = 0;
        bool mHasGeneration = false;
    };
}

#endif // PLUS_SNOW_TRAILMODEL_H
