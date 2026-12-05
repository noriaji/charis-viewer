/**
 * @file snowtrail.h
 * @brief Snow: the footprints that stay (research/424, stage 1): a ledger of
 *        the avatars' dents, kept where they were made.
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

#ifndef PLUS_SNOW_SNOWTRAIL_H
#define PLUS_SNOW_SNOWTRAIL_H

#include "llrhisnow.h"
#include "lluuid.h"

// Main thread. No viewer state: what it needs (the avatars' dents, the land under them, the clock, the snow) comes
// in by arguments, so that its decisions can be checked on their own (tools/snowtrail-test).
namespace plus::snow
{
    // Where a foot's print is made (research/424 section 1b-1). A foot is told by its avatar and its number (left,
    // right), not by its place among the nearest. A foot that stays (the middle of its sole moves less than the
    // planting speed for PLANT_SECONDS) is planted; while it is, the deepest of its dents is kept as its print, and the
    // land under it is taken. The print goes into the ledger when the foot leaves: it moves faster than the release
    // speed, or its sole rises RELEASE_LIFT over the deepest, or its dent has not been there (the avatar is out of
    // view, no longer among the nearest, sits down) for LOST_SECONDS, or its place is taken by another foot. A foot
    // that slides RESTEP_DIST while still slow leaves its print and plants again (one that speeds up leaves). So a print is the foot's last, deepest one, however
    // long it stood (the snow that fell meanwhile has not filled it: the foot held it open). A print that lies within
    // MERGE_DIST (ends and radius) of one of the last MERGE_LOOK is the same print: the deeper stays. Made only if the sole is lower than
    // the snow's top could be (the highest land under the print plus PlusSnowHeight x the cover, less MIN_DEPTH): none
    // for a foot in the air, nor a pelvis on a chair.
    struct TrailTuning
    {
        static constexpr F32 PLANT_SPEED = 0.35f;       // m/s (LLRHI_SNOW_TRAIL_PLANT overrides, 0.05 to 5)
        static constexpr F32 RELEASE_SPEED = 0.8f;      // m/s (LLRHI_SNOW_TRAIL_RELEASE overrides, 0.05 to 5)
        static constexpr F64 PLANT_SECONDS = 0.05;      // s: still this long, whatever the frame rate
        static constexpr F32 RESTEP_DIST = 0.1f;        // m: a planted foot that has moved this far leaves its print and plants again
        static constexpr F32 RELEASE_LIFT = 0.04f;      // m: a planted foot whose sole rises this far over its deepest has left
        static constexpr F32 MERGE_DIST = 0.03f;        // m: prints this near (both ends) are one
        static constexpr U32 MERGE_LOOK = 32;           // how many of the latest prints a new one is compared with
        static constexpr F64 SWEEP_FILL = 0.01;         // m: the ledger is looked over for filled prints each time the fill gains this
        static constexpr F32 SAME_FOOT = 0.1f;          // m: a foot back after a gap, this near where it was, is the same one
        static constexpr F64 LOST_SECONDS = 1.0;        // s: a foot not seen this long is gone
        static constexpr F32 MIN_DEPTH = 0.02f;         // m
        static constexpr F32 JUMP = 0.5f;               // m: a foot further off than this since it was last seen is a new one
        static constexpr F64 FRAME_MAX = 0.25;          // s: no speed over a longer frame, and no more fill than this long's
        static constexpr F32 REACH = 18.f;              // m: the prints handed to the rings, from the camera
        static constexpr F32 REGATHER = 2.f;            // m: the camera moves this much before they are chosen again
        static constexpr F32 SECONDS_STRONG = 60.f;     // s: the snow of this strength fills a print to the top in (3)
        static constexpr F32 SECONDS_NORMAL = 120.f;    // (2)
        static constexpr F32 SECONDS_LIGHT = 240.f;     // (1)
        // The top the swell can make (SHAPE_SWING 0.3 in SHAPE_GLSL (llvksnowglsl.cpp): at most 1.15 of the height) and a margin: a print
        // whose floor is past it is under the snow wherever it lies and is dropped.
        static constexpr F32 SWELL_MOST = 1.15f;
        static constexpr F32 DROP_MARGIN = 0.02f;       // m
        static constexpr F64 LOG_SECONDS = 10.0;        // s: the numbers for tuning, logged this often
    };

    class Trail
    {
    public:
        static constexpr U32 CAPACITY = 512;
        // The place of a foot: Dents::owners() values are below this.
        static constexpr U32 FEET = LLRHI::SNOW_DENTS;

        // The land's height (agent z) at an agent position.
        typedef F32 (*LandFn)(F32 x, F32 y);

        // The speeds that plant and release a foot (m/s), from the environment (0: as TrailTuning); the release speed is
        // at least the planting speed (else a foot would be planted and released by turns).
        void setSpeeds(F32 plant, F32 release);
        F32 plantSpeed() const { return mPlantSpeed; }
        F32 releaseSpeed() const { return mReleaseSpeed; }

        // Once a frame, before feed: the fill (research/424 section 4.2): the snow's top rising, and the falling
        // snow's own filling (snow_level 0 to 3); a frame longer than FRAME_MAX counts as FRAME_MAX long. Drops the prints
        // the fill has taken under the snow (looking over the ledger each time the fill gains SWEEP_FILL). Logs the
        // counts every LOG_SECONDS when there are any.
        void tick(F64 now, F32 height, F32 cover, S32 snow_level);

        // A frame the world stands still (plus::freeze): neither tick nor feed runs; the clocks are put forward, so
        // that the frame after is not a gap (no fill, no new feet).
        void hold(F64 now);

        // Once a frame: this frame's dents (agent coordinates; owners[i] the foot of dents[i]: below FEET; chosen[o / 2]
        // the avatar of foot o). frame: agent -> global x, y.
        void feed(const LLRHI::SnowDent* dents, const U8* owners, U32 count, const LLUUID* chosen, F64 now, const F64 frame[2],
                  F32 height, F32 cover, LandFn land);

        // The prints within REACH of the camera (agent x, y) to hand to the ring pass: at most SNOW_TRAIL_MAX, the
        // nearest, agent coordinates, floors less the fill. Chosen again only when the ledger or the camera's place
        // or the frame has changed (a count of how many returned is the result; out holds them).
        U32 gather(F32 camera_x, F32 camera_y, const F64 frame[2], LLRHI::SnowDent* out);

        F32 fill() const { return (F32)mFill; }
        U32 size() const { return mCount; }
        // Nothing is held: no print, no fill, no foot (its print not yet made).
        bool empty() const;
        // Forgets everything (the snow is gone, the setting is off).
        void clear();

    private:
        struct Stamp
        {
            F64 a[2] = {};          // global x, y of the segment's one end
            F32 b[2] = {};          // the other end less a
            F32 base = 0.f;         // the floor (agent z) less the fill when it was made
            F32 radius = 0.f;
            F32 land_z = 0.f;       // the land under it (agent z)
        };
        struct Candidate            // the foot's print while it is planted
        {
            F64 a[2] = {};
            F32 b[2] = {};
            F32 floor_z = 0.f;
            F32 radius = 0.f;
        };
        struct Foot
        {
            LLUUID id;
            U8 number = 0;          // which of the avatar's dents (left, right)
            F64 at = 0.0;           // when it was last seen
            F64 x = 0.0;            // global x, y of the segment's middle, agent z of the floor, when last seen
            F64 y = 0.0;
            F32 z = 0.f;
            F64 still_since = -1.0; // since when it has moved less than the planting speed (-1: it has not)
            bool planted = false;
            F64 plant_x = 0.0;      // where it was planted (or last planted again)
            F64 plant_y = 0.0;
            F32 land_z = 0.f;       // the highest land under its print, taken when it was planted (agent z)
            bool has_print = false; // print holds its print
            Candidate print;
            F32 deepest = 0.f;      // the lowest sole it has had while planted (agent z)
            bool seen = false;      // in this frame's dents
            bool due = false;          // a dent of it comes in this frame (not to be evicted for a new foot)
        };
        struct Context              // what the frame's feet need
        {
            F64 frame[2] = {};
            F32 top = 0.f;          // m: PlusSnowHeight x the cover
            LandFn land = nullptr;
        };

        Foot& footFor(const LLUUID& id, U8 number, const Context& context, bool& created);
        void plant(Foot& foot, const Candidate& candidate, F64 x, F64 y, const Context& context);
        void flush(Foot& foot, const Context& context);
        void add(const Stamp& stamp);
        void push(const Stamp& stamp);
        void sweep(F64 most);

        Stamp mStamps[CAPACITY];
        U32 mHead = 0;              // the oldest
        U32 mCount = 0;
        U32 mVersion = 0;
        F64 mFill = 0.0;            // m
        F32 mTop = 0.f;             // PlusSnowHeight x the cover at the last tick
        F64 mTickAt = -1.0;
        bool mTicked = false;
        bool mFullLogged = false;   // the ledger has been full (said once)
        F32 mPlantSpeed = TrailTuning::PLANT_SPEED;
        F32 mReleaseSpeed = TrailTuning::RELEASE_SPEED;
        Foot mFeet[FEET];
        // The numbers of the last LOG_SECONDS (logged by tick).
        F64 mLogAt = -1.0;
        U32 mMade = 0;              // prints made
        U32 mDropped = 0;           // prints dropped (filled)
        U32 mRefused = 0;           // prints not made (no snow, the foot above it)
        U32 mOverwritten = 0;       // prints dropped to make room
        U32 mMerged = 0;            // prints that were one already in the ledger
        F64 mSweptFill = 0.0;       // the fill and the highest top at the last sweep
        F64 mSweptMost = 0.0;
        // gather()'s
        LLRHI::SnowDent mOut[LLRHI::SNOW_TRAIL_MAX];
        U32 mOutCount = 0;
        U32 mOutVersion = 0;
        F32 mOutCamera[2] = {};
        F64 mOutFrame[2] = {};
        bool mOutValid = false;
    };
}

#endif // PLUS_SNOW_SNOWTRAIL_H
