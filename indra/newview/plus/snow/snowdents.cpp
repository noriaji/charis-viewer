/**
 * @file snowdents.cpp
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

#include "llviewerprecompiledheaders.h"

#include "snowdents.h"

#include "llagent.h"
#include "llcharacter.h"
#include "lljoint.h"
#include "llviewerobjectlist.h"
#include "llvoavatar.h"
#include "v2math.h"

#include <algorithm>

namespace
{
    // How often the nearest avatars are chosen again (s): their places are followed every frame.
    constexpr F64 CHOOSE_SECONDS = 0.2;
    // How far from the camera (horizontally, m) an avatar may stand: the rings' snow fades out by
    // LLRHI::SNOW_FADE_FAR, and a dent reaches its radius and edge beyond the avatar.
    constexpr F32 CHOOSE_REACH = LLRHI::SNOW_FADE_FAR + 1.f;
    // The skeleton (character/avatar_skeleton.xml): mAnkleX is the ankle; mFootX, 0.112 m ahead of it and 0.061 m
    // under it, the ball of the foot, which the official viewer takes for where the foot meets the ground
    // (LLVOAvatar::computeBodySize's pelvis_to_foot); mToeX 0.109 m further ahead.
    // Standing: each foot presses the snow down to its sole over its footprint: FOOT_RADIUS (m) around the line
    // from HEEL_BACK behind the ankle to TOE_FRONT past the ball, along the ankle to the ball on the ground. The
    // sole: the lower of the ball and the ankle less ANKLE_TO_SOLE, less SOLE_MARGIN.
    constexpr F32 HEEL_BACK = 0.04f;
    constexpr F32 TOE_FRONT = 0.11f;
    constexpr F32 ANKLE_TO_SOLE = 0.061f;
    constexpr F32 SOLE_MARGIN = 0.02f;
    constexpr F32 FOOT_RADIUS = 0.12f;
    // A foot pointing nearly straight down (the ankle to the ball this short on the ground, m) has no direction
    // there: a round dent at the ankle.
    constexpr F32 ALONG_ON_GROUND_MIN = 0.03f;
    // Sitting: on the ground (the pelvis less than GROUND_SIT_HEIGHT over the lower sole, which lies SOLE_MARGIN
    // under the true one: sitting on the heels too, its pelvis 0.34 to 0.36 m over the sole; kneeling, about 0.58 m,
    // is taken for a chair) each leg presses the line from its hip to its toe down to the lower of its sole and the
    // seat (the pelvis less PELVIS_TO_SEAT), LEG_RADIUS around it; higher (a chair), the pelvis only, to its height
    // within SIT_RADIUS (the feet under a chair are left out). Every dent comes back up over
    // LLRHI::SNOW_DENT_EDGE_CELL_SHARE of the ring's cell: its sides nearly upright, as a foot's print in snow.
    constexpr F32 GROUND_SIT_HEIGHT = 0.4f;
    constexpr F32 PELVIS_TO_SEAT = 0.1f;
    constexpr F32 LEG_RADIUS = 0.15f;
    constexpr F32 SIT_RADIUS = 0.25f;
    static_assert(LLRHI::SNOW_DENTS_PER_AVATAR >= 2, "a standing avatar's two feet, a sitting one's two legs");

    bool finite(const LLVector3& v)
    {
        return llfinite(v.mV[VX]) && llfinite(v.mV[VY]) && llfinite(v.mV[VZ]);
    }

    // Whether an avatar makes a dent: not animesh or a UI avatar, not flying, its skeleton animated (not drawn as an
    // impostor, and in view: one out of view is not moved by updateCharacter, except one's own). Asked when the
    // nearest are chosen (those that make none do not take a place among them) and again every frame.
    bool makesDent(LLVOAvatar* avatar)
    {
        return avatar && !avatar->isDead() && !avatar->isControlAvatar() && !avatar->isUIAvatar() && !avatar->mInAir &&
               !(avatar->isSelf() && gAgent.getFlying()) && !avatar->isImpostor() && (avatar->isSelf() || avatar->isVisible());
    }

    // A foot on the ground: its heel and toe (agent x, y) and its sole (agent z).
    struct Foot
    {
        LLVector2 heel;
        LLVector2 toe;
        F32 sole = 0.f;
    };

    // The foot of an ankle joint and its ball joint (false: a joint is missing, or its place is not a number).
    bool footOf(LLJoint* ankle_joint, LLJoint* ball_joint, Foot& out)
    {
        if (!ankle_joint || !ball_joint)
        {
            return false;
        }
        const LLVector3 ankle = ankle_joint->getWorldPosition();
        const LLVector3 ball = ball_joint->getWorldPosition();
        if (!finite(ankle) || !finite(ball))
        {
            return false;
        }
        const LLVector2 ankle_xy(ankle.mV[VX], ankle.mV[VY]);
        const LLVector2 ball_xy(ball.mV[VX], ball.mV[VY]);
        LLVector2 along = ball_xy - ankle_xy;
        const F32 length = along.length();
        if (length >= ALONG_ON_GROUND_MIN)
        {
            along /= length;
            out.heel = ankle_xy - along * HEEL_BACK;
            out.toe = ball_xy + along * TOE_FRONT;
        }
        else
        {
            out.heel = ankle_xy;
            out.toe = ankle_xy;
        }
        out.sole = llmin(ball.mV[VZ], ankle.mV[VZ] - ANKLE_TO_SOLE) - SOLE_MARGIN;
        return true;
    }

    void setDent(LLRHI::SnowDent& out, const LLVector2& a, const LLVector2& b, F32 floor_z, F32 radius)
    {
        out.a[0] = a.mV[VX];
        out.a[1] = a.mV[VY];
        out.b[0] = b.mV[VX];
        out.b[1] = b.mV[VY];
        out.floor_z = floor_z;
        out.radius = radius;
    }

    // The dents of an avatar into out (room for LLRHI::SNOW_DENTS_PER_AVATAR); how many (0: it makes none).
    U32 dentsOf(LLVOAvatar* avatar, LLRHI::SnowDent* out)
    {
        if (!makesDent(avatar))
        {
            return 0;
        }
        Foot left;
        Foot right;
        const bool has_left = footOf(avatar->mAnkleLeftp, avatar->mFootLeftp, left);
        const bool has_right = footOf(avatar->mAnkleRightp, avatar->mFootRightp, right);
        if (avatar->isSitting())
        {
            if (!avatar->mPelvisp)
            {
                return 0;
            }
            const LLVector3 pelvis = avatar->mPelvisp->getWorldPosition();
            if (!finite(pelvis))
            {
                return 0;
            }
            const LLVector2 pelvis_xy(pelvis.mV[VX], pelvis.mV[VY]);
            if (has_left && has_right && avatar->mHipLeftp && avatar->mHipRightp &&
                pelvis.mV[VZ] - llmin(left.sole, right.sole) < GROUND_SIT_HEIGHT)
            {
                const LLVector3 hip_left = avatar->mHipLeftp->getWorldPosition();
                const LLVector3 hip_right = avatar->mHipRightp->getWorldPosition();
                if (finite(hip_left) && finite(hip_right))
                {
                    const F32 seat = pelvis.mV[VZ] - PELVIS_TO_SEAT;
                    setDent(out[0], LLVector2(hip_left.mV[VX], hip_left.mV[VY]), left.toe, llmin(left.sole, seat), LEG_RADIUS);
                    setDent(out[1], LLVector2(hip_right.mV[VX], hip_right.mV[VY]), right.toe, llmin(right.sole, seat), LEG_RADIUS);
                    return 2;
                }
            }
            setDent(out[0], pelvis_xy, pelvis_xy, pelvis.mV[VZ], SIT_RADIUS);
            return 1;
        }
        U32 count = 0;
        if (has_left)
        {
            setDent(out[count++], left.heel, left.toe, left.sole, FOOT_RADIUS);
        }
        if (has_right)
        {
            setDent(out[count++], right.heel, right.toe, right.sole, FOOT_RADIUS);
        }
        return count;
    }
}

namespace plus::snow
{
    void Dents::choose(const LLVector3& camera)
    {
        mCandidates.clear();
        for (LLCharacter* character : LLCharacter::sInstances)
        {
            LLVOAvatar* avatar = (LLVOAvatar*)character;
            if (!makesDent(avatar))
            {
                continue;
            }
            const LLVector3 at = avatar->getPositionAgent();
            const F32 dx = at.mV[VX] - camera.mV[VX];
            const F32 dy = at.mV[VY] - camera.mV[VY];
            const F32 distance_sq = dx * dx + dy * dy;
            if (llfinite(distance_sq) && distance_sq <= CHOOSE_REACH * CHOOSE_REACH)
            {
                mCandidates.emplace_back(distance_sq, avatar->getID());
            }
        }
        // The nearest ones (the 17th and further: no dent, their legs may be buried).
        const size_t count = llmin(mCandidates.size(), (size_t)LLRHI::SNOW_DENT_AVATARS);
        std::partial_sort(mCandidates.begin(), mCandidates.begin() + count, mCandidates.end(),
                          [](const std::pair<F32, LLUUID>& a, const std::pair<F32, LLUUID>& b) { return a.first < b.first; });
        // One that stays among the nearest keeps its place in mChosen (its owner indices stay the same from frame to frame;
        // snowtrail tells a foot by the id and the number, so a change of place does no harm), the others take the free places.
        bool kept[LLRHI::SNOW_DENT_AVATARS] = {};
        for (U32 slot = 0; slot < LLRHI::SNOW_DENT_AVATARS; ++slot)
        {
            bool stays = false;
            for (size_t i = 0; i < count && !stays; ++i)
            {
                if (!kept[i] && mCandidates[i].second == mChosen[slot])
                {
                    kept[i] = stays = true;
                }
            }
            if (!stays)
            {
                mChosen[slot].setNull();
            }
        }
        U32 slot = 0;
        for (size_t i = 0; i < count; ++i)
        {
            if (kept[i])
            {
                continue;
            }
            while (mChosen[slot].notNull())
            {
                ++slot;     // (a free place is left for each one not kept: count <= SNOW_DENT_AVATARS)
            }
            mChosen[slot] = mCandidates[i].second;
        }
    }

    U32 Dents::update(const LLVector3& camera, F64 now)
    {
        if (now - mChosenAt >= CHOOSE_SECONDS || now < mChosenAt)
        {
            mChosenAt = now;
            choose(camera);
        }
        U32 count = 0;
        for (U32 i = 0; i < LLRHI::SNOW_DENT_AVATARS; ++i)
        {
            LLViewerObject* object = mChosen[i].notNull() ? gObjectList.findObject(mChosen[i]) : nullptr;
            if (object && object->isAvatar())
            {
                const U32 made = dentsOf((LLVOAvatar*)object, mDents + count);
                for (U32 j = 0; j < made; ++j)
                {
                    mOwner[count + j] = (U8)(i * LLRHI::SNOW_DENTS_PER_AVATAR + j);
                }
                count += made;
            }
        }
        return count;
    }

    void Dents::clear()
    {
        for (LLUUID& id : mChosen)
        {
            id.setNull();
        }
        mChosenAt = -1.0e9;
        mCandidates.clear();
    }
}
