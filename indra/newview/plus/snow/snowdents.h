/**
 * @file snowdents.h
 * @brief Snow: the avatars' dents in the snow's top (research/403 section
 *        4.6), where they stand or sit.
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

#ifndef PLUS_SNOW_SNOWDENTS_H
#define PLUS_SNOW_SNOWDENTS_H

#include "llrhisnow.h"
#include "lluuid.h"
#include "v3math.h"

#include <utility>
#include <vector>

// Main thread.
namespace plus::snow
{
    // Where the avatars near the camera press the snow down (no state but the choice of them): a standing avatar to
    // the soles of its feet, each foot over its own footprint; one sitting on the ground along its legs, from the
    // hips to the toes; one sitting higher (a chair) to its pelvis around it; so that legs are not buried. Not for
    // one flying, drawn as an impostor or out of view (its skeleton is not animated), animesh or UI avatars: those
    // take no place among the nearest LLRHI::SNOW_DENT_AVATARS within the rings' reach, chosen again every
    // CHOOSE_SECONDS (a walk over the avatars); their places are taken every frame, by their ids (one that has gone,
    // or no longer makes a dent, is left out).
    class Dents
    {
    public:
        // This frame's dents around camera (agent coordinates); returns how many (dents() holds them).
        U32 update(const LLVector3& camera, F64 now);
        const LLRHI::SnowDent* dents() const { return mDents; }
        // For each of the last update()'s dents, which foot it is: the place of its avatar in chosen() times
        // SNOW_DENTS_PER_AVATAR plus its number among that avatar's dents (< SNOW_DENTS). An avatar that stays among
        // the nearest keeps its place (the footprints tell a foot by the avatar's id and the number; the place is only
        // what the owner index is made of).
        const U8* owners() const { return mOwner; }
        // The avatars at the places (null: a free place).
        const LLUUID* chosen() const { return mChosen; }
        // Forgets the choice (the snow freed).
        void clear();

    private:
        void choose(const LLVector3& camera);

        LLUUID mChosen[LLRHI::SNOW_DENT_AVATARS];
        F64 mChosenAt = -1.0e9;         // s (LLFrameTimer::getElapsedSeconds)
        LLRHI::SnowDent mDents[LLRHI::SNOW_DENTS];      // LLRHI::SNOW_DENTS_PER_AVATAR for each chosen
        U8 mOwner[LLRHI::SNOW_DENTS] = {};
        std::vector<std::pair<F32, LLUUID>> mCandidates;    // the walk's, kept so that no walk allocates
    };
}

#endif // PLUS_SNOW_SNOWDENTS_H
