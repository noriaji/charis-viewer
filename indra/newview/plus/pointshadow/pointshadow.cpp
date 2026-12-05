/**
 * @file pointshadow.cpp
 * @brief Shadows for the nearest point lights (PlusPointShadows, research/188
 *        in the sl-viewer repository).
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

#include "plus.h"

#include "pointshadow.h"

#include "llappviewer.h"
#include "llcamera.h"
#include "llcontrol.h"
#include "lldrawable.h"
#include "llframetimer.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llrendertarget.h"
#include "llrhigl.h"
#include "llshadermgr.h"
#include "llspatialpartition.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "pipeline.h"

#include "glm/gtc/matrix_transform.hpp"

#include <cmath>
#include <cstring>
#include <memory>

extern bool gCubeSnapshot;

namespace plus::pointshadow
{
namespace
{
    constexpr char SETTING_SLOTS[] = "PlusPointShadows";
    constexpr char SETTING_RES[] = "PlusPointShadowRes";
    constexpr char SETTING_NEAR[] = "PlusPointShadowNear";

    // A face is 92 degrees wide: the seams of the cube overlap by one degree
    // each side, room for the filter's taps at the edge.
    constexpr F32 FACE_FOV_DEGREES = 92.f;
    constexpr F32 NEAR_MIN = 0.1f;
    constexpr F32 NEAR_MAX = 2.f;
    constexpr F32 FADE_IN_PER_SECOND = 2.f;     // a light new to a slot fades its shadow in over half a second
    constexpr F32 FADE_OUT_PER_SECOND = 2.f;    // and out over half a second when it loses the slot
    constexpr U32 ENABLED_SLOTS = 2;            // slots in use until the maps are kept between frames (S3); MAX_SLOTS is the room made
    constexpr F64 RETRY_FIRST_SECONDS = 5.0;    // after a map could not be made: the next try; each failure doubles the wait ...
    constexpr F64 RETRY_MAX_SECONDS = 60.0;     // ... up to this
    constexpr F64 IDLE_FREE_SECONDS = 10.0;     // no light has a slot for this long: the maps (up to 192 MB at 8 x 1024) go back
    constexpr F64 REPORT_SECONDS = 10.0;        // between two lines of the log while on
    constexpr F32 KEEP_BONUS = 1.5f;            // a light that has a slot beats a rival by this much (no flapping)
    constexpr F32 INSIDE_BONUS = 4.f;           // the camera inside a light's reach: it lights what is around us

    struct Slot
    {
        LLPointer<LLDrawable> drawable;         // the light's drawable; null: the slot is free
        F32 center[3] = { 0.f, 0.f, 0.f };
        F32 size = 0.f;
        F32 fade = 0.f;
        F32 near_clip = 0.4f;
        bool live = false;
        F32 tex[FACES * 16] = {};               // agent space -> the face's texture space, column-major
        std::unique_ptr<LLRenderTarget> faces[FACES];
    };

    Slot sSlots[MAX_SLOTS];
    U32 sRes = 0;                               // the face size the maps have (0: none made)
    bool sAllocFailed = false;                  // a map could not be made: no slots until sFailedAt + sRetrySeconds
    bool sProgramsReady = false;
    bool sAnyLive = false;                      // some slot is live (written by generate(), read by the lighting pass)
    F64 sFailedAt = 0.0;                        // when a map could not be made
    F64 sRetrySeconds = RETRY_FIRST_SECONDS;    // the wait before the next try: doubled at each failure, back to the first when a slot is drawn
    U32 sFailCount = 0;                         // failures since the maps were last drawn (the log says it; the warning is given once)
    bool sWarned = false;
    F64 sIdleSince = 0.0;                       // when the last slot was freed (0: a light holds one)
    F64 sLastReport = 0.0;
    LitLight sLit[MAX_SLOTS];                   // the lighting pass's queue (main thread, one frame)
    U32 sLitCount = 0;

    U32 resSetting()
    {
        static LLCachedControl<S32> res(gSavedSettings, SETTING_RES, 512);
        const S32 value = res;
        return value <= 384 ? 256u : value <= 768 ? 512u : 1024u;
    }

    F32 nearSetting()
    {
        static LLCachedControl<F32> near_clip(gSavedSettings, SETTING_NEAR, 0.4f);
        const F32 value = near_clip;
        return std::isfinite(value) ? llclamp(value, NEAR_MIN, NEAR_MAX) : 0.4f;
    }

    void freeFaces(Slot& slot)
    {
        for (auto& face : slot.faces)
        {
            if (face)
            {
                face->release();
                face.reset();
            }
        }
    }

    void clearSlot(Slot& slot)
    {
        slot.drawable = static_cast<LLDrawable*>(nullptr);
        slot.live = false;
        slot.fade = 0.f;
    }

    // The six maps of a slot, made when it is first used (or the size changed).
    bool ensureFaces(Slot& slot, U32 res)
    {
        for (U32 f = 0; f < FACES; ++f)
        {
            if (slot.faces[f])
            {
                continue;
            }
            std::unique_ptr<LLRenderTarget> face(new LLRenderTarget());
            if (!face->allocate(res, res, 0, true))
            {
                if (!sWarned)
                {
                    sWarned = true;
                    LL_WARNS("PlusPointShadow") << "a point light shadow map of " << res << " x " << res
                                                << " could not be made: point light shadows pause and are tried again (the log line every 10 s says how often)" << LL_ENDL;
                }
                return false;
            }
            // As the projector maps in allocateShadowBuffer: the same filter, clamp and compared reads.
            gGL.getTexUnit(0)->bind(face.get(), true);
            gGL.getTexUnit(0)->setTextureFilteringOption(LLTexUnit::TFO_ANISOTROPIC);
            gGL.getTexUnit(0)->setTextureAddressMode(LLTexUnit::TAM_CLAMP);
            LLRHI::texParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            LLRHI::texParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
            gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);   // allocateShadowBuffer runs between frames; this runs inside one
            slot.faces[f] = std::move(face);
        }
        return true;
    }

    void freeAll()
    {
        for (Slot& slot : sSlots)
        {
            clearSlot(slot);
            freeFaces(slot);
        }
        sRes = 0;
        sAnyLive = false;
    }

    // A line every REPORT_SECONDS while on: why a light has no shadow.
    void report(U32 drawn_slots, U32 want, U32 res, U32 candidates)
    {
        const F64 now = LLTimer::getTotalSeconds();
        if (now - sLastReport < REPORT_SECONDS)
        {
            return;
        }
        sLastReport = now;
        std::string failure;
        if (sAllocFailed || sFailCount > 0)
        {
            failure = ", maps could not be made " + std::to_string(sFailCount) + " time(s) since the last drawn slot, next try in " +
                      std::to_string((S32)llmax(0.0, sFailedAt + sRetrySeconds - now)) + " s";
        }
        LL_INFOS("PlusPointShadow") << "slots " << drawn_slots << " of " << want << " (faces " << drawn_slots * FACES << ", "
                                    << res << " px), candidates " << candidates << failure << LL_ENDL;
    }

    // The nearest the light's casters and receivers are cut at: the setting, and never inside the light's own prim.
    F32 nearFor(const Candidate& c, F32 near_setting)
    {
        return llmax(near_setting, c.owner_radius + 0.05f);
    }

    // A light with a near this big has no room for its reach (the face's near would pass 0.4 of its far): it is
    // not shadowed (a prim that big around its light would otherwise be its own caster).
    bool fits(const Candidate& c, F32 near_setting)
    {
        return c.size >= nearFor(c, near_setting) * 2.5f;
    }

    // The one place a light is put in a slot (a new light and a fading one): where it is, how far it reaches, its near.
    // False: it does not fit (the slot keeps what it had, which fitted).
    bool place(Slot& slot, const Candidate& c, F32 near_setting)
    {
        if (!fits(c, near_setting))
        {
            return false;
        }
        memcpy(slot.center, c.center, sizeof(slot.center));
        slot.size = c.size;
        slot.near_clip = nearFor(c, near_setting);
        return true;
    }

    // RenderSpotLight (the projector's light, whose own prim markVisible does not set visible) for the faces of one slot.
    struct OwnerScope
    {
        LLDrawable* saved;
        explicit OwnerScope(LLDrawable* owner) : saved(LLPipeline::RenderSpotLight) { LLPipeline::RenderSpotLight = owner; }
        ~OwnerScope() { LLPipeline::RenderSpotLight = saved; }
        OwnerScope(const OwnerScope&) = delete;
        OwnerScope& operator=(const OwnerScope&) = delete;
    };

    // The view a face of a light at `eye` looks along. Up vectors never
    // parallel to the direction.
    glm::mat4 faceView(const F32* eye, U32 face)
    {
        static const glm::vec3 DIRECTION[FACES] = {
            { 1.f, 0.f, 0.f }, { -1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, -1.f, 0.f }, { 0.f, 0.f, 1.f }, { 0.f, 0.f, -1.f } };
        static const glm::vec3 UP[FACES] = {
            { 0.f, 0.f, 1.f }, { 0.f, 0.f, 1.f }, { 0.f, 0.f, 1.f }, { 0.f, 0.f, 1.f }, { 0.f, 1.f, 0.f }, { 0.f, 1.f, 0.f } };
        const glm::vec3 position(eye[0], eye[1], eye[2]);
        return glm::lookAt(position, position + DIRECTION[face], UP[face]);
    }

    // One face: the casters inside the light's reach, drawn as the projector shadows are.
    void drawFace(Slot& slot, U32 face, LLCamera& camera, const glm::mat4& proj, F32 far_clip)
    {
        const glm::mat4 view = faceView(slot.center, face);

        set_current_modelview(view);
        set_current_projection(proj);

        LLCamera shadow_cam = camera;
        shadow_cam.setFar(far_clip);
        shadow_cam.setOrigin(LLVector3(slot.center[0], slot.center[1], slot.center[2]));
        LLViewerCamera::updateFrustumPlanes(shadow_cam, false, false, true);

        static const glm::mat4 TO_TEXTURE(0.5f, 0.0f, 0.0f, 0.0f,
                                          0.0f, 0.5f, 0.0f, 0.0f,
                                          0.0f, 0.0f, 0.5f, 0.0f,
                                          0.5f, 0.5f, 0.5f, 1.0f);
        const glm::mat4 tex = TO_TEXTURE * proj * view; // agent space -> face texture space
        memcpy(slot.tex + face * 16, glm::value_ptr(tex), sizeof(F32) * 16);

        static LLCullResult result;
        LLRenderTarget& target = *slot.faces[face];
        target.bindTarget();
        target.getViewport(gGLViewport);
        target.clear();
        // As the projector's shadow does, with its light. That only keeps the light's own volume from being set
        // visible (stateSort); its faces are already in a spatial group's draw map and are drawn by postSort without
        // looking at the drawable. What really keeps the light's own prim, the rest of its linkset and a shade made of
        // other prims from casting on the light is the near distance (nearFor), cut in the face's near plane and
        // answered "lit" by the shader.
        {
            const OwnerScope owner(slot.drawable.get());
            gPipeline.renderShadow(view, proj, shadow_cam, result, false);
        }
        target.flush();
    }

    // The candidates' standing for the N slots: how much of the view the
    // light's reach takes up, more when we are inside it.
    F32 priority(const Candidate& c, const LLVector3& eye)
    {
        const F32 dx = c.center[0] - eye.mV[0];
        const F32 dy = c.center[1] - eye.mV[1];
        const F32 dz = c.center[2] - eye.mV[2];
        const F32 d2 = dx * dx + dy * dy + dz * dz;
        F32 p = c.size * c.size / (d2 + 1.f) * llmin(c.brightness, 4.f);
        if (d2 < c.size * c.size)
        {
            p *= INSIDE_BONUS;
        }
        return p;
    }
}

U32 wantedSlots()
{
    static LLCachedControl<S32> slots(gSavedSettings, SETTING_SLOTS, 0);
    static LLCachedControl<S32> detail(gSavedSettings, "RenderShadowDetail", 0);
    if (slots <= 0 || detail < 2 || !sProgramsReady)
    {
        return 0;
    }
    return (U32)llmin((S32)slots, (S32)ENABLED_SLOTS);
}

bool anyLive()
{
    return sAnyLive && wantedSlots() > 0;
}

void forget(const LLDrawable* drawable)
{
    if (!drawable)
    {
        return;
    }
    for (Slot& slot : sSlots)
    {
        if (slot.drawable.get() == drawable)
        {
            clearSlot(slot);
        }
    }
}

void setProgramsReady(bool ready)
{
    sProgramsReady = ready;
}

bool programsReady()
{
    return sProgramsReady;
}

void release()
{
    freeAll();
    sAllocFailed = false;
    sFailCount = 0;
    sRetrySeconds = RETRY_FIRST_SECONDS;
    sWarned = false;
}

void generate(LLCamera& camera, const Candidate* candidates, U32 count)
{
    const U32 want = wantedSlots();
    if (want == 0)
    {
        if (sRes != 0 || sAllocFailed)
        {
            release();
        }
        return;
    }

    const U32 res = resSetting();
    if (res != sRes)
    {
        freeAll();
        sAllocFailed = false;
        sRes = res;
    }
    if (sAllocFailed)
    {
        for (Slot& slot : sSlots)
        {
            slot.live = false;
        }
        sAnyLive = false;
        report(0, want, res, count);
        if (LLTimer::getTotalSeconds() - sFailedAt >= sRetrySeconds)
        {
            sAllocFailed = false;   // try again from the next frame
        }
        return;
    }
    const F32 near_clip = nearSetting();
    const F32 dt = gFrameIntervalSeconds.value();

    // Who gets a slot: the top `want` by priority, those that hold one now with a bonus.
    U32 picked[MAX_SLOTS];
    F32 picked_priority[MAX_SLOTS];
    U32 picked_count = 0;
    const LLVector3 eye = camera.getOrigin();
    for (U32 i = 0; i < count; ++i)
    {
        const Candidate& c = candidates[i];
        if (!c.drawable || !fits(c, near_clip) || c.brightness < 0.05f)
        {
            continue;
        }
        F32 p = priority(c, eye);
        for (const Slot& slot : sSlots)
        {
            if (slot.drawable.get() == c.drawable)
            {
                p *= KEEP_BONUS;
                break;
            }
        }
        U32 at = picked_count;
        while (at > 0 && picked_priority[at - 1] < p)
        {
            --at;
        }
        if (at >= want)
        {
            continue;
        }
        const U32 last = picked_count < want ? picked_count : want - 1;
        for (U32 k = last; k > at; --k)
        {
            picked[k] = picked[k - 1];
            picked_priority[k] = picked_priority[k - 1];
        }
        picked[at] = i;
        picked_priority[at] = p;
        if (picked_count < want)
        {
            ++picked_count;
        }
    }

    // A slot whose light is no longer picked fades its shadow out (it keeps the light and is drawn
    // meanwhile) and is free at 0; slots past `want` go at once and lose their maps.
    for (U32 s = 0; s < MAX_SLOTS; ++s)
    {
        Slot& slot = sSlots[s];
        slot.live = false;
        bool keep = false;
        for (U32 k = 0; k < picked_count && s < want; ++k)
        {
            keep = keep || slot.drawable.get() == candidates[picked[k]].drawable;
        }
        if (s >= want)
        {
            clearSlot(slot);
            freeFaces(slot);
        }
        else if (!keep && slot.drawable)
        {
            // A fading light that is still a candidate keeps its place and size (it may be moving).
            for (U32 i = 0; i < count; ++i)
            {
                if (candidates[i].drawable == slot.drawable.get())
                {
                    place(slot, candidates[i], near_clip);
                    break;
                }
            }
            slot.fade -= dt * FADE_OUT_PER_SECOND;
            if (slot.fade <= 0.f)
            {
                clearSlot(slot);
            }
        }
    }
    for (U32 k = 0; k < picked_count; ++k)
    {
        const Candidate& c = candidates[picked[k]];
        Slot* home = nullptr;
        for (U32 s = 0; s < want && !home; ++s)
        {
            if (sSlots[s].drawable.get() == c.drawable)
            {
                home = &sSlots[s];
            }
        }
        for (U32 s = 0; s < want && !home; ++s)
        {
            if (!sSlots[s].drawable)
            {
                home = &sSlots[s];
                home->drawable = c.drawable;
                home->fade = 0.f;
            }
        }
        if (!home)
        {
            continue;
        }
        if (!place(*home, c, near_clip))
        {
            if (home->size == 0.f)
            {
                clearSlot(*home);   // new, and does not fit (the candidates were chosen among those that do)
            }
            continue;
        }
        home->fade = llmin(home->fade + dt * FADE_IN_PER_SECOND, 1.f);
    }

    // The faces. The caller's matrices, viewport and camera id are put back.
    const glm::mat4 saved_view = get_current_modelview();
    const glm::mat4 saved_proj = get_current_projection();
    S32 saved_viewport[4];
    memcpy(saved_viewport, gGLViewport, sizeof(saved_viewport));
    const LLViewerCamera::eCameraID saved_camera = LLViewerCamera::sCurCameraID;
    // The faces borrow the second projector's camera id (a new id would reach lldrawpool.cpp, the per-camera
    // visible stamps and more). Known side effect: rhiCountRigged's PASS_SPOT1 count of rigged draws includes
    // the point light faces; it is a diagnostic only. A new id is the fix if that count matters.
    LLViewerCamera::sCurCameraID = LLViewerCamera::CAMERA_SPOT_SHADOW1;

    U32 drawn_slots = 0;
    for (U32 s = 0; s < want; ++s)
    {
        Slot& slot = sSlots[s];
        if (!slot.drawable)
        {
            continue;
        }
        if (!ensureFaces(slot, res))
        {
            // No room for the maps: nothing is kept (the memory goes back), a pause, then another try; each
            // failure in a row doubles the pause (5 s up to a minute), so a card with no room is not asked every 5 s
            // for a first slot's six maps that the second slot's failure then frees.
            freeAll();
            sRes = res;
            sAllocFailed = true;
            sFailedAt = LLTimer::getTotalSeconds();
            sRetrySeconds = ++sFailCount == 1 ? RETRY_FIRST_SECONDS : llmin(sRetrySeconds * 2.0, RETRY_MAX_SECONDS);
            drawn_slots = 0;
            break;
        }
        const glm::mat4 proj = glm::perspective(glm::radians(FACE_FOV_DEGREES), 1.f, slot.near_clip, slot.size);
        for (U32 f = 0; f < FACES; ++f)
        {
            drawFace(slot, f, camera, proj, slot.size);
        }
        slot.live = true;
        ++drawn_slots;
    }

    sAnyLive = drawn_slots > 0;
    if (sAnyLive)
    {
        sFailCount = 0;
        sRetrySeconds = RETRY_FIRST_SECONDS;
        sWarned = false;
    }
    report(drawn_slots, want, res, count);

    // No light has held a slot for a while: the maps go back (they are made again when one does).
    bool held = false;
    for (const Slot& slot : sSlots)
    {
        held = held || slot.drawable;
    }
    if (held)
    {
        sIdleSince = 0.0;
    }
    else if (sIdleSince == 0.0)
    {
        sIdleSince = LLTimer::getTotalSeconds();
    }
    else if (LLTimer::getTotalSeconds() - sIdleSince >= IDLE_FREE_SECONDS)
    {
        for (Slot& slot : sSlots)
        {
            freeFaces(slot);
        }
    }

    LLViewerCamera::sCurCameraID = saved_camera;
    memcpy(gGLViewport, saved_viewport, sizeof(saved_viewport));
    set_current_modelview(saved_view);
    set_current_projection(saved_proj);
}

S32 slotOf(const LLDrawable* drawable)
{
    // A slot is live from the generate() that drew it until the next one (a snapshot that did not
    // run it reads the maps of the view before; the face matrices are agent space, so another camera is fine).
    // (The lighting pass asks anyLive() once first: the setting and the shadow detail are read there.)
    if (gCubeSnapshot || !drawable || !sAnyLive)
    {
        return -1;
    }
    for (U32 s = 0; s < MAX_SLOTS; ++s)
    {
        const Slot& slot = sSlots[s];
        if (slot.live && slot.drawable.get() == drawable)
        {
            return (S32)s;
        }
    }
    return -1;
}

void beginLights()
{
    sLitCount = 0;
}

void addLight(const LitLight& light)
{
    if (sLitCount < MAX_SLOTS)
    {
        sLit[sLitCount++] = light;
    }
}

const LitLight* queuedLights(U32& count)
{
    count = sLitCount;
    return sLit;
}

LLRenderTarget* faceTarget(S32 slot, U32 face)
{
    if (slot < 0 || slot >= (S32)MAX_SLOTS || face >= FACES)
    {
        return nullptr;
    }
    return sSlots[slot].faces[face].get();
}

void bindSlot(LLGLSLShader& shader, S32 slot)
{
    if (slot < 0 || slot >= (S32)MAX_SLOTS)
    {
        return;
    }
    const Slot& s = sSlots[slot];
    for (U32 f = 0; f < FACES; ++f)
    {
        LLRenderTarget* target = s.faces[f].get();
        const S32 channel = shader.enableTexture(LLShaderMgr::DEFERRED_SHADOW0 + f, LLTexUnit::TT_TEXTURE);
        if (channel > -1 && target)
        {
            gGL.getTexUnit(channel)->bind(target, true);
        }
    }

    static const LLStaticHashedString sFace("plus_ps_face");
    static const LLStaticHashedString sInvViewName("plus_ps_inv_view");
    static const LLStaticHashedString sParams("plus_ps_params");
    const F32 tan_half = std::tan(glm::radians(FACE_FOV_DEGREES * 0.5f));
    shader.uniformMatrix4fv(sFace, FACES, GL_FALSE, s.tex);
    const glm::mat4 inv_view = glm::inverse(get_current_modelview());   // this view's, not the one the maps were drawn in
    shader.uniformMatrix4fv(sInvViewName, 1, GL_FALSE, glm::value_ptr(inv_view));
    shader.uniform4f(sParams, s.near_clip, 2.f * tan_half / (F32)sRes, (F32)sRes, s.fade);
}
}
