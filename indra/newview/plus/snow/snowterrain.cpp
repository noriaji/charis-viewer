/**
 * @file snowterrain.cpp
 * @brief Snow: the terrain's heights under the snow map's box (research/403
 *        section 4.2).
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

#include "snowterrain.h"

#include "llrender.h"
#include "llrhi.h"
#include "llrhisnow.h"
#include "llsurface.h"
#include "llsurfacepatch.h"
#include "llviewerregion.h"
#include "llworld.h"

#include <cmath>

namespace
{
    constexpr U32 GRID = LLRHI::SNOW_TERRAIN_POINTS;
    constexpr F32 HALF_SPAN = LLRHI::SNOW_MAP_SPAN * 0.5f;
    static_assert(GRID == (U32)LLRHI::SNOW_MAP_SPAN + 1, "one point a metre over the box, both edges");

    // The region that holds a global point, kept from the last lookup (a fill walks neighbouring points:
    // nearly all lie in the same region). Compared by the pointer and the region's own test, in the one
    // call (nothing is kept past it).
    class RegionCache
    {
    public:
        LLViewerRegion* at(const LLVector3d& point)
        {
            if (!mRegion || !mRegion->pointInRegionGlobal(point))
            {
                mRegion = LLWorld::getInstance()->getRegionFromPosGlobal(point);
            }
            return mRegion;
        }

    private:
        LLViewerRegion* mRegion = nullptr;
    };

    // Mixes a number into a running one (the patches' times and where they lie).
    U32 mix(U32 sum, U64 value)
    {
        sum ^= (U32)value + 0x9e3779b9u + (sum << 6) + (sum >> 2);
        sum ^= (U32)(value >> 32) + 0x7f4a7c15u + (sum << 6) + (sum >> 2);
        return sum;
    }
}

namespace plus::snow
{
    bool Terrain::update(const LLVector3d& centre)
    {
        if (!llfinite((F32)centre.mdV[VX]) || !llfinite((F32)centre.mdV[VY]))
        {
            return false;
        }
        if (!mTarget.isComplete())
        {
            if (!mRetry.due())
            {
                return false;       // it could not be made a moment ago: not again every frame
            }
            if (!mTarget.allocate(GRID, GRID, GL_R32F))
            {
                mTarget.release();  // a half-made target is not isComplete(): release() would skip it
                mRetry.failed();
                LL_WARNS_ONCE("Snow") << "Snow: no terrain texture" << LL_ENDL;
                mValid = false;
                return false;
            }
            mRetry.succeeded();
            // Read texel by texel (R32F need not filter linearly); unit 0 is left empty.
            mTarget.bindTexture(0, 0, LLTexUnit::TFO_POINT);
            gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        }

        // The box's corner: a whole metre (the maps' boxes lie on 3 m steps).
        const F64 corner_x = std::floor(centre.mdV[VX] + 0.5) - HALF_SPAN;
        const F64 corner_y = std::floor(centre.mdV[VY] + 0.5) - HALF_SPAN;
        mHeights.resize((size_t)GRID * GRID);
        RegionCache cache;
        for (U32 j = 0; j < GRID; ++j)
        {
            for (U32 i = 0; i < GRID; ++i)
            {
                const LLVector3d point(corner_x + i, corner_y + j, 0.0);
                LLViewerRegion* region = cache.at(point);
                F32 height = LLRHI::SNOW_NO_TERRAIN;
                if (region)
                {
                    const F32 z = region->getLand().resolveHeightGlobal(point);
                    if (llfinite(z))
                    {
                        height = z;
                    }
                }
                mHeights[(size_t)j * GRID + i] = height;
            }
        }

        // Row j of the texture is y; GL's rows run up, as the passes read them (texelFetch (i, j)).
        if (!LLRHI::sTexSubImage2D(mTarget.getTexture(0), GL_TEXTURE_2D, 0, 0, 0, (S32)GRID, (S32)GRID, GL_RED, GL_FLOAT, mHeights.data()))
        {
            gGL.getTexUnit(0)->bindManual(LLTexUnit::TT_TEXTURE, mTarget.getTexture(0));
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)GRID, (GLsizei)GRID, GL_RED, GL_FLOAT, mHeights.data());
            gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
        }
        mCentre = LLVector3d(corner_x + HALF_SPAN, corner_y + HALF_SPAN, 0.0);
        mValid = true;
        return true;
    }

    namespace
    {
    // The points over the box, a point every 8 m, both edges (Terrain::LOD_STEPS squared: 13 x 13): each of the 16 m patches that
    // overlap it holds some, and so does the one past its far edge where that edge is a patch's edge (the
    // terrain's last points lie in it). visit(index, point, region or null, patch or null).
    template <typename Visit>
    void forEachPoint(const LLVector3d& centre, Visit visit)
    {
        const F64 corner_x = std::floor(centre.mdV[VX] + 0.5) - HALF_SPAN;
        const F64 corner_y = std::floor(centre.mdV[VY] + 0.5) - HALF_SPAN;
        RegionCache cache;
        for (U32 j = 0; j < Terrain::LOD_STEPS; ++j)
        {
            for (U32 i = 0; i < Terrain::LOD_STEPS; ++i)
            {
                const LLVector3d point(corner_x + 8.0 * i, corner_y + 8.0 * j, 0.0);
                LLViewerRegion* region = cache.at(point);
                LLSurfacePatch* patch = region ? region->getLand().resolvePatchGlobal(point) : nullptr;
                visit(j * Terrain::LOD_STEPS + i, point, region, patch);
            }
        }
    }

    // A patch's stride as the seeds see it: 1 and 2 are told apart by none (the 1 m points and a stride of 2 differ
    // by much less than the tolerance of what is still the land, research/403 section 13), so both are 2. 0: no patch.
    U32 seenStride(const LLSurfacePatch* patch)
    {
        return patch ? llmax(patch->getRenderStride(), 2u) : 0u;
    }

    // Whether the patch at a point (its 16 m square, from its origin) reaches into the square of `reach` m around the
    // camera (global x, y). Without a patch, the point itself.
    bool patchReached(const LLViewerRegion* region, const LLSurfacePatch* patch, const LLVector3d& point, const LLVector3d& camera, F64 reach)
    {
        F64 low_x = point.mdV[VX];
        F64 low_y = point.mdV[VY];
        F64 side = 0.0;
        if (patch && region)
        {
            const LLSurface& land = region->getLand();
            low_x = patch->getOriginGlobal().mdV[VX];
            low_y = patch->getOriginGlobal().mdV[VY];
            side = (F64)land.getGridsPerPatchEdge() * (F64)land.getMetersPerGrid();
        }
        return low_x <= camera.mdV[VX] + reach && low_x + side >= camera.mdV[VX] - reach &&
               low_y <= camera.mdV[VY] + reach && low_y + side >= camera.mdV[VY] - reach;
    }
    }

    U32 Terrain::signature(const LLVector3d& centre) const
    {
        U32 sum = 0;
        forEachPoint(centre, [&sum](U32, const LLVector3d&, LLViewerRegion* region, LLSurfacePatch* patch)
        {
            if (!region)
            {
                sum = mix(sum, 0);     // where the land is missing counts: a region arriving changes it
                return;
            }
            // The patch's last change; (region, patch) told apart by the region's handle, so that a region that
            // comes and goes in the same place is another number.
            sum = mix(sum, region->getHandle());
            sum = mix(sum, patch ? patch->getLastUpdateTime() + 1 : 0);
        });
        return sum;
    }

    void Terrain::noteLod(const LLVector3d& centre)
    {
        mLodCentre = centre;
        forEachPoint(centre, [this](U32 index, const LLVector3d&, LLViewerRegion* region, LLSurfacePatch* patch)
        {
            mLodRegion[index] = region ? region->getHandle() : 0;
            mLodStride[index] = seenStride(patch);
            // Out of the main view: its stride is the one it was last seen with, not its distance's (the patch's
            // visibility as LLSurfacePatch::updateVisibility left it).
            mLodHidden[index] = patch && !patch->getVisible();
        });
        mLodNoted = true;
    }

    bool Terrain::lodChanged(const LLVector3d& camera, F32 reach) const
    {
        if (!mLodNoted)
        {
            return false;
        }
        bool changed = false;
        forEachPoint(mLodCentre, [&](U32 index, const LLVector3d& point, LLViewerRegion* region, LLSurfacePatch* patch)
        {
            if (changed || !patchReached(region, patch, point, camera, (F64)reach))
            {
                return;
            }
            // Another region holds the point (one arrived or went), or a patch that was out of view at the draw (an
            // old stride, coarse when it was seen from afar) is drawn finer now. A patch in view follows its distance
            // (2 <-> 4 as the camera comes and goes, at LOD factor 1) and one drawn coarser asks for nothing: neither
            // counts.
            changed = (region ? region->getHandle() : 0) != mLodRegion[index] ||
                      (patch && mLodHidden[index] && seenStride(patch) < mLodStride[index]);
        });
        return changed;
    }

    void Terrain::release()
    {
        mValid = false;
        if (mTarget.isComplete())
        {
            mTarget.release();
        }
        mHeights.clear();
        mHeights.shrink_to_fit();
        mLodNoted = false;
    }
}
