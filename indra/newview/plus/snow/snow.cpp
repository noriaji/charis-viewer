/**
 * @file snow.cpp
 * @brief Snow with a real height (research/403), stage 1: the height field
 *        the snow's mesh will be drawn from. Registers with the plus foundation.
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

// Research/403 (the design this follows; its section 9 is the state table the code below keeps, row
// by row). While snow lies (plus/wetlook's cover above 0) this keeps, around the camera:
//   - the snow's map (plus/rain/overhead.cpp: the static opaque world from straight above),
//   - the terrain's heights under it (snowterrain),
//   - the chain of passes over them (snowfield): the cover memory, the base T (the land; with PlusSnowOnObjects the top of
//     what is wide enough to carry snow, a roof, a floor too; made from the snow's map and the terrain's heights), the
//     seeds, the distance field,
//   - every frame, the rings' vertex heights (the ring atlas), the avatars' dents in them (snowdents),
//   - and the snow's mesh drawn from them in the main view's G-buffer pass (renderMesh), after the sky's depth
//     clear (LLDrawPoolWLSky::endDeferredPass) as the first opaque thing.
// PlusSnowHeight (LLRHI_SNOW_HEIGHT=<m> overrides it) sets the height; 0 turns it off.
//
// Per frame, update() (once a frame, through the hook in display()):
//   Disabled  off: no height, PlusSnowAccumulate off, a pass the wet look or the rain needs missing,
//             not in a world. Everything freed at once.
//   Standby   on, no snow for STANDBY_SECONDS (or just started): nothing held.
//   Preparing snow lies: the maps and the chain are made, and while the world around is still arriving
//             (the "settling": after the snow began, a teleport, a crossing into another region, a
//             change of the draw distance) the snow's map is drawn every SETTLE_INTERVAL until two draws
//             in a row held about the same. The mesh is drawn meanwhile whenever the field is the
//             current snow map's (meshInputs().valid).
//   Running   everything is up to date (meshInputs().valid, when the maps hold the rings' reach).
// A map is drawn again when the camera has gone REDRAW_DISTANCE across or REDRAW_HEIGHT up or down; when static
// prims were rebuilt (counted by countRebuild), the land's LOD changed (its patches' strides: watchLod) or a texture
// the map waited for may have been analysed (masked batches left out, overhead::snow::masksWaiting, research/431),
// these REBUILD_SECONDS apart at the least; when a linkset with a spatial bridge in the map changed (a part moved, a
// group of it was built again, it went: countXform, countRebuild, countBridgeKill; one ask a linkset a draw,
// REBUILD_SECONDS after the first: activity(), research/431 sections 8 and 10, which also hides those that keep on
// moving); and every REFRESH_SECONDS. The chain runs after each such draw, after each draw of the rain's map (its
// cover memory) and when land in the box changes.

#include "llviewerprecompiledheaders.h"

#include "plus.h"

#include "snow.h"
#include "snowdents.h"
#include "snowfield.h"
#include "snowterrain.h"
#include "snowtrail.h"

#include "rain/overhead.h"
#include "rain/rain.h"
#include "rain/snowmapjudge.h"
#include "plus/freeze/freeze.h"
#include "skinsss/skinsss.h"
#include "wetlook/wetlook.h"

#include "llagent.h"
#include "llappviewer.h"
#include "llenvironment.h"
#include "llevents.h"
#include "llframetimer.h"
#include "llglstates.h"
#include "llrender.h"
#include "llrhi.h"
#include "llrhirain.h"
#include "llrhiskinsss.h"
#include "llrhisnow.h"
#include "llrhiwetlook.h"
#include "llspatialpartition.h"
#include "llthread.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewerregion.h"
#include "llworld.h"
#include "pipeline.h"

#include <cmath>
#include <cstring>

extern bool gCubeSnapshot;      // llviewerdisplay.cpp: a reflection probe face or mirror is being drawn
extern bool gSnapshot;          // llviewerdisplay.cpp: a snapshot is being drawn

namespace
{
    constexpr char SETTING_ACCUMULATE[] = "PlusSnowAccumulate";
    constexpr char SETTING_HEIGHT[] = "PlusSnowHeight";
    constexpr char SETTING_FOOTPRINTS[] = "PlusSnowFootprints";
    constexpr char SETTING_ON_OBJECTS[] = "PlusSnowOnObjects";
    constexpr char SETTING_VOLUME[] = "PlusSnowVolume";
    constexpr char SETTING_FAR_CLIP[] = "RenderFarClip";

    // Section 9: how long with no snow before everything is freed.
    constexpr F64 STANDBY_SECONDS = 60.0;
    // Section 4.2: when the snow's map is drawn again.
    constexpr F32 REDRAW_DISTANCE = 12.f;       // m
    constexpr F32 REDRAW_HEIGHT = 10.f;         // m
    constexpr F64 REBUILD_SECONDS = 3.0;        // between two draws for rebuilt prims
    constexpr F64 REFRESH_SECONDS = 15.0;       // between two draws at the most
    // Section 9: the settling.
    constexpr F64 SETTLE_INTERVAL = 2.0;
    constexpr F64 SETTLE_LIMIT = 30.0;
    constexpr U32 SETTLE_QUIET_DRAWS = 2;       // draws in a row that held about the same
    constexpr F64 SETTLE_SMALL = 0.01;          // the share of the cull's entries that is "about the same"
    // How often the land is looked over for an edit (s).
    constexpr F64 TERRAIN_POLL_SECONDS = 0.5;
    // After a pass of the chain could not be recorded: no new try for this long (s), longer each time it fails
    // again in a row (a pass that cannot be made at all costs a try every 30 s, not a chain a second).
    constexpr F64 FAILURE_WAIT_SECONDS[3] = { 1.0, 5.0, 30.0 };
    // The snow map is not drawn again within this (s) of its last draw, whatever the reason (a move, a climb,
    // rebuilt prims): a fast flight does not draw it every 0.4 s.
    constexpr F64 REDRAW_MIN_SECONDS = 1.0;
    // A new RenderFarClip starts a settling once it has held this long (s): the perf stats rewrite it all the time.
    constexpr F64 FAR_CLIP_QUIET_SECONDS = 1.0;
    // A frame longer than this (s: a stall) counts as this for the cross-fade.
    constexpr F32 MAX_STEP = 0.25f;
    // The rings' reach (m) and how far into a map it may go: the rain map fades to open sky over its last
    // 8 m, so it holds to 40 m from its centre; the snow's map holds to its edge less the flood's reach (3 m).
    constexpr F32 RING_REACH = (F32)LLRHI::SNOW_RING_CELLS[LLRHI::SNOW_RINGS - 1] * LLRHI::SNOW_TEXEL * (F32)(1u << (LLRHI::SNOW_RINGS - 1)) * 0.5f;
    constexpr F32 RAIN_MAP_TRUSTED = 40.f;
    constexpr F32 SNOW_MAP_TRUSTED = 45.f;
    // How far the camera may be off the snow map's centre before the 1 s floor between draws is dropped: the
    // map's trusted range less the rings' reach, less a margin (m). Further off, the rings reach out of the map.
    constexpr F32 URGENT_OFFSET = SNOW_MAP_TRUSTED - RING_REACH - 3.f;
    // Two chains are not made within this of each other (s): a rain map's draw and a snow map's draw come close.
    constexpr F64 CHAIN_MIN_SECONDS = 1.0;
    // A draw distance change starts a settling only when the smaller of the two values is below this (m): further
    // out than the maps reach (the snow map's half span and the trusted ranges), the world the maps see does not change.
    constexpr F32 FAR_CLIP_MAP_REACH = 70.f;

    enum class Mode
    {
        Disabled,
        Standby,
        Preparing,
        Running,
    };

    // The states the mesh may be drawn in (meshInputs still asks the field to be the current map's).
    bool meshMode(Mode mode)
    {
        return mode == Mode::Running || mode == Mode::Preparing;
    }

    const char* modeName(Mode mode)
    {
        switch (mode)
        {
        case Mode::Disabled: return "disabled";
        case Mode::Standby: return "standby";
        case Mode::Preparing: return "preparing";
        case Mode::Running: return "running";
        }
        return "?";
    }

    // Everything the feature keeps. Made on first use; never destroyed by a static destructor, which would
    // run without a GL context (the targets are freed through release(), on quitting).
    struct State
    {
        plus::snow::Field field;
        plus::snow::Terrain terrain;
        Mode mode = Mode::Disabled;
        U32 frame = U32_MAX;            // gFrameCount when update() last ran
        F64 zero_since = -1.0;          // s: since when no snow lies (-1: snow lies)
        // The snow's map.
        bool postponed = false;         // it was due the frame the rain's map was drawn, and left to the next
        U32 cull_at_draw = 0;
        U32 rebuilds_at_draw = 0;       // countRebuild()'s number at the last draw
        // The land's LOD where the rings reach (Terrain::noteLod at each draw, lodChanged): the last look found it
        // changed since the draw; it has, two looks in a row (looked at every TERRAIN_POLL_SECONDS).
        bool lod_seen = false;
        bool lod_changed = false;
        F64 lod_polled = -1.0e9;
        // The land.
        U32 terrain_signature = 0;
        F64 terrain_polled = 0.0;
        // After a failure.
        F64 chain_retry_at = 0.0;       // no chain before this (the snow map's draws wait for nothing of it)
        F64 chain_done_at = -1.0e9;     // when the last chain was made
        U32 failures = 0;               // chains in a row that could not be made
        // The land has changed and the chain that takes it in has not been made yet (cleared by a chain that was).
        bool terrain_dirty = false;
        U32 pending_signature = 0;      // the land's signature when the chain was started
        // The settling.
        bool settling = false;
        F64 settle_started = 0.0;
        U32 settle_quiet = 0;
        U32 settle_last_cull = 0;
        bool settle_has_last = false;
        // What starts a settling.
        U64 region_handle = 0;
        bool teleporting = false;
        F32 far_clip = 0.f;             // the draw distance the settling was last told of
        F32 far_pending = 0.f;          // a value it has not accepted yet, and since when
        F64 far_pending_since = 0.0;
        // The last chain, for the log.
        U32 chains = 0;
        // The ring pass of this frame's update() left the atlas and the terrain in the layout
        // the mesh samples them in (cleared at the start of each update: a frame it did not is not).
        bool readable = false;
        // The avatars' dents (section 4.6).
        plus::snow::Dents dents;
        // The footprints that stay (research/424), and the ones near the camera handed to this frame's rings.
        plus::snow::Trail trail;
        LLRHI::SnowDent trail_dents[LLRHI::SNOW_TRAIL_MAX];
        // The frame the mesh was drawn in (gFrameCount; U32_MAX: none), and where its top was.
        U32 mesh_frame = U32_MAX;
        LLRHI::SnowTop mesh_top;
    };

    State& state()
    {
        static State* s = new State();
        return *s;
    }

    // Counts the static groups rebuilt (plus::snow::countRebuild), while
    // sCounting: the state is preparing or running with a snow map, whose box (agent x, y of its centre; half its span)
    // is sMapCentre, sMapHalf (update() keeps them).
    U32 sRebuilds = 0;
    bool sCounting = false;
    F32 sMapCentre[2] = {};
    F32 sMapHalf = 0.f;
    bool sQuitting = false;
    // The linksets with a spatial bridge in the snow's map that changed since its last draw, and those that keep on
    // moving (research/431 sections 8 and 10): their asks for a redraw, not the settling's account (sRebuilds), and the
    // runs of their changes (judge::Activity). Made on first use and never destroyed: gObjectList's destruction marks
    // the objects dead (countBridgeKill) after the statics of this file may have gone.
    plus::rain::overhead::judge::Activity<LLUUID>& activity()
    {
        static auto* a = new plus::rain::overhead::judge::Activity<LLUUID>();
        return *a;
    }

    // Research/431 section 10.4: LLRHI_SNOW_NO_ACTIVITY=1 (a debugging switch; unset: on) leaves no linkset hidden as
    // keeping on moving (the asks once a draw stay), to measure on a real machine what that saves.
    bool steppingOn()
    {
        static const bool off = []
        {
            const bool set = LLRHI::envSet("LLRHI_SNOW_NO_ACTIVITY");
            if (set)
            {
                LL_INFOS("Snow") << "Snow: LLRHI_SNOW_NO_ACTIVITY: no linkset hidden as keeping on moving (research/431 section 10.4)" << LL_ENDL;
            }
            return set;
        }();
        return !off;
    }

    // The snow's greatest height (m): the setting PlusSnowHeight; LLRHI_SNOW_HEIGHT, when set, overrides it
    // (0 = off, which safe mode uses).
    F32 height()
    {
        if (LLRHI::sSnowHeightEnv >= 0.f)
        {
            return LLRHI::sSnowHeightEnv;
        }
        static LLCachedControl<F32> setting(gSavedSettings, SETTING_HEIGHT, 0.3f);
        return llclamp((F32)setting, 0.f, 1.f);
    }

    // Research/424: the footprints that stay (the setting PlusSnowFootprints; LLRHI_SNOW_TRAIL=0 turns them off,
    // which safe mode uses).
    bool footprints()
    {
        static const bool allowed = LLRHI::envDefaultOn("LLRHI_SNOW_TRAIL");
        static LLCachedControl<bool> setting(gSavedSettings, SETTING_FOOTPRINTS, false);
        return allowed && setting;
    }

    // Whether the snow lies on what stands on the land too (roofs, floors, tables): the setting PlusSnowOnObjects, off by
    // default (research/429 section 5.4, M2: T is then the land alone; the snow on what stands there is the wet look's).
    bool onObjects()
    {
        static LLCachedControl<bool> setting(gSavedSettings, SETTING_ON_OBJECTS, false);
        return setting;
    }

    // Whether the snow's rings are drawn as columns by rays (research/430), not as the mesh's cells: the setting PlusSnowVolume, on
    // by default (LLRHI_SNOW_RAY overrides it: 0 the mesh, 1..4 the columns).
    bool volumeOn()
    {
        static LLCachedControl<bool> setting(gSavedSettings, SETTING_VOLUME, true);
        return setting;
    }

    // LLRHI_SNOW_TRAIL_PLANT and LLRHI_SNOW_TRAIL_RELEASE, in mm/s (50 to 5000): the speeds that plant and release a
    // foot (snowtrail.h), to tune on a machine; unset, the defaults.
    void setTrailSpeeds(plus::snow::Trail& trail)
    {
        U64 plant = 0;
        U64 release = 0;
        LLRHI::envNumber("LLRHI_SNOW_TRAIL_PLANT", 50, 5000, plant);
        LLRHI::envNumber("LLRHI_SNOW_TRAIL_RELEASE", 50, 5000, release);
        trail.setSpeeds((F32)plant * 0.001f, (F32)release * 0.001f);
        if (plant > 0 || release > 0)
        {
            LL_INFOS("Snow") << "Snow: footprints: a foot stands under " << trail.plantSpeed() << " m/s and leaves over " << trail.releaseSpeed()
                             << " m/s (from the environment)" << LL_ENDL;
        }
    }

    F32 landAt(F32 x, F32 y)
    {
        return LLWorld::getInstance()->resolveLandHeightAgent(LLVector3(x, y, 0.f));
    }

    bool accumulates()
    {
        static LLCachedControl<bool> accumulate(gSavedSettings, SETTING_ACCUMULATE, true);
        return accumulate;
    }

    F32 farClip()
    {
        static LLCachedControl<F32> far_clip(gSavedSettings, SETTING_FAR_CLIP, 256.f);
        return far_clip;
    }

    bool passesInstalled()
    {
        return LLRHI::sSnowCover && LLRHI::sSnowBase && LLRHI::sSnowSeed && LLRHI::sSnowFlood && LLRHI::sSnowDistance && LLRHI::sSnowBake && LLRHI::sSnowRing &&
               LLRHI::sWetLook && LLRHI::sWetLookCompute && LLRHI::sWetLookWriteBack && LLRHI::sRain && LLRHI::sSkinSss;
    }

    // Section 9, "Disabled": the conditions all there.
    bool enabled()
    {
        return height() > 0.f && !sQuitting && accumulates() && passesInstalled() && gAgent.getRegion();
    }

    void releaseAll(State& s)
    {
        s.field.release();
        s.terrain.release();
        plus::rain::overhead::snow::release();
        s.postponed = false;
        s.settling = false;
        s.settle_quiet = 0;
        s.settle_has_last = false;
        s.chain_retry_at = 0.0;
        s.chain_done_at = -1.0e9;
        s.terrain_signature = 0;
        s.terrain_dirty = false;
        s.lod_seen = false;
        s.lod_changed = false;
        s.lod_polled = -1.0e9;
        s.failures = 0;
        s.chains = 0;
        s.dents.clear();
        s.trail.clear();
        s.mesh_frame = U32_MAX;
        sCounting = false;
        activity().clear();
    }

    void setMode(State& s, Mode mode, const char* why)
    {
        if (s.mode != mode)
        {
            LL_INFOS("Snow") << "Snow: " << modeName(s.mode) << " -> " << modeName(mode) << " (" << why << ")" << LL_ENDL;
            s.mode = mode;
        }
    }

    // Section 9, "settling": the world around is arriving; the snow's map is drawn often until it holds
    // still. A running state goes back to preparing.
    void beginSettle(State& s, F64 now, const char* why)
    {
        if (!s.settling)
        {
            s.settle_started = now;     // while one is going on, the 30 s limit counts from its first cause
        }
        s.settling = true;
        s.settle_quiet = 0;
        s.settle_has_last = false;
        if (s.mode == Mode::Running)
        {
            setMode(s, Mode::Preparing, why);
        }
        else
        {
            LL_INFOS("Snow") << "Snow: settling (" << why << ")" << LL_ENDL;
        }
    }

    // What starts a settling beside the snow beginning (that one is in update()): the teleport's end, a
    // crossing into another region (told by the region's handle, not its address), the draw distance.
    void watchTriggers(State& s, F64 now)
    {
        LLViewerRegion* region = gAgent.getRegion();
        const U64 handle = region ? region->getHandle() : 0;
        if (handle != s.region_handle)
        {
            const bool crossed = s.region_handle != 0 && handle != 0;
            s.region_handle = handle;
            if (crossed)
            {
                beginSettle(s, now, "another region");
            }
        }
        const bool teleporting = gAgent.getTeleportState() != LLAgent::TELEPORT_NONE;
        if (s.teleporting && !teleporting)
        {
            beginSettle(s, now, "teleport arrived");
        }
        s.teleporting = teleporting;
        const F32 far_clip = farClip();
        if (s.far_clip == 0.f)
        {
            s.far_clip = far_clip;      // the first value is not a change
            s.far_pending = far_clip;
        }
        else if (far_clip == s.far_clip)
        {
            s.far_pending = far_clip;
        }
        else if (far_clip != s.far_pending)
        {
            s.far_pending = far_clip;   // a new value: it must hold for a while first
            s.far_pending_since = now;
        }
        else if (now - s.far_pending_since >= FAR_CLIP_QUIET_SECONDS)
        {
            const F32 nearer = llmin(s.far_clip, far_clip);
            s.far_clip = far_clip;
            if (nearer < FAR_CLIP_MAP_REACH)
            {
                beginSettle(s, now, "draw distance changed");
            }
        }
    }

    // Section 4.2: is the snow's map due.
    bool snowMapDue(const State& s, const plus::rain::overhead::View& snow, const LLVector3d& camera, F64 now)
    {
        if (!snow.valid)
        {
            return true;
        }
        const F64 age = now - snow.drawn_at;
        const F64 dx = camera.mdV[VX] - snow.top_centre.mdV[VX];
        const F64 dy = camera.mdV[VY] - snow.top_centre.mdV[VY];
        if (std::fmax(std::fabs(dx), std::fabs(dy)) > (F64)URGENT_OFFSET)
        {
            return true;        // the rings would reach out of the map: no floor (the check mapsHoldRings makes)
        }
        if (age < REDRAW_MIN_SECONDS)
        {
            return false;       // a move, a climb, rebuilt prims or the refresh: not within a second of the last draw
        }
        if (dx * dx + dy * dy > (F64)(REDRAW_DISTANCE * REDRAW_DISTANCE) || std::fabs(camera.mdV[VZ] - snow.camera_z) > (F64)REDRAW_HEIGHT)
        {
            return true;
        }
        if (s.settling)
        {
            return age >= SETTLE_INTERVAL;
        }
        // Masked batches left out for a texture not analysed at the draw, and an analysis since (research/431).
        const bool masks_waiting = plus::rain::overhead::snow::masksWaiting(snow);
        // Linksets with a spatial bridge that changed: REBUILD_SECONDS after the first ask (research/431 section 8).
        return ((sRebuilds != s.rebuilds_at_draw || s.lod_changed || masks_waiting) && age >= REBUILD_SECONDS) ||
               activity().due(now, REBUILD_SECONDS) || age >= REFRESH_SECONDS;
    }

    // After a draw of the snow's map: the settling's account.
    void noteDraw(State& s, const plus::rain::overhead::View& snow, F64 now)
    {
        const U32 rebuilt = sRebuilds - s.rebuilds_at_draw;
        s.rebuilds_at_draw = sRebuilds;
        s.cull_at_draw = snow.cull_count;
        // The land's LOD the map was drawn with (not a part of the settling's account: the patches' strides change
        // as the camera moves and turns, not as the world arrives).
        s.terrain.noteLod(snow.top_centre);
        s.lod_seen = false;
        s.lod_changed = false;
        s.lod_polled = now;
        if (!s.settling)
        {
            return;
        }
        if (s.settle_has_last)
        {
            const F64 base = (F64)llmax(snow.cull_count, 1u);
            const F64 change = std::fabs((F64)snow.cull_count - (F64)s.settle_last_cull);
            s.settle_quiet = (change < SETTLE_SMALL * base && (F64)rebuilt < SETTLE_SMALL * base) ? s.settle_quiet + 1 : 0;
        }
        s.settle_has_last = true;
        s.settle_last_cull = snow.cull_count;
        // The cover memory wants two draws of the rain's map beside this one: asked for as often.
        plus::rain::overhead::requestRainRedraw();
        if (s.settle_quiet >= SETTLE_QUIET_DRAWS || now - s.settle_started >= SETTLE_LIMIT)
        {
            LL_INFOS("Snow") << "Snow: settled after " << (S32)(now - s.settle_started) << " s (" << snow.cull_count << " cull entries)" << LL_ENDL;
            s.settling = false;
            s.settle_quiet = 0;
            s.settle_has_last = false;
        }
    }

    // Whether the land's LOD where the rings reach has changed since the map was drawn (polled, not every frame): a
    // patch reaching into the rings' square around the camera, out of the main view at the draw (its stride an old
    // one), now drawn finer (1 and 2 as one; Terrain::lodChanged; research/403 section 14). A patch in view at the
    // draw, one drawn coarser, one coming into or going out of reach: no change. The heights do not change then, so signature()
    // does not see it; countRebuild does not either (the land's groups are mostly rebuilt in postSort's loop of
    // the drawables, not where it counts).
    // A change counts once two looks in a row (TERRAIN_POLL_SECONDS apart) found one: a patch that changes for a
    // moment and comes back does not draw the map again.
    void watchLod(State& s, const plus::rain::overhead::View& snow, const LLVector3d& camera, F64 now)
    {
        if (!snow.valid || s.lod_changed || now - s.lod_polled < TERRAIN_POLL_SECONDS)
        {
            return;
        }
        s.lod_polled = now;
        const bool differs = s.terrain.lodChanged(camera, RING_REACH);
        s.lod_changed = differs && s.lod_seen;
        s.lod_seen = differs;
    }

    // Whether the land in the box has changed since it was read (polled, not every frame).
    bool terrainChanged(State& s, F64 now)
    {
        if (!s.terrain.valid())
        {
            return false;
        }
        if (now - s.terrain_polled < TERRAIN_POLL_SECONDS)
        {
            return s.terrain_dirty;
        }
        s.terrain_polled = now;
        if (s.terrain.signature(s.terrain.centre()) != s.terrain_signature)
        {
            s.terrain_dirty = true;     // kept until a chain that takes it in has been made
        }
        return s.terrain_dirty;
    }

    bool sameBox(const LLVector3d& a, const LLVector3d& b)
    {
        return std::fabs(a.mdV[VX] - b.mdV[VX]) < 0.5 && std::fabs(a.mdV[VY] - b.mdV[VY]) < 0.5;
    }

    // A chain that could not be made: the wait before the next try grows while it keeps failing.
    bool chainFailed(State& s, F64 now)
    {
        s.chain_retry_at = now + FAILURE_WAIT_SECONDS[llmin(s.failures, 2u)];
        ++s.failures;
        return false;
    }

    // The chain over the maps as they are now. False when it was not made (a wait before the next try).
    bool runChain(State& s, const plus::rain::overhead::View& rain, const plus::rain::overhead::View& snow, bool terrain_stale, F64 now)
    {
        const bool terrain_needed = !s.terrain.valid() || terrain_stale || !sameBox(s.terrain.centre(), snow.top_centre);
        // A wait of the targets' own (plus::RetryWait) that is not over: nothing is read or made, and it is not a
        // failure of ours.
        if (s.field.waiting() || (terrain_needed && s.terrain.waiting()))
        {
            return false;
        }
        if (terrain_needed)
        {
            if (!s.terrain.update(snow.top_centre))
            {
                return chainFailed(s, now);
            }
            // The signature is written once the chain has been made: a chain that fails leaves it, and the
            // land's change, to be found again.
            s.pending_signature = s.terrain.signature(s.terrain.centre());
            s.terrain_dirty = true;
        }
        const F32 water = LLEnvironment::instance().getWaterHeight();
        plus::snow::Field::BaseSource source;
        source.terrain_redrawn = terrain_needed;
        source.objects = onObjects();
        if (!s.field.rebuild(rain, snow, s.terrain, water, source))
        {
            return chainFailed(s, now);
        }
        if (s.terrain_dirty)
        {
            s.terrain_signature = s.pending_signature;
        }
        s.terrain_polled = now;
        s.terrain_dirty = false;
        s.failures = 0;
        s.chain_done_at = now;
        ++s.chains;
        LL_DEBUGS("Snow") << "Snow: chain " << s.chains << " (snow map " << snow.generation << ", rain map " << rain.generation << ")" << LL_ENDL;
        return true;
    }

    // Section 9, the check of the rings' reach: the camera's horizontal place in each map.
    bool mapsHoldRings(const plus::rain::overhead::View& rain, const plus::rain::overhead::View& snow)
    {
        const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
        const LLRHI::SnowBox rain_box = plus::rain::overhead::boxOf(rain);
        const LLRHI::SnowBox snow_box = plus::rain::overhead::boxOf(snow);
        const F32 rain_off = llmax(std::fabs(camera.mV[VX] - rain_box.centre[0]), std::fabs(camera.mV[VY] - rain_box.centre[1]));
        const F32 snow_off = llmax(std::fabs(camera.mV[VX] - snow_box.centre[0]), std::fabs(camera.mV[VY] - snow_box.centre[1]));
        return rain_off + RING_REACH <= RAIN_MAP_TRUSTED && snow_off + RING_REACH <= SNOW_MAP_TRUSTED;
    }

    U32 viewMode()
    {
        U64 mode = 0;
        LLRHI::envNumber("LLRHI_SNOW_VIEW", 0, LLRHI::SNOW_VIEW_COUNT, mode);   // 0 off, 1..SNOW_VIEW_COUNT the kinds in order
        return (U32)mode;
    }

    // The window's corner the view takes (px).
    constexpr U32 VIEW_SIZE = 512;

    void init()
    {
        // The height is PlusSnowHeight (LLRHI_SNOW_HEIGHT overrides it); LLRHI_SNOW_VIEW picks a debug view.
        // Drawn from the <plus> hooks in display() (llviewerdisplay.cpp).
        if (LLRHI::sSnowHeightEnvRefused)
        {
            LL_WARNS("Snow") << "LLRHI_SNOW_HEIGHT is not a number (digits and one point, 0 to 1 m): not used" << LL_ENDL;
        }
        // The app quitting (LLApp's "quitting", main thread, before cleanup()): the targets are freed while
        // the renderer is still there (the state is never destroyed, so nothing else would free them).
        LLEventPumps::instance().obtain("LLApp").listen("PlusSnow", [](const LLSD& event)
        {
            if (event["status"].asString() == "quitting" && on_main_thread())
            {
                sQuitting = true;
                State& s = state();
                releaseAll(s);
                s.mode = Mode::Disabled;
            }
            return false;
        });
    }

    plus::FeatureRegistration sRegistration({ "snow", &init, {} });
}

namespace
{
    // Whether what lies about agent (x, y) by (extent_x, extent_y) on either side reaches into the snow's map's box.
    bool insideMapBox(F32 x, F32 y, F32 extent_x, F32 extent_y)
    {
        return std::fabs(x - sMapCentre[0]) <= sMapHalf + extent_x && std::fabs(y - sMapCentre[1]) <= sMapHalf + extent_y;
    }

    // The root of a linkset's own spatial bridge (PARTITION_BRIDGE: not an attachment's, a HUD's or an animated
    // object's; an avatar's bridge moves every frame and leaves at the first test) whose extents reach into the box,
    // else null.
    LLViewerObject* bridgeRootInBox(LLSpatialBridge& bridge)
    {
        if (bridge.mPartitionType != LLViewerRegion::PARTITION_BRIDGE)
        {
            return nullptr;
        }
        LLViewerObject* root = bridge.mDrawable ? bridge.mDrawable->getVObj() : nullptr;
        if (!root)
        {
            return nullptr;
        }
        const LLVector4a* extents = static_cast<LLDrawable&>(bridge).getSpatialExtents();   // agent, min and max
        const F32* low = extents[0].getF32ptr();
        const F32* high = extents[1].getF32ptr();
        return insideMapBox(0.5f * (low[VX] + high[VX]), 0.5f * (low[VY] + high[VY]), 0.5f * (high[VX] - low[VX]),
                            0.5f * (high[VY] - low[VY])) ? root : nullptr;
    }

    // A change of a linkset's own spatial bridge in the box, a part's move (part: the one whose transform changed) or
    // a build of a group of it (part null) (research/431 sections 9 and 10.2): noted in activity(), and an ask where
    // judge::bridgeChangeAsks says so, once an interval. In the order of the costs: one hidden as moving whose root or
    // changed part still moves leaves at once (neither noted nor asked: it stays hidden, and a train that runs for
    // long does not turn stepping, so that it asks when it stops); one that asked already, and one hidden as
    // stepping, are noted and leave before the walk over its parts.
    void countBridgeChange(LLSpatialBridge& bridge, const LLViewerObject* part)
    {
        LLViewerObject* root = bridgeRootInBox(bridge);
        if (!root || root->isDead())
        {
            return;
        }
        namespace judge = plus::rain::overhead::judge;
        const LLUUID& id = root->getID();
        const bool hidden = plus::rain::overhead::snow::hiddenAtDraw(id);
        if (hidden && (judge::objectMoves(*root) || (part && judge::objectMoves(*part))))
        {
            return;
        }
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (activity().note(id, part != nullptr, now))
        {
            return;
        }
        const bool stepping = activity().stepping(id);
        if (stepping)
        {
            return;
        }
        if (judge::bridgeChangeAsks(stepping, judge::linksetOf(*root), hidden))
        {
            activity().ask(id, now);
        }
    }
}

namespace plus::snow
{
    namespace overhead = plus::rain::overhead;

    void countRebuild(LLSpatialGroup* group)
    {
        if (!sCounting || !group)
        {
            return;     // off: the one test
        }
        // A build of geometry of a prim group (avatars, attachments and the HUD are not in the snow's map, the land is
        // watched by its own signatures: its heights and its LOD), by whichever pass builds it first: the sun's
        // shadow passes build many groups before the main camera's postSort sees them, so they count too. Not a probe
        // face's (it builds nothing). The snow's own map draw (in update(), between sCounting's clear and its set) is
        // not counted.
        if (!group->hasState(LLSpatialGroup::GEOM_DIRTY) || group->isDead() || gCubeSnapshot)
        {
            return;
        }
        LLSpatialPartition* partition = group->getSpatialPartition();
        if (!partition)
        {
            return;
        }
        if (LLSpatialBridge* bridge = partition->asBridge())
        {
            countBridgeChange(*bridge, nullptr);    // a linkset's own bridge (research/431: in the map unless it moves)
            return;
        }
        if (partition->mPartitionType != LLViewerRegion::PARTITION_VOLUME)
        {
            return;
        }
        // Inside the snow's map (its box, the group's extent beside it; a static group's bounds are in agent space).
        const LLVector4a* bounds = group->getBounds();
        const F32* centre = bounds[0].getF32ptr();
        const F32* extent = bounds[1].getF32ptr();
        if (insideMapBox(centre[VX], centre[VY], extent[VX], extent[VY]))
        {
            ++sRebuilds;
        }
    }

    void countXform(LLDrawable* drawable, const LLVector3& old_position, const LLVector3& new_position,
                    const LLQuaternion& old_rotation, const LLQuaternion& new_rotation, const LLVector3& old_scale,
                    const LLVector3& new_scale)
    {
        if (!sCounting || !drawable || drawable->isAvatar())
        {
            return;     // off: the one test (an avatar: no part of what it sits on)
        }
        namespace judge = plus::rain::overhead::judge;
        // The linkset's own bridge first (an attachment's, an avatar's leave here: pointers only), then the change.
        LLSpatialBridge* bridge = judge::rootBridge(*drawable);
        if (!bridge || bridge->mPartitionType != LLViewerRegion::PARTITION_BRIDGE ||
            !judge::partMoved(old_position, new_position, old_rotation, new_rotation, old_scale, new_scale))
        {
            return;
        }
        countBridgeChange(*bridge, drawable->getVObj());
    }

    void countBridgeKill(LLSpatialBridge* bridge)
    {
        if (!sCounting || !bridge)
        {
            return;     // off: the one test
        }
        // The root is being marked dead (LLViewerObject::markDead): only its id is read.
        const LLViewerObject* root = bridgeRootInBox(*bridge);
        if (!root)
        {
            return;
        }
        const LLUUID& id = root->getID();
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (!activity().note(id, false, now) &&
            plus::rain::overhead::judge::bridgeKillAsks(activity().stepping(id), plus::rain::overhead::snow::hiddenAtDraw(id)))
        {
            activity().ask(id, now);
        }
    }

    namespace
    {
    // The main view's G-buffer pass while it marks: plus/skinsss's GBufferScope marks only that pass (the main
    // camera into the main G-buffer: not a probe face, a mirror, the water's reflection, an impostor, a shadow or
    // the HUD), and the mesh's pixels are told by the mark (SnowMarkScope below holds then).
    // Neither in the wireframe view nor with the land's render type off (the snow lies on the land).
    bool meshPass(const LLCamera& camera)
    {
        return LLRHI::sSnowMesh && meshMode(state().mode) && plus::skinsss::detail::sMarking && &camera == LLViewerCamera::getInstance() &&
               !gUseWireframe && gPipeline.hasRenderType(LLPipeline::RENDER_TYPE_TERRAIN);
    }

    // Research/421: the far shell stands from SHELL_NEAR m (horizontal, from the camera) to the draw distance, at most
    // SHELL_FAR_MAX (a depth step is coarser than the thinnest layer past about 600 m; the approval of 2026-11-27 in
    // research/421), and not at all when the draw distance does not pass SHELL_NEAR. The shell knows nothing of roofs and
    // floors, so it may not stand where the paint does: the paint reads the rain's map for them (overhead::lookup, MAP_RAIN;
    // the snow's map is drawn into the same box: 96 m square about a centre up to REDRAW_DISTANCE from the camera), which
    // it trusts to 40 m from the centre (a box's side) and fades out over 8 m more. On a diagonal that is 48 m x sqrt 2 =
    // 67.9 m from the centre, 79.9 m from the camera: SHELL_NEAR leaves 0.1 m. The stage that reads the map's distance
    // field brings it in.
    constexpr F32 SHELL_NEAR = 80.f;
    constexpr F32 SHELL_FAR_MAX = 600.f;
    constexpr F32 SHELL_LEAST_SLOPE = 0.0005f;      // the shell's thinnest layer is this x the distance (the shader's shellLeast)

    bool shellOn()
    {
        static const bool allowed = LLRHI::envDefaultOn("LLRHI_SNOW_FAR");
        return allowed;
    }

    // The shell's range; false when it has none (the draw distance is not past the near edge).
    bool shellRange(F32& near_m, F32& far_m)
    {
        near_m = SHELL_NEAR;
        far_m = llmin(farClip(), SHELL_FAR_MAX);
        return far_m > near_m;
    }
    }

    bool shellWanted(const LLCamera& camera, F32& near_m, F32& far_m, F32& cull_m, MeshInputs& inputs)
    {
        if (!shellOn() || !meshPass(camera) || !shellRange(near_m, far_m))
        {
            return false;
        }
        // The inputs renderMesh needs (while the maps are not there it draws nothing, so nothing is gathered), and a layer.
        inputs = meshInputs();
        const F32 depth = inputs.height * inputs.cover;
        if (!inputs.valid || !inputs.readable || !(depth > 0.f))
        {
            return false;
        }
        // Further than this (3D), every vertex is under the thinnest layer. No cap by the draw distance: the shell's end is
        // horizontal (its shader's reach), and the depth to a patch at a horizontal reach under far_m may pass far_m.
        cull_m = depth / SHELL_LEAST_SLOPE;
        return true;
    }

    void renderMesh(const LLCamera& camera, const MeshInputs* given, const LLRHI::SnowShellPacket* shell, U32 shell_count)
    {
        if (!meshPass(camera))
        {
            return;     // off, not ready, or not that pass: the first two tests while the snow is off
        }
        const MeshInputs inputs = given ? *given : meshInputs();
        if (!inputs.valid || !inputs.readable)
        {
            return;
        }
        State& s = state();
        LLRHI::SnowMeshPass pass;
        pass.top.atlas = inputs.atlas;
        pass.top.base = inputs.base;
        pass.top.base_box = inputs.base_box;
        for (U32 r = 0; r < LLRHI::SNOW_RINGS; ++r)
        {
            pass.top.rings[r].origin[0] = inputs.ring_origin[r][0];
            pass.top.rings[r].origin[1] = inputs.ring_origin[r][1];
            pass.top.rings[r].cell = inputs.ring_cell[r];
        }
        // The camera's matrices, loaded for this frame's scene (its jitter too).
        const glm::mat4 view = get_current_modelview();
        const glm::mat4 projection = get_current_projection();
        const glm::mat4 view_proj = projection * view;
        memcpy(pass.view, glm::value_ptr(view), sizeof(pass.view));
        memcpy(pass.view_proj, glm::value_ptr(view_proj), sizeof(pass.view_proj));
        pass.world_offset[0] = s.field.worldOffset()[0];
        pass.world_offset[1] = s.field.worldOffset()[1];
        pass.objects = s.field.baseObjects();
        pass.volume = volumeOn();
        pass.height = inputs.height;
        pass.cover = inputs.cover;
        pass.camera[0] = camera.getOrigin().mV[VX];
        pass.camera[1] = camera.getOrigin().mV[VY];
        if (shell_count && shell && shellOn() && shellRange(pass.shell_near, pass.shell_far))
        {
            pass.shell = shell;
            pass.shell_count = shell_count;
        }

        gGL.flush();
        LLRHI::gpuMark("snow mesh");
        {
            // The mesh's state (its pipeline takes the depth, stencil and cull state from GL's): in front of
            // what is drawn after it, both sides, its own mark.
            LLGLDepthTest depth(GL_TRUE, GL_TRUE, GL_LEQUAL);
            LLGLDisable cull(GL_CULL_FACE);
            LLGLDisable blend(GL_BLEND);
            const plus::skinsss::SnowMarkScope mark;
            if (mark.holds() && LLRHI::sSnowMesh(pass))
            {
                s.mesh_frame = gFrameCount;
                s.mesh_top = pass.top;
            }
        }
        LLRHI::gpuMark("gbuffer");      // the GPU ms line: back to the G-buffer's segment
    }

    bool drawnTop(LLRHI::SnowTop& top)
    {
        const State& s = state();
        if (s.mesh_frame != gFrameCount)
        {
            return false;
        }
        top = s.mesh_top;
        return true;
    }

    void update(LLCamera& camera)
    {
        if (gCubeSnapshot || gSnapshot)
        {
            return;     // a snapshot's tiles and probe faces take what is there: nothing changes, nothing is freed
        }
        State& s = state();
        if (s.frame == gFrameCount)
        {
            return;     // a second call in the frame
        }
        s.frame = gFrameCount;
        s.readable = false;
        sCounting = false;
        if (!enabled())
        {
            if (s.mode != Mode::Disabled)
            {
                releaseAll(s);
                setMode(s, Mode::Disabled, "off");
            }
            return;
        }

        if (!footprints() && !s.trail.empty())
        {
            s.trail.clear();    // the setting is off: nothing is kept
        }
        const F64 now = LLFrameTimer::getElapsedSeconds();
        const F32 cover = plus::wetlook::snowCover();
        if (s.mode == Mode::Disabled)
        {
            setMode(s, Mode::Standby, "on");
            s.zero_since = now;
            s.region_handle = 0;
            s.far_clip = 0.f;
        }
        if (cover > 0.f)
        {
            s.zero_since = -1.0;
        }
        else if (s.zero_since < 0.0)
        {
            s.zero_since = now;
        }
        if (s.mode == Mode::Standby)
        {
            if (cover <= 0.f)
            {
                return;
            }
            setMode(s, Mode::Preparing, "snow lies");
            beginSettle(s, now, "snow began");
        }
        else if (cover <= 0.f && now - s.zero_since >= STANDBY_SECONDS)
        {
            releaseAll(s);
            setMode(s, Mode::Standby, "no snow");
            return;
        }

        // From here the state is preparing or running.
        watchTriggers(s, now);
        s.field.advance(llclamp(gFrameIntervalSeconds.value(), 0.f, MAX_STEP));

        const plus::rain::overhead::View rain = plus::rain::overhead::rainView();
        plus::rain::overhead::View snow = plus::rain::overhead::snow::view();
        const LLVector3d camera_global = gAgent.getPosGlobalFromAgent(camera.getOrigin());

        // The snow's map: not in the frame the rain's was drawn in (once; the rain's does not come again
        // at once, so it is not left out twice).
        watchLod(s, snow, camera_global, now);
        const bool due = snowMapDue(s, snow, camera_global, now);
        if (!due)
        {
            s.postponed = false;        // nothing waits for the rain's map any more
        }
        else
        {
            if (rain.valid && rain.drawn_frame == gFrameCount && !s.postponed)
            {
                s.postponed = true;
            }
            else
            {
                s.postponed = false;
                // Those that keep on moving hidden as stepping, from this draw (research/431 section 10).
                const std::vector<LLUUID> stepping = steppingOn() ? activity().steppingAtDraw(now) : std::vector<LLUUID>();
                if (plus::rain::overhead::snow::draw(camera, stepping))
                {
                    activity().drawn(stepping, now);
                    snow = plus::rain::overhead::snow::view();
                    noteDraw(s, snow, now);
                }
            }
        }

        // The chain: a new map of the snow's, a new draw of the rain's (the cover memory), land that changed, or
        // PlusSnowOnObjects turned (T made again with what stands on the land, or without it).
        // What calls for it stays (the generations differ, the land is dirty), so a chain held back for its floor
        // or its wait is made when they are over. A new snow map is never held back for the floor (its draws
        // have one already, except when the camera is far off: then the field must follow at once, or the rings
        // would read a map the field was not made from); the rain map's draws and the land are.
        if (rain.valid && snow.valid && now >= s.chain_retry_at)
        {
            const bool terrain_stale = terrainChanged(s, now);
            const bool snow_new = snow.generation != s.field.snowGeneration();
            const bool objects_turned = onObjects() != s.field.baseObjects();
            const bool floor_over = now - s.chain_done_at >= CHAIN_MIN_SECONDS;
            if (snow_new || objects_turned || (floor_over && (terrain_stale || !s.terrain.valid() || rain.generation != s.field.rainGeneration())))
            {
                runChain(s, rain, snow, terrain_stale, now);
            }
        }

        // A target the field lost (a device loss): everything of it goes and the chain makes it again.
        if (s.field.allocated() && !s.field.intact())
        {
            s.field.release();
            if (s.mode == Mode::Running)
            {
                setMode(s, Mode::Preparing, "targets lost");
            }
        }
        // The rebuilt groups are counted inside the snow's map.
        if (snow.valid)
        {
            const LLRHI::SnowBox box = plus::rain::overhead::boxOf(snow);
            sMapCentre[0] = box.centre[0];
            sMapCentre[1] = box.centre[1];
            sMapHalf = box.half;
            sCounting = true;
        }
        // The rings, every frame the field is there, with the avatars' dents. Their textures are left readable for
        // the mesh while the backend can draw it.
        if (s.field.hasField())
        {
            RingInput input;
            input.camera = camera_global;
            input.height = height();
            input.cover = cover;
            input.readable = LLRHI::sSnowMesh != nullptr;
            if (s.terrain.valid())
            {
                input.dent_count = s.dents.update(camera.getOrigin(), now);
                input.dents = s.dents.dents();
                if (footprints())
                {
                    const LLVector3d frame_global = gAgent.getPosGlobalFromAgent(LLVector3::zero);
                    const F64 frame[2] = { frame_global.mdV[VX], frame_global.mdV[VY] };
                    static const bool speeds_set = (setTrailSpeeds(s.trail), true);
                    (void)speeds_set;
                    if (plus::freeze::isFrozen())
                    {
                        s.trail.hold(now);      // the world stands still: no fill, no new prints, no gap after
                    }
                    else
                    {
                        s.trail.tick(now, input.height, cover, plus::rain::snowLevel());
                        s.trail.feed(input.dents, s.dents.owners(), input.dent_count, s.dents.chosen(), now, frame, input.height, cover, landAt);
                    }
                    input.trail_count = s.trail.gather(camera.getOrigin().mV[VX], camera.getOrigin().mV[VY], frame, s.trail_dents);
                    input.trail = s.trail_dents;
                    input.trail_fill = s.trail.fill();
                }
            }
            s.readable = s.field.drawRings(input) && input.readable;
        }

        if (s.mode == Mode::Preparing && !s.settling && snow.valid && rain.valid && s.field.hasAtlas() &&
            s.field.snowGeneration() == snow.generation)
        {
            setMode(s, Mode::Running, "ready");
        }
    }

    MeshInputs meshInputs()
    {
        MeshInputs out;
        State& s = state();
        // Running, or preparing (the settling after the snow began, a teleport, a crossing: the snow's map is drawn
        // again every SETTLE_INTERVAL, and the field follows each draw): drawn whenever the field is the current
        // map's, hidden only while the maps, the land or the field's generation do not hold (below).
        if (!meshMode(s.mode))
        {
            return out;
        }
        const overhead::View rain = overhead::rainView();
        const overhead::View snow = overhead::snow::view();
        if (!rain.valid || !snow.valid || !s.field.baseTexture() || !s.field.hasAtlas() || s.field.snowGeneration() != snow.generation ||
            !sameBox(s.field.baseCentre(), snow.top_centre) || !mapsHoldRings(rain, snow))
        {
            return out;
        }
        out.valid = true;
        out.readable = s.readable;
        out.atlas = s.field.atlasTexture();
        out.base = s.field.baseTexture();
        out.base_box = overhead::boxOf(snow);       // the field's base is in the snow map's box (checked above)
        const LLRHI::SnowRingPass::Ring* rings = s.field.rings();
        for (U32 r = 0; r < LLRHI::SNOW_RINGS; ++r)
        {
            out.ring_origin[r][0] = rings[r].origin[0];
            out.ring_origin[r][1] = rings[r].origin[1];
            out.ring_cell[r] = rings[r].cell;
        }
        out.height = height();
        out.cover = plus::wetlook::snowCover();
        return out;
    }

    void renderView()
    {
        static const U32 mode = viewMode();
        if (!mode || !LLRHI::sSnowView || gCubeSnapshot || gSnapshot)
        {
            return;     // off: the one test
        }
        State& s = state();
        if (s.mode != Mode::Preparing && s.mode != Mode::Running)
        {
            return;
        }
        LLRHI::SnowViewPass pass;
        switch (mode)
        {
        case 1:
            pass.texture = overhead::snow::view().depth_texture;
            pass.kind = LLRHI::SNOW_VIEW_MAP;
            pass.scale = 1.f;
            break;
        case 2:
            pass.texture = s.field.seedTexture();
            pass.kind = LLRHI::SNOW_VIEW_SEEDS;
            break;
        case 3:
            pass.texture = s.field.distanceTexture();
            pass.kind = LLRHI::SNOW_VIEW_DISTANCE;
            pass.scale = 1.5f;
            break;
        case 4:
            pass.texture = s.field.coverTexture();
            pass.kind = LLRHI::SNOW_VIEW_COVER;
            break;
        case 6:
            pass.texture = s.field.baseTexture();
            pass.kind = LLRHI::SNOW_VIEW_BASE;
            pass.scale = 1.f;
            break;
        case 7:
            pass.texture = s.field.distanceTexture();
            pass.kind = LLRHI::SNOW_VIEW_LAND_DISTANCE;
            pass.scale = 0.5f;
            break;
        default:
            pass.texture = s.field.hasAtlas() ? s.field.atlasTexture() : 0;
            pass.kind = LLRHI::SNOW_VIEW_ATLAS;
            pass.scale = llmax(height(), 0.01f);
            break;
        }
        if (!pass.texture)
        {
            return;
        }
        pass.corner_size = VIEW_SIZE;
        LLRHI::gpuMark("snow view");
        LLRHI::sSnowView(pass);     // on the bound target, as the present pass drew
        LLRHI::gpuMark("ui");       // the GPU ms line: back to the segment the frame was in
    }
}
