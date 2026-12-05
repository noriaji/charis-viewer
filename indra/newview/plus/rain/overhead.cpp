/**
 * @file overhead.cpp
 * @brief Rain: the overhead depth map around the camera, drawn through the
 *        official shadow caster path (research/120 section 8). Also the snow's
 *        own map of the static world (research/403 section 4.2).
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

// The world around the camera seen from straight above, orthographic, as a
// depth map: where it holds a surface well above a point, that point is
// under a roof. The rain pass reads it for each drop and splash, the wet
// look for each pixel (llrhirain.h).
//
// What is in it: the static world the sun's shadows take (prims, meshes,
// terrain, Linden trees, alpha-masked and blended prims as their shadows
// are), drawn by LLPipeline::renderShadow() as a fifth shadow camera. Not
// avatars, animesh nor attachments: they move, and an avatar would keep the
// ground under it dry (the attachments are hidden for the pass the way
// mouselook hides them). Not grass and not water (water stops no rain;
// splashes find the water's surface in the scene's depth). Moving prims are
// in it as they stood when it was drawn.
//
// Its box: SPAN metres square around the camera (snapped to whole texel
// steps, so a redraw does not move the soft edges), from ABOVE metres over
// the camera down DEPTH metres. A skybox far overhead is above the box and
// does not count as a roof over the ground.
//
// Drawn again when the camera has moved REDRAW_DISTANCE across or
// REDRAW_HEIGHT up or down since, or REFRESH_SECONDS have passed (objects
// that rezzed or moved). Not for snapshots (they keep the frame's map) nor
// reflection probes. The culling state is the unused water camera's
// (LLViewerCamera::CAMERA_WATER0: the PBR pipeline draws no water
// reflection), so no other camera's is touched.
//
// The snow's map (research/403 section 4.2; plus/snow) is a second map of the
// same box, drawn the same way but of the static opaque world only: prims,
// meshes and terrain that stop nothing but a roof's rain, not trees, alpha,
// glass. A masked surface goes in only where every texture it reads is wholly
// opaque (research/431: no alpha under 208 of 255 as the analysis found, or an
// alpha read as one): a roof whose 32-bit texture holds 255 all over, which the
// viewer draws masked by itself, or one a material masks. One whose alpha lies
// between 208 and 254 all over is drawn blended, not masked, and stays out. Not
// what moves either: a linkset a part of which is physical or has a velocity or
// a spin when the map is drawn (a car; a windmill's blade, and with it its
// linkset: the root's bridge), as well as the attachments, is hidden for the
// pass, so that a car that drove by leaves no heap of snow in its shape, and
// so is one that kept on moving without a velocity (a sign a timer turns, a
// prim animation, a clock: research/431 section 8, plus/snow's judge::Activity);
// a house whose scripted door once moved stays in it, though its linkset keeps
// a spatial bridge for good (plus/snow draws the map again when a part of such
// a linkset moves, a group of it is built again or it goes: countXform,
// countRebuild, countBridgeKill). plus/snow decides when to draw it (its
// signature of the cull, section 4.2), through snow::draw; this file draws it
// and keeps what the readers need (View). The decisions on plain values are in
// snowmapjudge.h.

#include "llviewerprecompiledheaders.h"

#include "overhead.h"
#include "snowmapjudge.h"
#include "plus/plus.h"

#include "llagent.h"
#include "llappviewer.h"
#include "llcharacter.h"
#include "lldrawable.h"
#include "llframetimer.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llrhi.h"
#include "llrhisnow.h"
#include "llspatialpartition.h"
#include "llviewercamera.h"
#include "llviewertexture.h"
#include "llviewerjointattachment.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llvoavatar.h"
#include "pipeline.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

extern bool gCubeSnapshot;      // llviewerdisplay.cpp: a reflection probe face or mirror is being drawn

namespace
{
    namespace judge = plus::rain::overhead::judge;

    static_assert(judge::FORMAT_RED == GL_RED && judge::FORMAT_ALPHA == GL_ALPHA && judge::FORMAT_LUMINANCE == GL_LUMINANCE,
                  "the judge's one channel formats are GL's");

    // The box (m) and the map's resolution: 9.4 cm texels.
    constexpr F32 SPAN = 96.f;
    constexpr U32 RESOLUTION = 1024;
    constexpr F32 ABOVE = 80.f;
    constexpr F32 DEPTH = 200.f;
    // llrhisnow.h's maps are these boxes.
    static_assert(SPAN == LLRHI::SNOW_MAP_SPAN && RESOLUTION == LLRHI::SNOW_MAP_RESOLUTION && DEPTH == LLRHI::SNOW_MAP_RANGE,
                  "the snow's passes read the maps as these boxes");
    // The box's centre moves in steps of whole texels (32 of them, 3 m).
    constexpr F32 SNAP = SPAN / (F32)RESOLUTION * 32.f;
    // When it is drawn again (m, s).
    constexpr F32 REDRAW_DISTANCE = 12.f;
    constexpr F32 REDRAW_HEIGHT = 10.f;
    constexpr F64 REFRESH_SECONDS = 4.0;
    // A surface covers a point only when this much above it (m): a texel's
    // slope on a roof, the roof itself under its own rain. The map fades to
    // open sky over EDGE_FADE before its edge. Points of a surface are looked
    // up NORMAL_OFFSET out along their normal (a wall beside a roof's edge
    // takes the rain, a wall under the eaves does not).
    constexpr F32 COVER_BIAS = 0.3f;
    constexpr F32 EDGE_FADE = 8.f;
    constexpr F32 NORMAL_OFFSET = 0.2f;

    enum MapKind : U32
    {
        MAP_RAIN = 0,
        MAP_SNOW = 1,
        MAP_COUNT
    };

    struct Map
    {
        LLRenderTarget target;
        bool valid = false;
        LLVector3d top_centre;      // global: the box's centre (x, y) at its top (z)
        F64 camera_z = 0.0;         // global: the camera's height when it was drawn
        F64 drawn_at = 0.0;         // s (LLFrameTimer::getElapsedSeconds)
        U32 generation = 0;         // counts the draws (0: none yet)
        U32 drawn_frame = U32_MAX;  // gFrameCount when drawn
        U32 cull_count = 0;         // what the cull held in the box when it was drawn
        F32 draw_seconds = 0.f;     // CPU s the draw took
        U32 masks_pending = 0;      // the snow's: masked batches left out for a texture not analysed yet
        U32 alpha_generation = 0;   // the snow's: the analyses' generation just before it was drawn
        U32 mask_stalls = 0;        // the snow's: draws in a row that left as many waiting or more (judge::maskStalls)
        std::vector<LLUUID> hidden_roots;   // the snow's: the roots of the linksets hidden as moving, sorted
        plus::RetryWait retry;      // after the target could not be made (VRAM full)
    };

    // The snow's map's masked batches while it is drawn (research/431; main thread): the count of those taken as
    // opaque and of those left out for a texture not analysed yet.
    struct SnowMasks
    {
        bool on = false;
        U32 taken = 0;
        U32 pending = 0;
    };
    SnowMasks sSnowMasks;

    // Up for the snow's map's draw (draw below), down however it leaves; its counts start from 0.
    class SnowMaskScope
    {
    public:
        explicit SnowMaskScope(bool on)
        {
            sSnowMasks = SnowMasks();
            sSnowMasks.on = on;
        }

        ~SnowMaskScope()
        {
            sSnowMasks.on = false;
        }

        SnowMaskScope(const SnowMaskScope&) = delete;
        SnowMaskScope& operator=(const SnowMaskScope&) = delete;
    };

    // A texture as the snow's map reads its alpha (judge::textureAlpha on what the texture and its image say).
    judge::Alpha textureAlpha(const LLViewerTexture* texture)
    {
        const LLImageGL* image = texture ? texture->getGLTexture() : nullptr;
        judge::Texture read;
        if (image)
        {
            const U32 parts = image->getAlphaParts();
            read.image = true;
            read.missing = texture->isMissingAsset();
            read.components = image->getComponents();
            read.format = image->getPrimaryFormat();
            read.analyses = image->plusAnalysesAlpha();
            read.analysed = (parts & LLImageGL::ALPHA_PARTS_VALID) != 0;
            read.clear_parts = (parts & (LLImageGL::ALPHA_PARTS_VALID - 1)) != 0;
        }
        return judge::textureAlpha(read);
    }

    // Made on first use; never destroyed by a static destructor, which would
    // run without a GL context.
    Map& theMap(MapKind kind)
    {
        static Map* maps = new Map[MAP_COUNT];
        return maps[kind];
    }

    const char* mapName(MapKind kind)
    {
        return kind == MAP_RAIN ? "Rain" : "Snow";
    }

    F64 snapped(F64 x)
    {
        return std::floor(x / SNAP + 0.5) * SNAP;
    }

    glm::mat4 mapProjection()
    {
        const F32 half = SPAN * 0.5f;
        return glm::ortho(-half, half, -half, half, 0.f, DEPTH);
    }

    // Agent coordinates -> the box's eye space: world axes, the eye at the
    // top of its centre looking down (-z).
    glm::mat4 mapView(const LLVector3& top_centre_agent)
    {
        return glm::translate(glm::mat4(1.f), -glm::vec3(top_centre_agent.mV[VX], top_centre_agent.mV[VY], top_centre_agent.mV[VZ]));
    }

    bool due(const Map& map, const LLVector3d& camera)
    {
        if (!map.valid || !map.target.isComplete())
        {
            return true;
        }
        const F64 dx = camera.mdV[VX] - map.top_centre.mdV[VX];
        const F64 dy = camera.mdV[VY] - map.top_centre.mdV[VY];
        return dx * dx + dy * dy > (F64)(REDRAW_DISTANCE * REDRAW_DISTANCE) ||
               std::fabs(camera.mdV[VZ] - map.camera_z) > (F64)REDRAW_HEIGHT ||
               LLFrameTimer::getElapsedSeconds() - map.drawn_at > REFRESH_SECONDS;
    }

    // The linksets a part of which moves now (judge::objectMoves), and every
    // avatar's attachments, out of the cull while it lives (mDrawableType 0:
    // the way mouselook hides your own,
    // LLViewerJointAttachment::setAttachmentVisibility); then each gets back
    // the type it had. A bridge is saved once: one that is hidden already is
    // not saved again, or the second restore would hide it for good. Not for
    // the rain's map, which has the moving prims as they stood (moving_too
    // false: the attachments only).
    class HiddenBridges
    {
    public:
        // stepping: the roots of the linksets to hide as stepping too (with moving_too; plus/snow's judge::Activity).
        HiddenBridges(bool moving_too, const std::vector<LLUUID>& stepping)
        {
            hideAttachments();
            if (moving_too)
            {
                hideMoving();
                hideStepping(stepping);
            }
        }

        ~HiddenBridges()
        {
            for (const auto& saved : mSaved)
            {
                saved.first->mDrawableType = saved.second;
            }
        }

        HiddenBridges(const HiddenBridges&) = delete;
        HiddenBridges& operator=(const HiddenBridges&) = delete;

        // The bridges of the linksets that move now hidden (not the attachments'), and those hidden as stepping.
        U32 movingCount() const { return mMoving; }
        U32 steppingCount() const { return mStepping; }

        // Their roots' ids, sorted (plus/snow asks whether a linkset that changes was hidden: snow::hiddenAtDraw).
        std::vector<LLUUID> takeMovingRoots()
        {
            std::sort(mMovingRoots.begin(), mMovingRoots.end());
            return std::move(mMovingRoots);
        }

    private:
        // True when it was hidden now (not already).
        bool hide(LLSpatialBridge* bridge)
        {
            if (!bridge || bridge->mDrawableType == 0)
            {
                return false;
            }
            mSaved.emplace_back(bridge, bridge->mDrawableType);
            bridge->mDrawableType = 0;
            return true;
        }

        void hideAttachments()
        {
            for (LLCharacter* character : LLCharacter::sInstances)
            {
                LLVOAvatar* avatar = (LLVOAvatar*)character;
                if (!avatar || avatar->isDead())
                {
                    continue;
                }
                for (const auto& point : avatar->mAttachmentPoints)
                {
                    LLViewerJointAttachment* attachment = point.second;
                    if (!attachment)
                    {
                        continue;
                    }
                    for (LLPointer<LLViewerObject>& object : attachment->mAttachedObjects)
                    {
                        if (object.isNull() || object->mDrawable.isNull())
                        {
                            continue;
                        }
                        hide(object->mDrawable->getSpatialBridge());
                    }
                }
            }
        }

        // A linkset a part of which moves now (judge::objectMoves on every part, a child too: a windmill's blade
        // that spins; the bridge hidden is its root's, judge::rootBridge: a child's drawable has none). An avatar
        // sitting on it is no volume and no part (judge::linksetOf leaves it out too). Not one that merely has a
        // spatial bridge: a linkset any part of which moved once, a scripted door, an edit, keeps it for good
        // (LLDrawable::makeActive: "linked set will now NEVER become static"), and a house with a door would lose
        // its roof's snow. A house with a weathervane that spins does, as it did in vk-main (research/431). One that
        // moves without a velocity (llSetPos steps) is in the map where it stood when it was drawn. Once for the
        // map's draw (a redraw is seconds apart at the least), not every frame.
        void hideMoving()
        {
            const S32 count = gObjectList.getNumObjects();
            for (S32 i = 0; i < count; ++i)
            {
                LLViewerObject* object = gObjectList.getObject(i);
                if (!object || object->mDrawable.isNull() || object->getPCode() != LL_PCODE_VOLUME ||
                    !judge::objectMoves(*object))
                {
                    continue;
                }
                LLSpatialBridge* bridge = judge::rootBridge(*object->mDrawable);
                if (!hide(bridge))
                {
                    continue;       // none (a static linkset is drawn as it stands), or hidden already
                }
                ++mMoving;
                const LLViewerObject* root = bridge->mDrawable ? bridge->mDrawable->getVObj() : nullptr;
                if (root)
                {
                    mMovingRoots.push_back(root->getID());
                }
            }
        }

        // The linksets plus/snow found to keep on moving (research/431 section 10), by their roots' ids: those still
        // there, and not hidden already as moving now.
        void hideStepping(const std::vector<LLUUID>& stepping)
        {
            for (const LLUUID& id : stepping)
            {
                LLViewerObject* object = gObjectList.findObject(id);
                if (object && !object->isDead() && object->mDrawable.notNull() && hide(judge::rootBridge(*object->mDrawable)))
                {
                    ++mStepping;
                }
            }
        }

        std::vector<std::pair<LLSpatialBridge*, U32>> mSaved;
        U32 mMoving = 0;
        U32 mStepping = 0;
        std::vector<LLUUID> mMovingRoots;
    };

    // The render types the shadow caster path may take for the map: the rain's keep the casters of the
    // sun's shadows (the static world, trees, what is alpha masked or blended); the snow's only the
    // opaque ones, which a snow drift can lie on (no tree, glass or masked leaf, no blended roof). The
    // emissive masked materials are opaque (their alpha is the glow; the sun's shadow takes them whole). The
    // masked ones are culled, but only the batches whose texture is wholly opaque are drawn, as opaque
    // (snow::maskOpaque, LLPipeline::drawNativeShadowCasters): no leaf or lace.
    void andMapRenderTypes(MapKind kind)
    {
        if (kind == MAP_RAIN)
        {
            gPipeline.andRenderTypeMask(LLPipeline::RENDER_TYPE_SIMPLE,
                                        LLPipeline::RENDER_TYPE_ALPHA,
                                        LLPipeline::RENDER_TYPE_ALPHA_PRE_WATER,
                                        LLPipeline::RENDER_TYPE_ALPHA_POST_WATER,
                                        LLPipeline::RENDER_TYPE_GLTF_PBR,
                                        LLPipeline::RENDER_TYPE_FULLBRIGHT,
                                        LLPipeline::RENDER_TYPE_BUMP,
                                        LLPipeline::RENDER_TYPE_VOLUME,
                                        LLPipeline::RENDER_TYPE_TREE,
                                        LLPipeline::RENDER_TYPE_TERRAIN,
                                        LLPipeline::RENDER_TYPE_PASS_ALPHA,
                                        LLPipeline::RENDER_TYPE_PASS_ALPHA_MASK,
                                        LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK,
                                        LLPipeline::RENDER_TYPE_PASS_SIMPLE,
                                        LLPipeline::RENDER_TYPE_PASS_BUMP,
                                        LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT,
                                        LLPipeline::RENDER_TYPE_PASS_SHINY,
                                        LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_SHINY,
                                        LLPipeline::RENDER_TYPE_PASS_MATERIAL,
                                        LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA,
                                        LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_MASK,
                                        LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_EMISSIVE,
                                        LLPipeline::RENDER_TYPE_PASS_SPECMAP,
                                        LLPipeline::RENDER_TYPE_PASS_SPECMAP_BLEND,
                                        LLPipeline::RENDER_TYPE_PASS_SPECMAP_MASK,
                                        LLPipeline::RENDER_TYPE_PASS_SPECMAP_EMISSIVE,
                                        LLPipeline::RENDER_TYPE_PASS_NORMMAP,
                                        LLPipeline::RENDER_TYPE_PASS_NORMMAP_BLEND,
                                        LLPipeline::RENDER_TYPE_PASS_NORMMAP_MASK,
                                        LLPipeline::RENDER_TYPE_PASS_NORMMAP_EMISSIVE,
                                        LLPipeline::RENDER_TYPE_PASS_NORMSPEC,
                                        LLPipeline::RENDER_TYPE_PASS_NORMSPEC_BLEND,
                                        LLPipeline::RENDER_TYPE_PASS_NORMSPEC_MASK,
                                        LLPipeline::RENDER_TYPE_PASS_NORMSPEC_EMISSIVE,
                                        LLPipeline::RENDER_TYPE_PASS_GLTF_PBR,
                                        LLPipeline::RENDER_TYPE_PASS_GLTF_PBR_ALPHA_MASK,
                                        LLPipeline::END_RENDER_TYPES);
            return;
        }
        gPipeline.andRenderTypeMask(LLPipeline::RENDER_TYPE_SIMPLE,
                                    LLPipeline::RENDER_TYPE_GLTF_PBR,
                                    LLPipeline::RENDER_TYPE_FULLBRIGHT,
                                    LLPipeline::RENDER_TYPE_BUMP,
                                    LLPipeline::RENDER_TYPE_VOLUME,
                                    LLPipeline::RENDER_TYPE_TERRAIN,
                                    LLPipeline::RENDER_TYPE_PASS_SIMPLE,
                                    LLPipeline::RENDER_TYPE_PASS_BUMP,
                                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT,
                                    LLPipeline::RENDER_TYPE_PASS_SHINY,
                                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_SHINY,
                                    LLPipeline::RENDER_TYPE_PASS_MATERIAL,
                                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_EMISSIVE,
                                    LLPipeline::RENDER_TYPE_PASS_SPECMAP,
                                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_EMISSIVE,
                                    LLPipeline::RENDER_TYPE_PASS_NORMMAP,
                                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_EMISSIVE,
                                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC,
                                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_EMISSIVE,
                                    LLPipeline::RENDER_TYPE_PASS_GLTF_PBR,
                                    LLPipeline::RENDER_TYPE_PASS_ALPHA_MASK,
                                    LLPipeline::RENDER_TYPE_PASS_FULLBRIGHT_ALPHA_MASK,
                                    LLPipeline::RENDER_TYPE_PASS_MATERIAL_ALPHA_MASK,
                                    LLPipeline::RENDER_TYPE_PASS_SPECMAP_MASK,
                                    LLPipeline::RENDER_TYPE_PASS_NORMMAP_MASK,
                                    LLPipeline::RENDER_TYPE_PASS_NORMSPEC_MASK,
                                    LLPipeline::END_RENDER_TYPES);
    }

    bool draw(MapKind kind, LLCamera& camera, const LLVector3d& camera_global, const std::vector<LLUUID>& stepping)
    {
        Map& map = theMap(kind);
        if (!map.target.isComplete())
        {
            if (!map.retry.due())
            {
                return false;   // it could not be made a moment ago: not again every frame
            }
            if (!map.target.allocate(RESOLUTION, RESOLUTION, 0, true))
            {
                map.target.release();
                map.retry.failed();
                LL_WARNS_ONCE("Rain") << mapName(kind) << ": no overhead map at " << RESOLUTION << "x" << RESOLUTION << LL_ENDL;
                return false;
            }
            map.retry.succeeded();
            LL_INFOS("Rain") << mapName(kind) << ": overhead map " << RESOLUTION << "x" << RESOLUTION << ", " << SPAN << " m across" << LL_ENDL;
        }

        LLTimer timer;
        const LLVector3d top_centre(snapped(camera_global.mdV[VX]), snapped(camera_global.mdV[VY]), camera_global.mdV[VZ] + ABOVE);
        const LLVector3 top_agent = gAgent.getPosAgentFromGlobal(top_centre);
        const glm::mat4 view = mapView(top_agent);
        const glm::mat4 proj = mapProjection();

        // The main view's state, as generateSunShadow leaves it for what follows.
        const glm::mat4 saved_view = get_current_modelview();
        const glm::mat4 saved_proj = get_current_projection();
        const glm::mat4 saved_last_view = get_last_modelview();
        const glm::mat4 saved_last_proj = get_last_projection();
        S32 saved_viewport[4];
        memcpy(saved_viewport, gGLViewport, sizeof(saved_viewport));
        const LLViewerCamera::eCameraID saved_camera = LLViewerCamera::sCurCameraID;

        LLCamera map_camera = camera;
        map_camera.setFar(DEPTH);
        map_camera.setOriginAndLookAt(top_agent, LLVector3(0.f, 1.f, 0.f), top_agent - LLVector3(0.f, 0.f, 1.f));

        LLRHI::gpuMark(kind == MAP_RAIN ? "rainmap" : "snowmap");
        set_current_modelview(view);
        set_current_projection(proj);
        map.target.bindTarget();
        map.target.getViewport(gGLViewport);
        map.target.clear();
        LLViewerCamera::updateFrustumPlanes(map_camera, false, false, true);
        LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_WATER0;

        gPipeline.pushRenderTypeMask();
        andMapRenderTypes(kind);
        gGL.setColorMask(false, false);
        U32 culled = 0;
        U32 moving = 0;
        U32 stepping_hidden = 0;
        std::vector<LLUUID> moving_roots;
        // Before the cull: an analysis while it is drawn counts as one after the draw (masksWaiting).
        const U32 alpha_generation = LLImageGL::plusAlphaGeneration();
        SnowMasks masks;
        {
            HiddenBridges hidden(kind == MAP_SNOW, stepping);
            SnowMaskScope mask_scope(kind == MAP_SNOW);
            moving = hidden.movingCount();
            stepping_hidden = hidden.steppingCount();
            moving_roots = hidden.takeMovingRoots();
            static LLCullResult result;
            gPipeline.renderShadow(view, proj, map_camera, result, false);
            culled = result.getVisibleGroupsSize() + result.getDrawableGroupsSize() + result.getVisibleListSize() +
                     result.getVisibleBridgeSize();
            masks = sSnowMasks;
        }
        gGL.setColorMask(true, true);
        gPipeline.popRenderTypeMask();
        map.target.flush();

        LLViewerCamera::sCurCameraID = saved_camera;
        memcpy(gGLViewport, saved_viewport, sizeof(saved_viewport));
        set_current_modelview(saved_view);
        set_current_projection(saved_proj);
        set_last_modelview(saved_last_view);
        set_last_projection(saved_last_proj);
        LLRHI::gpuMark("shadow");   // the GPU ms line: back to the segment it interrupted

        map.valid = true;
        map.top_centre = top_centre;
        map.camera_z = camera_global.mdV[VZ];
        map.drawn_at = LLFrameTimer::getElapsedSeconds();
        map.drawn_frame = gFrameCount;
        map.cull_count = culled;
        map.draw_seconds = (F32)timer.getElapsedTimeF64();
        map.mask_stalls = judge::maskStalls(map.mask_stalls, map.masks_pending, masks.pending);
        map.masks_pending = masks.pending;
        map.alpha_generation = alpha_generation;
        map.hidden_roots = std::move(moving_roots);
        if (++map.generation == 0)
        {
            map.generation = 1;     // 0 is "never drawn"
        }
        if (kind == MAP_SNOW)
        {
            // What the snow's map costs on the main thread (research/403 section 6): the first few draws, then rarely.
            static U32 sLogged = 0;
            if (sLogged++ < 5 || sLogged % 50 == 0)
            {
                LL_INFOS("Snow") << "Snow map " << map.generation << ": " << (S32)(map.draw_seconds * 1000.f) << " ms on the main thread, "
                                 << culled << " cull entries, " << moving << " moving prims left out, " << stepping_hidden
                                 << " linksets left out that keep on moving, " << masks.taken
                                 << " masked batches taken as opaque (" << masks.pending << " waiting for their texture)" << LL_ENDL;
            }
        }
        return true;
    }

    void releaseMap(MapKind kind)
    {
        Map& map = theMap(kind);
        map.valid = false;
        map.masks_pending = 0;
        map.mask_stalls = 0;
        map.hidden_roots.clear();
        if (map.target.isComplete())
        {
            map.target.release();
            LL_INFOS("Rain") << mapName(kind) << ": overhead map released" << LL_ENDL;
        }
    }

    plus::rain::overhead::View viewOf(MapKind kind)
    {
        plus::rain::overhead::View out;
        const Map& map = theMap(kind);
        if (!map.valid || !map.target.isComplete() || !map.target.getDepth())
        {
            return out;
        }
        out.valid = true;
        out.depth_texture = map.target.getDepth();
        out.top_centre = map.top_centre;
        out.camera_z = map.camera_z;
        out.generation = map.generation;
        out.drawn_frame = map.drawn_frame;
        out.drawn_at = map.drawn_at;
        out.cull_count = map.cull_count;
        out.draw_seconds = map.draw_seconds;
        out.masks_pending = map.masks_pending;
        out.alpha_generation = map.alpha_generation;
        out.mask_stalls = map.mask_stalls;
        return out;
    }
}

namespace plus::rain::overhead
{
    void update(LLCamera& camera)
    {
        if (gCubeSnapshot)
        {
            return;
        }
        const LLVector3d camera_global = gAgent.getPosGlobalFromAgent(camera.getOrigin());
        if (due(theMap(MAP_RAIN), camera_global))
        {
            draw(MAP_RAIN, camera, camera_global, {});
        }
    }

    void release()
    {
        releaseMap(MAP_RAIN);
    }

    LLRHI::RainOverhead lookup(const glm::mat4& to_agent, const LLVector2& rain_slope)
    {
        LLRHI::RainOverhead out;
        const Map& map = theMap(MAP_RAIN);
        if (!map.valid || !map.target.isComplete() || !map.target.getDepth())
        {
            return out;
        }
        // Where the box is now in agent coordinates (the agent frame moves between regions).
        const glm::mat4 to_map = mapProjection() * mapView(gAgent.getPosAgentFromGlobal(map.top_centre)) * to_agent;
        memcpy(out.to_map, glm::value_ptr(to_map), sizeof(out.to_map));
        out.depth_texture = map.target.getDepth();
        out.cover_bias = COVER_BIAS * 2.f / DEPTH;
        out.edge = EDGE_FADE * 2.f / SPAN;
        out.normal_offset = NORMAL_OFFSET;
        // Slanted rain that reaches a point fell from upwind of it.
        out.rain_shift[0] = -rain_slope.mV[VX] * 2.f / SPAN;
        out.rain_shift[1] = -rain_slope.mV[VY] * 2.f / SPAN;
        return out;
    }

    View rainView()
    {
        return viewOf(MAP_RAIN);
    }

    void requestRainRedraw()
    {
        theMap(MAP_RAIN).drawn_at = 0.0;    // update(): older than REFRESH_SECONDS
    }

    LLRHI::SnowBox boxOf(const View& view)
    {
        LLRHI::SnowBox out;
        const LLVector3 top = gAgent.getPosAgentFromGlobal(view.top_centre);
        out.centre[0] = top.mV[VX];
        out.centre[1] = top.mV[VY];
        out.top = top.mV[VZ];
        out.half = SPAN * 0.5f;
        return out;
    }

    namespace snow
    {
        bool draw(LLCamera& camera, const std::vector<LLUUID>& stepping)
        {
            if (gCubeSnapshot)
            {
                return false;
            }
            return ::draw(MAP_SNOW, camera, gAgent.getPosGlobalFromAgent(camera.getOrigin()), stepping);
        }

        void release()
        {
            releaseMap(MAP_SNOW);
        }

        View view()
        {
            return viewOf(MAP_SNOW);
        }

        bool maskPass()
        {
            return sSnowMasks.on;
        }

        bool maskOpaque(const LLDrawInfo& info)
        {
            // As LLRenderPass::pushBatch reads them: a list of textures indexed per vertex, else the one.
            judge::MaskTextures textures;
            if (info.mTextureList.size() > 1)
            {
                for (const LLPointer<LLViewerTexture>& texture : info.mTextureList)
                {
                    textures.add(textureAlpha(texture.get()));
                }
            }
            else
            {
                textures.add(textureAlpha(info.mTexture.get()));
            }
            switch (judge::maskVerdict(info.mAlphaMaskCutoff, textures))
            {
            case judge::Mask::TAKEN:
                ++sSnowMasks.taken;
                return true;
            case judge::Mask::WAITING:
                ++sSnowMasks.pending;
                return false;
            case judge::Mask::LEFT_OUT:
                break;      // a texture with clear or partly clear parts (a leaf, a lace), or a cutoff that leaves some out
            }
            return false;
        }

        bool masksWaiting(const View& view)
        {
            return judge::masksWaiting(view.valid, view.masks_pending, view.mask_stalls, view.alpha_generation,
                                       LLImageGL::plusAlphaGeneration());
        }

        bool hiddenAtDraw(const LLUUID& root)
        {
            const std::vector<LLUUID>& roots = theMap(MAP_SNOW).hidden_roots;
            return std::binary_search(roots.begin(), roots.end(), root);
        }
    }
}
