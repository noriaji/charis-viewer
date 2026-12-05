/**
 * @file snowtrail.cpp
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

#include "llviewerprecompiledheaders.h"

#include "snowtrail.h"

#include <algorithm>
#include <cmath>

namespace
{
    // What a dent of the avatars' may be to be kept (a foot, a leg, a pelvis: never longer than 2 m, never wider than 1 m).
    bool keepable(const LLRHI::SnowDent& d)
    {
        const F32 along = std::hypot(d.b[0] - d.a[0], d.b[1] - d.a[1]);
        return LLRHI::snowDentFinite(d) && d.radius > 0.f && d.radius <= 1.f && along <= 2.f && std::fabs(d.floor_z) <= 10000.f;
    }

    // The snow's top as the ledger takes it: PlusSnowHeight x the cover (a value that is not a number is none).
    F32 topOf(F32 height, F32 cover)
    {
        return (height > 0.f && cover > 0.f) ? llmin(height, 1.f) * llmin(cover, 1.f) : 0.f;
    }
}

namespace plus::snow
{
    using T = TrailTuning;

    void Trail::setSpeeds(F32 plant, F32 release)
    {
        mPlantSpeed = (plant > 0.f) ? llclamp(plant, 0.05f, 5.f) : T::PLANT_SPEED;
        mReleaseSpeed = llmax((release > 0.f) ? llclamp(release, 0.05f, 5.f) : T::RELEASE_SPEED, mPlantSpeed);
    }

    void Trail::tick(F64 now, F32 height, F32 cover, S32 snow_level)
    {
        const F32 top = topOf(height, cover);
        F64 dt = 0.0;
        if (mTicked)
        {
            dt = llclamp(now - mTickAt, 0.0, T::FRAME_MAX);
        }
        else
        {
            mTicked = true;
            mTop = top;     // no rise at the start: what lies now is not new snow
        }
        mTickAt = now;
        // The snow's top rising fills the prints by as much (a print's floor is absolute: without it, new snow would
        // leave the print the deeper); the falling snow fills them besides, a print to the top in 60 to 240 s.
        F64 add = llmax(top - mTop, 0.f);
        mTop = top;
        if (snow_level > 0 && top > 0.f)
        {
            const F32 seconds = snow_level >= 3 ? T::SECONDS_STRONG : (snow_level == 2 ? T::SECONDS_NORMAL : T::SECONDS_LIGHT);
            add += (F64)llmin(height, 1.f) / (F64)seconds * dt;
        }
        mFill += add;
        // A print is gone when its floor is past the highest the snow's top can be over its land. Each time the fill
        // has gained SWEEP_FILL (or the height has changed) the whole ledger is looked over: prints made over land of
        // different heights fill at different times.
        const F64 most = (F64)T::SWELL_MOST * (F64)llmin(height, 1.f) + (F64)T::DROP_MARGIN;
        if (mCount > 0 && (mFill - mSweptFill >= T::SWEEP_FILL || most != mSweptMost))
        {
            sweep(most);
            mSweptFill = mFill;
            mSweptMost = most;
        }
        if (mLogAt < 0.0)
        {
            mLogAt = now;
        }
        else if (now - mLogAt >= T::LOG_SECONDS)
        {
            if (mMade > 0 || mDropped > 0 || mRefused > 0 || mOverwritten > 0 || mMerged > 0)
            {
                LL_INFOS("Snow") << "Snow: footprints: " << mCount << " held, in the last " << (S32)(now - mLogAt) << " s made " << mMade
                                 << ", dropped " << mDropped << ", not made " << mRefused << ", merged " << mMerged << ", overwritten "
                                 << mOverwritten << "; fill " << mFill << " m" << LL_ENDL;
            }
            mMade = mDropped = mRefused = mOverwritten = mMerged = 0;
            mLogAt = now;
        }
    }

    void Trail::sweep(F64 most)
    {
        U32 kept = 0;
        for (U32 k = 0; k < mCount; ++k)
        {
            const Stamp& stamp = mStamps[(mHead + k) % CAPACITY];
            if ((F64)stamp.base + mFill >= (F64)stamp.land_z + most)
            {
                ++mDropped;
                continue;
            }
            if (kept != k)
            {
                mStamps[(mHead + kept) % CAPACITY] = stamp;
            }
            ++kept;
        }
        if (kept != mCount)
        {
            mCount = kept;
            ++mVersion;
        }
    }

    void Trail::hold(F64 now)
    {
        mTickAt = now;
        for (Foot& foot : mFeet)
        {
            if (foot.id.notNull())
            {
                foot.at = now;
                if (foot.still_since >= 0.0)
                {
                    foot.still_since = now;
                }
            }
        }
    }

    Trail::Foot& Trail::footFor(const LLUUID& id, U8 number, const Context& context, bool& created)
    {
        Foot* free_foot = nullptr;
        Foot* oldest = nullptr;
        for (Foot& foot : mFeet)
        {
            if (foot.id == id && foot.number == number)
            {
                created = false;
                return foot;
            }
            if (foot.id.isNull())
            {
                free_foot = free_foot ? free_foot : &foot;
            }
            else if (!foot.due && (!oldest || foot.at < oldest->at))
            {
                oldest = &foot;
            }
        }
        created = true;
        if (!free_foot && !oldest)
        {
            oldest = &mFeet[0];     // (cannot be: 32 dents come at most, and the one asking has none yet)
        }
        if (!free_foot)
        {
            flush(*oldest, context);        // (every place is taken: the foot unseen the longest goes)
            free_foot = oldest;
        }
        *free_foot = Foot();
        free_foot->id = id;
        free_foot->number = number;
        free_foot->due = true;
        return *free_foot;
    }

    void Trail::plant(Foot& foot, const Candidate& candidate, F64 x, F64 y, const Context& context)
    {
        foot.planted = true;
        foot.plant_x = x;
        foot.plant_y = y;
        foot.has_print = true;
        foot.print = candidate;
        foot.deepest = candidate.floor_z;
        // The highest land under the print (on a slope its uphill side: the middle's alone would drop the print as soon as
        // the snow's top passed it while the dent still reaches the higher land beside it): the ends, the middle and a
        // radius either side of the middle. Taken now, not when the print is made (the foot may be far by then).
        const F32 ax = (F32)(candidate.a[0] - context.frame[0]);
        const F32 ay = (F32)(candidate.a[1] - context.frame[1]);
        const F32 bx = ax + candidate.b[0];
        const F32 by = ay + candidate.b[1];
        const F32 mx = 0.5f * (ax + bx);
        const F32 my = 0.5f * (ay + by);
        const F32 length = std::hypot(candidate.b[0], candidate.b[1]);
        const F32 px = length > 1.0e-4f ? -candidate.b[1] / length : 1.f;
        const F32 py = length > 1.0e-4f ? candidate.b[0] / length : 0.f;
        const F32 r = candidate.radius;
        const F32 xs[5] = { ax, bx, mx, mx + px * r, mx - px * r };
        const F32 ys[5] = { ay, by, my, my + py * r, my - py * r };
        F32 highest = -1.0e9f;
        for (U32 k = 0; k < 5; ++k)
        {
            const F32 land_z = context.land(xs[k], ys[k]);
            if (std::isfinite(land_z))
            {
                highest = llmax(highest, land_z);
            }
        }
        foot.land_z = highest;      // (no land at all: -1e9, and the print is not made)
    }

    void Trail::feed(const LLRHI::SnowDent* dents, const U8* owners, U32 count, const LLUUID* chosen, F64 now, const F64 frame[2],
                     F32 height, F32 cover, LandFn land)
    {
        for (Foot& foot : mFeet)
        {
            foot.seen = false;
        }
        if (!dents || !owners || !chosen || !land)
        {
            return;
        }
        Context context;
        context.frame[0] = frame[0];
        context.frame[1] = frame[1];
        context.top = topOf(height, cover);
        context.land = land;
        if (context.top <= 0.f)
        {
            for (Foot& foot : mFeet)
            {
                foot = Foot();      // no snow: no print, no foot
            }
            return;
        }
        for (Foot& foot : mFeet)
        {
            foot.due = false;
        }
        for (U32 i = 0; i < count; ++i)     // (the feet of this frame's dents: a foot that is here is not evicted for another)
        {
            const U32 owner = owners[i];
            if (owner >= FEET || chosen[owner / LLRHI::SNOW_DENTS_PER_AVATAR].isNull())
            {
                continue;
            }
            for (Foot& foot : mFeet)
            {
                foot.due = foot.due || (foot.id == chosen[owner / LLRHI::SNOW_DENTS_PER_AVATAR] &&
                                        foot.number == (U8)(owner % LLRHI::SNOW_DENTS_PER_AVATAR));
            }
        }
        for (U32 i = 0; i < count; ++i)
        {
            const LLRHI::SnowDent& dent = dents[i];
            const U32 owner = owners[i];
            if (owner >= FEET || !keepable(dent) || chosen[owner / LLRHI::SNOW_DENTS_PER_AVATAR].isNull())
            {
                continue;
            }
            bool created = false;
            Foot& foot = footFor(chosen[owner / LLRHI::SNOW_DENTS_PER_AVATAR], (U8)(owner % LLRHI::SNOW_DENTS_PER_AVATAR), context, created);
            if (foot.seen)
            {
                continue;       // (two dents of one foot: the first)
            }
            foot.seen = true;
            const F64 x = frame[0] + 0.5 * ((F64)dent.a[0] + (F64)dent.b[0]);
            const F64 y = frame[1] + 0.5 * ((F64)dent.a[1] + (F64)dent.b[1]);
            const F64 dt = now - foot.at;
            const bool gap = dt > T::FRAME_MAX;     // (no speed over it)
            const F64 dx = x - foot.x;
            const F64 dy = y - foot.y;
            const F64 dz = (F64)dent.floor_z - (F64)foot.z;
            const F32 moved = (F32)std::sqrt(dx * dx + dy * dy + dz * dz);
            // A foot that is new, or not where it was (a jump: a teleport, sitting down or getting up; after a gap: where it
            // stood): it begins here, the old one's print made.
            if (created || moved > (gap ? T::SAME_FOOT : T::JUMP))
            {
                flush(foot, context);
                const LLUUID id = foot.id;
                const U8 number = foot.number;
                foot = Foot();
                foot.id = id;
                foot.number = number;
                foot.seen = true;
                foot.due = true;
                foot.at = now;
                foot.x = x;
                foot.y = y;
                foot.z = dent.floor_z;
                continue;
            }
            if (dt <= 0.0)
            {
                continue;       // a second call in the frame
            }
            const F32 speed = moved / (F32)dt;
            const F64 before = foot.at;
            foot.x = x;
            foot.y = y;
            foot.z = dent.floor_z;
            foot.at = now;
            Candidate candidate;
            candidate.a[0] = frame[0] + (F64)dent.a[0];
            candidate.a[1] = frame[1] + (F64)dent.a[1];
            candidate.b[0] = dent.b[0] - dent.a[0];
            candidate.b[1] = dent.b[1] - dent.a[1];
            candidate.floor_z = dent.floor_z;
            candidate.radius = dent.radius;
            if (!foot.planted)
            {
                if (!gap && speed < mPlantSpeed)
                {
                    if (foot.still_since < 0.0)
                    {
                        foot.still_since = before;
                    }
                    if (now - foot.still_since >= T::PLANT_SECONDS)
                    {
                        plant(foot, candidate, x, y, context);
                    }
                }
                else if (!gap)
                {
                    foot.still_since = -1.0;
                }
            }
            else if ((!gap && speed > mReleaseSpeed) || candidate.floor_z > foot.deepest + T::RELEASE_LIFT)
            {
                flush(foot, context);       // it leaves, or lifts (slowly): its print (from the frames before this one)
                foot.planted = false;
                foot.still_since = -1.0;
            }
            else if (std::hypot(x - foot.plant_x, y - foot.plant_y) >= T::RESTEP_DIST)
            {
                flush(foot, context);       // it slides on: this print is made
                if (!gap && speed < mPlantSpeed)
                {
                    plant(foot, candidate, x, y, context);      // (still slow: a new one begins here)
                }
                else
                {
                    foot.planted = false;       // (speeding up: it is leaving, not standing again)
                    foot.still_since = -1.0;
                }
            }
            else if (candidate.floor_z <= foot.deepest)
            {
                foot.print = candidate;     // (the deepest while it stands: sinking in, turning, but not lifting)
                foot.deepest = candidate.floor_z;
            }
        }
        // A foot whose dent is not there (the avatar out of view, among the nearest no more, sitting): gone after a while.
        for (Foot& foot : mFeet)
        {
            if (!foot.seen && foot.id.notNull() && now - foot.at > T::LOST_SECONDS)
            {
                flush(foot, context);
                foot = Foot();
            }
        }
    }

    bool Trail::empty() const
    {
        if (mCount != 0 || mFill != 0.0)
        {
            return false;
        }
        for (const Foot& foot : mFeet)
        {
            if (foot.id.notNull())
            {
                return false;
            }
        }
        return true;
    }

    void Trail::flush(Foot& foot, const Context& context)
    {
        if (!foot.has_print)
        {
            return;
        }
        foot.has_print = false;
        const Candidate& print = foot.print;
        // Only a sole low enough to be in the snow leaves a print.
        if (!(print.floor_z < foot.land_z + context.top - T::MIN_DEPTH))
        {
            ++mRefused;
            return;
        }
        Stamp stamp;
        stamp.a[0] = print.a[0];
        stamp.a[1] = print.a[1];
        stamp.b[0] = print.b[0];
        stamp.b[1] = print.b[1];
        stamp.base = (F32)((F64)print.floor_z - mFill);
        stamp.radius = print.radius;
        stamp.land_z = foot.land_z;
        add(stamp);
    }

    // A print into the ledger: one that lies where a recent one does (both ends within MERGE_DIST) is that one again (a
    // foot taken up and put down in the same place, one that was lost sight of and found): the deeper stays.
    void Trail::add(const Stamp& stamp)
    {
        const U32 look = llmin(mCount, T::MERGE_LOOK);
        for (U32 k = 0; k < look; ++k)
        {
            Stamp& other = mStamps[(mHead + mCount - 1 - k) % CAPACITY];
            if (std::fabs(other.radius - stamp.radius) <= T::MERGE_DIST &&
                std::fabs(other.a[0] - stamp.a[0]) <= T::MERGE_DIST && std::fabs(other.a[1] - stamp.a[1]) <= T::MERGE_DIST &&
                std::fabs(other.a[0] + other.b[0] - stamp.a[0] - stamp.b[0]) <= T::MERGE_DIST &&
                std::fabs(other.a[1] + other.b[1] - stamp.a[1] - stamp.b[1]) <= T::MERGE_DIST)
            {
                ++mMerged;
                // (a floor is its height less the fill when it was made: the lower one, with the fill's changes taken out)
                if ((F64)stamp.base < (F64)other.base)
                {
                    other = stamp;
                    ++mVersion;
                }
                return;
            }
        }
        push(stamp);
        ++mMade;
    }

    void Trail::push(const Stamp& stamp)
    {
        if (mCount == CAPACITY)
        {
            if (!mFullLogged)
            {
                mFullLogged = true;
                LL_INFOS("Snow") << "Snow: the footprint ledger is full (" << CAPACITY << "): the oldest are dropped" << LL_ENDL;
            }
            mHead = (mHead + 1) % CAPACITY;
            --mCount;
            ++mOverwritten;
        }
        mStamps[(mHead + mCount) % CAPACITY] = stamp;
        ++mCount;
        ++mVersion;
    }

    U32 Trail::gather(F32 camera_x, F32 camera_y, const F64 frame[2], LLRHI::SnowDent* out)
    {
        const bool moved = !mOutValid || std::hypot(camera_x - mOutCamera[0], camera_y - mOutCamera[1]) >= T::REGATHER ||
                           frame[0] != mOutFrame[0] || frame[1] != mOutFrame[1];
        if (moved || mVersion != mOutVersion)
        {
            struct Near
            {
                F32 distance_sq;
                U32 index;
            };
            Near near_stamps[CAPACITY];
            U32 n = 0;
            for (U32 k = 0; k < mCount; ++k)
            {
                const U32 index = (mHead + k) % CAPACITY;
                const F32 dx = (F32)(mStamps[index].a[0] - frame[0]) - camera_x;
                const F32 dy = (F32)(mStamps[index].a[1] - frame[1]) - camera_y;
                const F32 distance_sq = dx * dx + dy * dy;
                if (distance_sq <= T::REACH * T::REACH)
                {
                    near_stamps[n++] = { distance_sq, index };
                }
            }
            const U32 kept = llmin(n, LLRHI::SNOW_TRAIL_MAX);
            if (n > kept)
            {
                std::nth_element(near_stamps, near_stamps + kept, near_stamps + n,
                                 [](const Near& a, const Near& b) { return a.distance_sq < b.distance_sq; });
            }
            for (U32 j = 0; j < kept; ++j)
            {
                const Stamp& stamp = mStamps[near_stamps[j].index];
                LLRHI::SnowDent& dent = mOut[j];
                dent.a[0] = (F32)(stamp.a[0] - frame[0]);
                dent.a[1] = (F32)(stamp.a[1] - frame[1]);
                dent.b[0] = dent.a[0] + stamp.b[0];
                dent.b[1] = dent.a[1] + stamp.b[1];
                dent.floor_z = stamp.base;
                dent.radius = stamp.radius;
            }
            mOutCount = kept;
            mOutVersion = mVersion;
            mOutCamera[0] = camera_x;
            mOutCamera[1] = camera_y;
            mOutFrame[0] = frame[0];
            mOutFrame[1] = frame[1];
            mOutValid = true;
        }
        std::copy(mOut, mOut + mOutCount, out);
        return mOutCount;
    }

    void Trail::clear()
    {
        mHead = 0;
        mCount = 0;
        mFill = 0.0;
        mTop = 0.f;
        mTicked = false;
        mFullLogged = false;
        for (Foot& foot : mFeet)
        {
            foot = Foot();
        }
        mLogAt = -1.0;
        mMade = mDropped = mRefused = mOverwritten = mMerged = 0;
        mSweptFill = 0.0;
        mSweptMost = 0.0;
        mOutCount = 0;
        mOutValid = false;
        ++mVersion;
    }
}
