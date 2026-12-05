/**
 * @file rainprobe.cpp
 * @brief The rain's sound: what is around the ear. Rays are cast from the
 *        camera (a few every 0.2 seconds) to tell the open sky from a roof,
 *        what the roof is made of, and where the walls let the outside in.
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

#include "rainaudio_impl.h"

#include "lldrawable.h"
#include "llspatialpartition.h"
#include "llface.h"
#include "llmaterial.h"
#include "llvector4a.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llviewertexture.h"
#include "llvolume.h"
#include "llvovolume.h"
#include "llworld.h"
#include "material_codes.h"

#include <algorithm>
#include <cmath>

namespace plus::rainaudio
{
namespace
{
    constexpr F32 RAY_LENGTH = 25.f;
    constexpr F32 TICK_SECONDS = 0.2f;
    constexpr U32 HORIZON_RAYS = 8;
    constexpr F32 TERRAIN_STEP = 3.f;               // the ground is looked at every 3 m along a low ray

    // The rays: the zenith, rings 70, 45 and 20 degrees above the horizon, and the horizon.
    struct RayDef
    {
        F32 elevation;      // degrees
        F32 azimuth;        // degrees from east, counter-clockwise (x east, y north)
    };

    constexpr RayDef RAY_DEFS[] = {
        { 90.f, 0.f },
        { 70.f, 0.f }, { 70.f, 90.f }, { 70.f, 180.f }, { 70.f, 270.f },
        { 45.f, 45.f }, { 45.f, 135.f }, { 45.f, 225.f }, { 45.f, 315.f },
        { 20.f, 30.f }, { 20.f, 150.f }, { 20.f, 270.f },
        { 0.f, 0.f }, { 0.f, 45.f }, { 0.f, 90.f }, { 0.f, 135.f },
        { 0.f, 180.f }, { 0.f, 225.f }, { 0.f, 270.f }, { 0.f, 315.f },
    };

    LLVector3 rayDirection(U32 index)
    {
        const RayDef& def = RAY_DEFS[index];
        const F32 elevation = def.elevation * DEG_TO_RAD;
        const F32 azimuth = def.azimuth * DEG_TO_RAD;
        const F32 flat = std::cos(elevation);
        return LLVector3(flat * std::cos(azimuth), flat * std::sin(azimuth), std::sin(elevation));
    }

    RoofKind kindOf(const LLViewerObject* object)
    {
        if (object->getPCode() != LL_PCODE_VOLUME)
        {
            return ROOF_STONE;      // a tree, the ground
        }
        switch (object->getMaterial())
        {
        case LL_MCODE_METAL:
        case LL_MCODE_GLASS:
            return ROOF_METAL;
        case LL_MCODE_STONE:
            return ROOF_STONE;
        default:
            return ROOF_WOOD;       // wood, flesh, plastic, rubber, light: dull
        }
    }

    // A gap in the horizon: the rays between two blocked ones.
    struct Gap
    {
        S32 first = 0;          // horizon index of its first ray
        S32 count = 0;
        F32 weight = 0.f;
    };

    // The closest thing in the world along a ray, found the way the pick does it
    // (LLOctreeIntersect, llspatialpartition.cpp) but for what is there, not what is seen or
    // clickable: objects out of the view frustum or hidden by occlusion count, and so do
    // objects whose click action is "none" or that cannot be selected. A face is passed through where its
    // texture is see-through, as the pick does (seesThrough()). Avatars, attachments,
    // rigged things, grass and reflection probes are not part of a roof and are passed by.
    // The ground is looked at by Probe::castOne itself (its height field), so the terrain's
    // partition is not walked. A face that is not fully transparent (alpha 0) is hit where its
    // texture is solid; a pane of glass at alpha 0.3 is.
    class RayWalker
    {
    public:
        RayWalker(const LLVector4a& start, const LLVector4a& end) : mStart(start), mEnd(end) {}

        // The hit, or null. end() is where the ray is cut short by the closest hit.
        const LLViewerObject* find()
        {
            static const U32 PARTITIONS[] = { LLViewerRegion::PARTITION_VOLUME, LLViewerRegion::PARTITION_BRIDGE, LLViewerRegion::PARTITION_TREE };
            for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
            {
                for (U32 j : PARTITIONS)
                {
                    LLSpatialPartition* part = region->getSpatialPartition(j);
                    if (part && part->mOctree)
                    {
                        walk(part->mOctree);
                    }
                }
            }
            return mHit;
        }

        const LLVector4a& end() const { return mEnd; }

    private:
        void walk(const OctreeNode* node)
        {
            for (auto i = node->getDataBegin(); i != node->getDataEnd(); ++i)
            {
                entry(*i);
            }
            for (U32 c = 0; c < node->getChildCount(); ++c)
            {
                const OctreeNode* child = node->getChild(c);
                LLSpatialGroup* group = (LLSpatialGroup*)child->getListener(0);
                const LLVector4a* bounds = group->getBounds();
                LLVector4a start = mStart;
                LLVector4a end = mEnd;
                if (group->getSpatialPartition()->isBridge())
                {
                    LLMatrix4 matrix = group->getSpatialPartition()->asBridge()->mDrawable->getRenderMatrix();
                    matrix.invert();
                    LLMatrix4a matrix4a;
                    matrix4a.loadu(matrix);
                    matrix4a.affineTransform(mStart, start);
                    matrix4a.affineTransform(mEnd, end);
                }
                if (LLLineSegmentBoxIntersect(start, end, bounds[0], bounds[1]))
                {
                    walk(child);
                }
            }
        }

        void entry(LLViewerOctreeEntry* entry)
        {
            LLDrawable* drawable = (LLDrawable*)entry->getDrawable();
            if (!drawable || drawable->isDead() || drawable->isState(LLDrawable::FORCE_INVISIBLE))
            {
                return;
            }
            if (drawable->isSpatialBridge())
            {
                LLSpatialPartition* part = drawable->asPartition();
                if (part && part->mOctree)
                {
                    walk(part->mOctree);
                }
                return;
            }
            LLViewerObject* object = drawable->getVObj();
            if (!object || object->isAvatar() || object->isAttachment() || object->isReflectionProbe() || drawable->isState(LLDrawable::RIGGED))
            {
                return;
            }
            if (object->getPCode() == LL_PCODE_VOLUME)
            {
                volume(static_cast<LLVOVolume*>(object));
            }
            else if (object->getPCode() == LL_PCODE_LEGACY_TREE)
            {
                LLVector4a at;
                S32 face = -1;
                if (object->lineSegmentIntersect(mStart, mEnd, -1, false, false, true, &face, &at))
                {
                    mEnd = at;
                    mHit = object;
                }
            }
        }

        // Whether the ray goes on through the spot it struck on a face: the texture's pixel there is
        // see-through (a leaf's plate, a fence). The pick's rule (LLVOVolume::lineSegmentIntersect):
        // a material whose alpha mode ignores alpha (none, emissive, a mask with cutoff 0) is
        // solid; so is a face without a texture, and one whose texture has not been loaded yet
        // (a placeholder is drawn there, and a roof must not open up while its textures arrive);
        // otherwise the texture's mask says.
        static bool seesThrough(LLVOVolume* object, S32 faceIndex, const LLVector2& coord, const LLVector4a& at, const LLVector4a& normal)
        {
            LLDrawable* drawable = object->mDrawable;
            if (!drawable || drawable->getNumFaces() <= faceIndex)
            {
                return false;
            }
            LLFace* face = drawable->getFace(faceIndex);
            if (!face)
            {
                return false;
            }
            const LLTextureEntry* te = face->getTextureEntry();
            const LLMaterial* material = te ? te->getMaterialParams().get() : nullptr;
            if (material)
            {
                const U8 mode = material->getDiffuseAlphaMode();
                if (mode == LLMaterial::DIFFUSE_ALPHA_MODE_EMISSIVE || mode == LLMaterial::DIFFUSE_ALPHA_MODE_NONE
                    || (mode == LLMaterial::DIFFUSE_ALPHA_MODE_MASK && material->getAlphaMaskCutoff() == 0))
                {
                    return false;
                }
            }
            LLViewerTexture* texture = face->getTexture();
            if (!texture || !texture->hasGLTexture())
            {
                return false;
            }
            return !texture->getMask(face->surfaceToTexture(coord, at, normal));
        }

        void volume(LLVOVolume* object)
        {
            LLVolume* shape = object->getVolume();
            if (!shape)
            {
                return;
            }
            const LLVector3 from = object->agentPositionToVolume(LLVector3(mStart.getF32ptr()));
            const LLVector3 to = object->agentPositionToVolume(LLVector3(mEnd.getF32ptr()));
            LLVector4a localStart;
            LLVector4a localEnd;
            localStart.load3(from.mV);
            localEnd.load3(to.mV);
            bool hit = false;
            for (S32 face = 0; face < shape->getNumVolumeFaces(); ++face)
            {
                const LLTextureEntry* te = object->getTE(face);
                if (te && te->getColor().mV[3] == 0.f)
                {
                    continue;       // fully transparent
                }
                LLVector4a at;
                LLVector4a normal;
                LLVector2 coord;
                // No tangent asked for: the shape would work them out for every face it tests.
                const S32 hitFace = shape->lineSegmentIntersect(localStart, localEnd, face, &at, &coord, &normal, nullptr);
                if (hitFace >= 0 && !seesThrough(object, hitFace, coord, at, normal))
                {
                    localEnd = at;      // only closer hits from here
                    hit = true;
                }
            }
            if (hit)
            {
                mEnd.load3(object->volumePositionToAgent(LLVector3(localEnd.getF32ptr())).mV);
                mHit = object;
            }
        }

        LLVector4a mStart;
        LLVector4a mEnd;
        const LLViewerObject* mHit = nullptr;
    };
}

void Probe::reset()
{
    for (Ray& ray : mRay)
    {
        ray = Ray();
    }
    mNext = 0;
    mTick = 0.f;
    mStale = true;
    mResult = Openness();
    ++mSerial;
}

void Probe::update(F32 dt, bool measure, const LLVector3& eye)
{
    if (!measure)
    {
        mStale = true;      // what was measured may not be where we are by the time we measure again
        return;
    }
    if (mStale)
    {
        for (U32 i = 0; i < RAYS; ++i)
        {
            castOne(i, eye);
        }
        mStale = false;
        mTick = 0.f;
        mNext = 0;
        summarize();
        return;
    }
    mTick += dt;
    if (mTick < TICK_SECONDS)
    {
        return;
    }
    mTick = 0.f;
    for (U32 n = 0; n < RAYS_PER_TICK; ++n)
    {
        castOne(mNext, eye);
        mNext = (mNext + 1) % RAYS;
    }
    summarize();
}

void Probe::castOne(U32 index, const LLVector3& eye)
{
    const LLVector3 dir = rayDirection(index);
    Ray ray;

    // The ground: low rays run into hills.
    if (dir.mV[2] < 0.75f)
    {
        for (F32 d = TERRAIN_STEP; d <= RAY_LENGTH; d += TERRAIN_STEP)
        {
            const LLVector3 at = eye + dir * d;
            if (LLWorld::getInstance()->resolveLandHeightAgent(at) > at.mV[2])
            {
                ray.blocked = true;
                ray.distance = d;
                ray.kind = ROOF_STONE;
                break;
            }
        }
    }

    // The things in the world, up to what the ground already stopped.
    const F32 reach = ray.blocked ? ray.distance : RAY_LENGTH;
    LLVector4a from;
    LLVector4a to;
    from.load3(eye.mV);
    const LLVector3 end = eye + dir * reach;
    to.load3(end.mV);
    RayWalker walker(from, to);
    const LLViewerObject* object = walker.find();
    if (object)
    {
        LLVector4a delta;
        delta.setSub(walker.end(), from);
        const F32 d = delta.getLength3().getF32();
        if (llfinite(d) && d < reach)
        {
            ray.blocked = true;
            ray.distance = d;
            ray.kind = kindOf(object);
        }
    }
    mRay[index] = ray;
}

void Probe::summarize()
{
    Openness out;

    // The sky: the upper rays count by how steeply they look up (rain falls from above).
    F32 weightSum = 0.f;
    F32 openSum = 0.f;
    F32 roofWeight = 0.f;
    F32 heightSum = 0.f;
    F32 kindWeight[ROOF_KINDS] = {};
    for (U32 i = 0; i < UPPER_RAYS; ++i)
    {
        const F32 w = std::sin(RAY_DEFS[i].elevation * DEG_TO_RAD);
        weightSum += w;
        if (!mRay[i].blocked)
        {
            openSum += w;
        }
        else if (RAY_DEFS[i].elevation >= 45.f)
        {
            roofWeight += w;
            heightSum += w * mRay[i].distance * w;       // the height: distance times sin(elevation)
            kindWeight[mRay[i].kind] += w;
        }
    }
    out.skyOpen = weightSum > 0.f ? llclamp(openSum / weightSum, 0.f, 1.f) : 1.f;
    if (roofWeight > 0.f)
    {
        out.roofHeight = heightSum / roofWeight;
        for (U32 k = 0; k < ROOF_KINDS; ++k)
        {
            out.roofShare[k] = kindWeight[k] / roofWeight;
        }
    }

    // The horizon: runs of open rays are openings; each one's distance is that of the wall beside it.
    bool open[HORIZON_RAYS];
    S32 blockedAt = -1;
    for (U32 k = 0; k < HORIZON_RAYS; ++k)
    {
        const Ray& ray = mRay[UPPER_RAYS + k];
        open[k] = !ray.blocked;
        if (ray.blocked && blockedAt < 0)
        {
            blockedAt = (S32)k;
        }
    }
    Gap gaps[HORIZON_RAYS];          // a gap needs a blocked ray beside it (4 at most), or all 8 are open (3)
    S32 gapCount = 0;
    if (blockedAt < 0)
    {
        // All open: the outdoors on every side; three even directions will do.
        const S32 starts[3] = { 0, 3, 6 };
        const S32 counts[3] = { 3, 3, 2 };
        for (S32 g = 0; g < 3; ++g)
        {
            Gap gap;
            gap.first = starts[g];
            gap.count = counts[g];
            gap.weight = 1.f;
            gaps[gapCount++] = gap;
        }
    }
    else
    {
        // Walking round from just after a blocked ray, a run of open rays cannot wrap.
        S32 lastOpen = -1;
        for (S32 n = 1; n <= (S32)HORIZON_RAYS; ++n)
        {
            const S32 k = (blockedAt + n) % (S32)HORIZON_RAYS;
            if (!open[k])
            {
                continue;
            }
            if (lastOpen == n - 1 && gapCount > 0)
            {
                ++gaps[gapCount - 1].count;
            }
            else
            {
                Gap gap;
                gap.first = k;
                gap.count = 1;
                gaps[gapCount++] = gap;
            }
            lastOpen = n;
        }
        for (S32 g = 0; g < gapCount; ++g)
        {
            Gap& gap = gaps[g];
            gap.weight = llmin(1.f, (F32)gap.count * 0.45f);
        }
    }
    std::sort(gaps, gaps + gapCount, [](const Gap& a, const Gap& b) { return a.weight > b.weight; });
    for (S32 g = 0; g < gapCount; ++g)
    {
        const Gap& gap = gaps[g];
        if (out.openingCount >= MAX_OPENINGS)
        {
            break;
        }
        LLVector3 sum;
        for (S32 c = 0; c < gap.count; ++c)
        {
            sum += rayDirection(UPPER_RAYS + (U32)((gap.first + c) % (S32)HORIZON_RAYS));
        }
        if (sum.normalize() < 1e-3f)
        {
            continue;
        }
        // The wall beside the gap: the blocked rays on either side of it.
        const U32 before = UPPER_RAYS + (U32)((gap.first + (S32)HORIZON_RAYS - 1) % (S32)HORIZON_RAYS);
        const U32 after = UPPER_RAYS + (U32)((gap.first + gap.count) % (S32)HORIZON_RAYS);
        F32 wall = RAY_LENGTH;
        if (mRay[before].blocked)
        {
            wall = llmin(wall, mRay[before].distance);
        }
        if (mRay[after].blocked)
        {
            wall = llmin(wall, mRay[after].distance);
        }
        Opening& opening = out.opening[out.openingCount++];
        opening.dir = sum;
        opening.distance = llclamp(wall, 1.f, 12.f);
        opening.weight = gap.weight;
    }

    mResult = out;
    ++mSerial;
}
}
