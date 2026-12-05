/**
 * @file sea.cpp
 * @brief The ocean swell: an FFT sea baked once into two looping tiles that
 *        the water shader adds to its normals, and a little foam on the
 *        crests (research/402-shore-waves.md in the sl-viewer repository,
 *        stage 1).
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

// The swell is two looping tiles (seafft.h): a wide one (256 m, 32 s) and a narrow one (64 m,
// 27 s), 128 x 128 texels and 64 frames each, RGBA16F in a 2-D array texture of its own (a
// raw GL name, as the constellation pictures are: LLImageGL has no 2-D arrays). They are baked
// on a worker thread when PlusSeaSwell is first on, uploaded a step a frame, and bound by the
// <plus> hook in LLDrawPoolWater::renderPostDeferred(). The water shader (the <plus> parts of
// class1/environment/waterV.glsl and class3/environment/waterF.glsl, under PLUS_SEA_SWELL)
// finds the frame from this clock, the tile from the world's x and y, and adds the slopes to
// the official waves' normals. Nothing here moves a vertex.
//
// States of the tiles (research/402 section 2.1, with one more state for the upload):
//   None      -> Baking     the setting is on at an idle and the viewer is running
//   None      -> Failed     no thread could be made for the worker (one log line)
//   Baking    -> Uploading  the worker is done and right (the main thread takes its two bakes)
//   Baking    -> Failed     the worker could not finish (no memory, or no ok result); one log line
//   Uploading -> Ready      the last of the 17 upload steps is done
//   Uploading -> Failed     a texture could not be made; one log line
//   any       -> None       the setting is off (the worker is asked to stop and waited for, the
//                           textures deleted) or the viewer is quitting. Failed stays until then:
//                           off and on again tries once more, nothing tries by itself.
// Main thread only, except the worker, which owns its own bake and a stop flag.

#include "plus.h"

#include "sea.h"
#include "seafft.h"
#include "plus/freeze/freeze.h"
#include "plus/shaderreload/shaderreload.h"

#include "llagent.h"
#include "llappviewer.h"
#include "llcallbacklist.h"
#include "llglslshader.h"
#include "llimagegl.h"
#include "llrender.h"
#include "llshadermgr.h"
#include "llviewercamera.h"
#include "llviewercontrol.h"
#include "llviewershadermgr.h"
#include "pipeline.h"
#include "v2math.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>

extern bool gSnapshot;          // llviewerdisplay.cpp: a snapshot is being drawn
extern bool gCubeSnapshot;      // llviewerdisplay.cpp: a reflection probe face or mirror is being drawn

namespace
{
    constexpr char SETTING_ON[]        = "PlusSeaSwell";
    constexpr char SETTING_STRENGTH[]  = "PlusSeaSwellStrength";
    constexpr char SETTING_SCALE[]     = "PlusSeaSwellScale";
    constexpr char SETTING_WHITECAPS[] = "PlusSeaWhitecaps";
    constexpr char SETTING_DEBUG[]     = "PlusSeaDebug";

    constexpr std::uint64_t SEED = 0x5EA5EEDull;    // the same sea for everyone, every start
    constexpr F32 STRENGTH_MAX = 2.f;
    constexpr F32 SCALE_MIN = 0.5f;
    constexpr F32 SCALE_MAX = 2.f;
    constexpr U32 DEBUG_MAX = 5;
    constexpr F64 DIRECTION_DEGREES_PER_SECOND = 2.0;   // how fast the swell's direction follows the water's
    constexpr F64 DIRECTION_MIN_LENGTH = 1e-4;          // a shorter waveDir1 is "no direction": +x
    constexpr F64 DIRECTION_MAX_DT_SECONDS = 1.0;       // one step's time is at most this (a long gap does not turn it far at once)
    constexpr F64 PI_D = 3.14159265358979323846;
    // Where each tile fades out, in metres at scale 1 (the wide one and the narrow one; the shader
    // scales them with the size). The narrow tile's repeat shows from afar; the wide one's a lot later.
    constexpr F32 FADE_WIDE_START_M = 1500.f;
    constexpr F32 FADE_WIDE_END_M = 2000.f;
    constexpr F32 FADE_NARROW_START_M = 150.f;
    constexpr F32 FADE_NARROW_END_M = 300.f;
    // 1 tile array of FRAMES layers and MIPS mips; one step makes both arrays' storage, then one
    // step per (array, mip)
    constexpr int UPLOAD_STEPS = 1 + plus::sea::fft::CASCADES * plus::sea::fft::MIPS;

    enum class Tile { None, Baking, Uploading, Ready, Failed };

    // The worker: bakes both tiles and leaves them here. Destroying it asks it to stop and waits.
    class Baker
    {
    public:
        Baker()
        {
            mThread = std::thread([this]() { run(); });
        }
        ~Baker()
        {
            mCancel.store(true, std::memory_order_relaxed);
            if (mThread.joinable())
            {
                mThread.join();     // it looks at the flag between frames: a few milliseconds
            }
        }
        Baker(const Baker&) = delete;
        Baker& operator=(const Baker&) = delete;

        bool done() const { return mDone.load(std::memory_order_acquire); }
        // the three below: after done() is true
        bool ok() const { return mOk; }
        F64 milliseconds() const { return mMilliseconds; }
        std::vector<std::uint16_t> mTiles[plus::sea::fft::CASCADES];

    private:
        void run()
        {
            const auto start = std::chrono::steady_clock::now();
            bool ok = true;
            for (int i = 0; i < plus::sea::fft::CASCADES && ok; ++i)
            {
                ok = plus::sea::fft::bakeCascade(i, SEED, mTiles[i], &mCancel, nullptr);
            }
            mMilliseconds = std::chrono::duration<F64, std::milli>(std::chrono::steady_clock::now() - start).count();
            mOk = ok;
            mDone.store(true, std::memory_order_release);
        }

        std::thread mThread;
        std::atomic<bool> mCancel{ false };
        std::atomic<bool> mDone{ false };
        bool mOk = false;
        F64 mMilliseconds = 0.0;
    };

    struct State
    {
        Tile tile = Tile::None;
        std::unique_ptr<Baker> baker;
        U32 texture[plus::sea::fft::CASCADES] = { 0, 0 };
        int upload_step = 0;
        bool shader_define = false;     // the water program was built with PLUS_SEA_SWELL (reset with every build)
        bool unit_logged = false;       // the program has the swell but no texture unit for it: said once
        // the swell's direction: the angle it travels (radians), and where the tile sits for it
        bool direction_valid = false;
        F64 direction = 0.0;
        F64 extra_x = 0.0;              // the tile's coordinate q = R p + R origin + extra (seafft.h tileShift)
        F64 extra_y = 0.0;
        F64 direction_time = 0.0;       // the clock at the last step
        // the clock of a snapshot
        bool snapshot_held = false;
        F64 snapshot_time = 0.0;
    };

    State& state()
    {
        static State s;
        return s;
    }

    bool settingOn()
    {
        return gSavedSettings.getBOOL(SETTING_ON);
    }

    void deleteTextures(State& s)
    {
        for (U32& name : s.texture)
        {
            if (name)
            {
                LLImageGL::deleteTextures(1, &name);
                name = 0;
            }
        }
    }

    // Everything let go: the worker (stopped and waited for), the textures.
    void release(State& s)
    {
        s.baker.reset();
        deleteTextures(s);
        s.tile = Tile::None;
        s.upload_step = 0;
        s.direction_valid = false;
    }

    void fail(State& s, const char* why)
    {
        LL_WARNS("Plus") << "Sea: the swell tiles could not be made (" << why << "); no swell until the setting is turned off and on" << LL_ENDL;
        s.baker.reset();
        deleteTextures(s);
        s.tile = Tile::Failed;
        s.upload_step = 0;
    }

    // Drains the errors left by others (a few at most): they are not this texture's.
    void drainGlErrors()
    {
        for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i)
        {
        }
    }

    // One step of the upload. Step 0 makes the two arrays' storage (every mip); step 1 + c * MIPS + m
    // sends mip m of array c (its 64 layers in one call). Returns false: a texture could not be made.
    bool uploadStep(State& s)
    {
        namespace fft = plus::sea::fft;
        if (!glTexImage3D || !glTexSubImage3D)
        {
            return false;
        }
        LLTexUnit* unit = gGL.getTexUnit(0);
        drainGlErrors();
        bool ok = true;
        if (s.upload_step == 0)
        {
            for (int c = 0; c < fft::CASCADES && ok; ++c)
            {
                LLImageGL::generateTextures(1, &s.texture[c]);
                unit->bindManual(LLTexUnit::TT_TEXTURE_2D_ARRAY, s.texture[c], true);
                for (int mip = 0; mip < fft::MIPS && ok; ++mip)
                {
                    const GLsizei side = (GLsizei)fft::mipSide(mip);
                    glTexImage3D(GL_TEXTURE_2D_ARRAY, mip, GL_RGBA16F, side, side, (GLsizei)fft::FRAMES, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
                    ok = glGetError() == GL_NO_ERROR;
                }
                unit->unbind(LLTexUnit::TT_TEXTURE_2D_ARRAY);
            }
        }
        else
        {
            const int index = s.upload_step - 1;
            const int c = index / fft::MIPS;
            const int mip = index % fft::MIPS;
            const std::vector<std::uint16_t>& bake = s.baker->mTiles[c];
            const GLsizei side = (GLsizei)fft::mipSide(mip);
            ok = bake.size() == fft::totalHalfCount() && s.texture[c] != 0;
            if (ok)
            {
                unit->bindManual(LLTexUnit::TT_TEXTURE_2D_ARRAY, s.texture[c], true);
                glTexSubImage3D(GL_TEXTURE_2D_ARRAY, mip, 0, 0, 0, side, side, (GLsizei)fft::FRAMES, GL_RGBA, GL_HALF_FLOAT,
                                bake.data() + fft::mipHalfOffset(mip));
                ok = glGetError() == GL_NO_ERROR;
                if (ok && mip == fft::MIPS - 1)
                {
                    // the whole chain is there: the tile repeats, and filters with the mips
                    unit->setTextureAddressMode(LLTexUnit::TAM_WRAP);
                    unit->setTextureFilteringOption(LLTexUnit::TFO_ANISOTROPIC);
                }
                unit->unbind(LLTexUnit::TT_TEXTURE_2D_ARRAY);
                if (ok && mip == fft::MIPS - 1)
                {
                    std::vector<std::uint16_t>().swap(s.baker->mTiles[c]);  // the last mip: the array is on the card, 11 MB let go
                }
            }
        }
        return ok;
    }

    // The swell's direction follows the water's at most DIRECTION_DEGREES_PER_SECOND a second. The EEP
    // water's waves are a texture that scrolls by +waveDir1 * time (waterV.glsl), so they travel
    // along -waveDir1: the swell travels along that too. A waveDir1 with no length (the official waves
    // then stand still) leaves the swell travelling along +x. Each step turns the pattern about the
    // point under the camera (seafft.h followStep), but only in the main view: a reflection probe's
    // face or a mirror is drawn from another origin, and would turn it about that point. The first
    // call takes the direction as it is (in any view).
    void followDirection(State& s, F64 now, const LLVector2& wave_dir1, F64 camera_world_x, F64 camera_world_y, bool main_view)
    {
        namespace fft = plus::sea::fft;
        const F64 length = std::sqrt((F64)wave_dir1.mV[VX] * wave_dir1.mV[VX] + (F64)wave_dir1.mV[VY] * wave_dir1.mV[VY]);
        const F64 target = length > DIRECTION_MIN_LENGTH && std::isfinite(length) ? std::atan2(-(F64)wave_dir1.mV[VY], -(F64)wave_dir1.mV[VX]) : 0.0;
        if (!s.direction_valid)
        {
            s.direction_valid = true;
            s.direction = target;
            s.extra_x = 0.0;
            s.extra_y = 0.0;
            s.direction_time = now;
            return;
        }
        if (!main_view)
        {
            return;     // the clock of the main view's steps stays as it was
        }
        const F64 dt = llclamp(now - s.direction_time, 0.0, DIRECTION_MAX_DT_SECONDS);
        s.direction_time = now;
        s.direction = fft::followStep(s.direction, target, DIRECTION_DEGREES_PER_SECOND * (PI_D / 180.0) * dt,
                                      camera_world_x, camera_world_y, s.extra_x, s.extra_y);
    }

    // The idle: the state machine of the tiles. Cheap while the setting is off and nothing is held.
    bool onIdle()
    {
        static LLCachedControl<bool> on(gSavedSettings, SETTING_ON, false);
        State& s = state();
        if (!gSnapshot)
        {
            s.snapshot_held = false;    // the held snapshot clock ends with the snapshot, bind or no bind
        }
        if (!LLApp::isRunning())
        {
            if (s.tile != Tile::None || s.baker)
            {
                release(s);     // quitting: nothing new is started; what is held goes now
            }
            return false;
        }
        if (!on)
        {
            if (s.tile != Tile::None || s.baker)
            {
                release(s);
            }
            return false;
        }
        switch (s.tile)
        {
        case Tile::None:
            try
            {
                s.baker = std::make_unique<Baker>();
                s.tile = Tile::Baking;
            }
            catch (...)
            {
                fail(s, "no thread or no memory");
            }
            break;
        case Tile::Baking:
            if (s.baker->done())
            {
                if (!s.baker->ok())
                {
                    fail(s, "the bake did not finish");
                }
                else
                {
                    LL_INFOS("Plus") << "Sea: swell tiles baked (" << plus::sea::fft::CASCADES << " x " << plus::sea::fft::FRAMES << " layers, "
                                     << llformat("%.0f", s.baker->milliseconds()) << " ms on the worker)" << LL_ENDL;
                    s.tile = Tile::Uploading;
                    s.upload_step = 0;
                }
            }
            break;
        case Tile::Uploading:
            if (!uploadStep(s))
            {
                fail(s, "the upload failed");
                break;
            }
            if (++s.upload_step >= UPLOAD_STEPS)
            {
                s.baker.reset();
                s.tile = Tile::Ready;
                LL_INFOS("Plus") << "Sea: swell tiles ready" << LL_ENDL;
            }
            break;
        case Tile::Ready:
        case Tile::Failed:
            break;
        }
        return false;
    }

    // PlusSeaSwell turned on or off: the water program gets or loses the define (made again, as
    // for the other settings that change shaders: plus/shaderreload does it in the background or
    // on several threads). While a reload is on its way the programs drawn with are not those it
    // makes, so it is asked for again (merged).
    void onSwellChanged()
    {
        if (settingOn() == state().shader_define && !plus::shaderreload::pending())
        {
            return;
        }
        LLViewerShaderMgr::instance()->setShaders();
    }

    void init()
    {
        if (LLControlVariable* control = gSavedSettings.getControl(SETTING_ON).get())
        {
            control->getSignal()->connect([](LLControlVariable*, const LLSD&, const LLSD&) { onSwellChanged(); });
        }
    }

    void onUIReady()
    {
        doOnIdleRepeating(&onIdle);
    }

    F32 clampSetting(F32 value, F32 low, F32 high, F32 fallback)
    {
        return std::isfinite(value) ? llclamp(value, low, high) : fallback;
    }

    plus::FeatureRegistration sRegistration({ "sea", &init, &onUIReady });
}

namespace plus::sea
{
    F64 clockSeconds()
    {
        State& s = state();
        const F64 now = plus::freeze::worldSeconds();
        if (gSnapshot)
        {
            if (!s.snapshot_held)
            {
                s.snapshot_held = true;
                s.snapshot_time = now;
            }
            return s.snapshot_time;
        }
        s.snapshot_held = false;
        return now;
    }

    void addWaterShaderDefine(LLGLSLShader& shader)
    {
        const bool define = settingOn();
        // research/250: a background reload's plan leaves the programs drawn with as they are.
        if (!plus::shaderreload::planning())
        {
            State& s = state();
            s.shader_define = define;
            s.unit_logged = false;
        }
        if (define)
        {
            shader.addPermutation("PLUS_SEA_SWELL", "1");
        }
    }

    Units bind(LLGLSLShader* shader, const LLVector2& wave_dir1)
    {
        namespace fft = plus::sea::fft;
        static LLStaticHashedString s_params("plusSeaParams");
        static LLStaticHashedString s_frame("plusSeaFrame");
        static LLStaticHashedString s_shift("plusSeaShift");
        static LLStaticHashedString s_tile("plusSeaTile");
        static LLStaticHashedString s_fade("plusSeaFade");
        static LLCachedControl<bool> on(gSavedSettings, SETTING_ON, false);
        static LLCachedControl<F32> strength_setting(gSavedSettings, SETTING_STRENGTH, 0.7f);
        static LLCachedControl<F32> scale_setting(gSavedSettings, SETTING_SCALE, 1.f);
        static LLCachedControl<F32> whitecaps_setting(gSavedSettings, SETTING_WHITECAPS, 0.3f);
        static LLCachedControl<U32> debug_setting(gSavedSettings, SETTING_DEBUG, 0);

        Units units;
        if (!shader || shader->getUniformLocation(s_params) < 0)
        {
            return units;       // a program without the swell
        }
        State& s = state();
        const F32 debug = (F32)llmin((U32)debug_setting, DEBUG_MAX);

        // The units: the program's own, given at the link (the reserved uniforms).
        const S32 unit0 = shader->enableTexture(LLShaderMgr::PLUS_SEA_SWELL0, LLTexUnit::TT_TEXTURE_2D_ARRAY);
        const S32 unit1 = shader->enableTexture(LLShaderMgr::PLUS_SEA_SWELL1, LLTexUnit::TT_TEXTURE_2D_ARRAY);
        if (unit0 < 0 || unit1 < 0)
        {
            if (!s.unit_logged)
            {
                s.unit_logged = true;
                LL_WARNS("Plus") << "Sea: the water program has no unit for the swell tiles; no swell" << LL_ENDL;
            }
            shader->uniform4f(s_params, 0.f, 0.f, debug, 0.f);
            return units;
        }
        const bool ready = on && s.tile == Tile::Ready && s.texture[0] && s.texture[1];
        if (!ready)
        {
            // no tiles (yet, or the setting went off and the program is not yet made again): the
            // units unbound (the backend binds a stand-in), strength 0: the water as it is
            gGL.getTexUnit(unit0)->unbind(LLTexUnit::TT_TEXTURE_2D_ARRAY);
            gGL.getTexUnit(unit1)->unbind(LLTexUnit::TT_TEXTURE_2D_ARRAY);
            shader->uniform4f(s_params, 0.f, 0.f, debug, 0.f);
            return units;
        }
        gGL.getTexUnit(unit0)->bindManual(LLTexUnit::TT_TEXTURE_2D_ARRAY, s.texture[0], true);
        gGL.getTexUnit(unit1)->bindManual(LLTexUnit::TT_TEXTURE_2D_ARRAY, s.texture[1], true);
        units.swell0 = unit0;
        units.swell1 = unit1;

        const F32 strength = clampSetting(strength_setting, 0.f, STRENGTH_MAX, 0.f);
        const F32 scale = clampSetting(scale_setting, SCALE_MIN, SCALE_MAX, 1.f);
        const F32 whitecaps = clampSetting(whitecaps_setting, 0.f, 1.f, 0.f);

        const F64 now = clockSeconds();
        const LLVector3d origin = gAgent.getPosGlobalFromAgent(LLVector3::zero);
        // as plus/avatarrefl/watermirror.cpp tells the main view's pass from the others
        const bool main_view = !gCubeSnapshot && gPipeline.mRT == &gPipeline.mMainRT && !LLPipeline::sShadowRender &&
                               !LLPipeline::sImpostorRender && !LLPipeline::sReflectionRender && !LLPipeline::sRenderingHUDs;
        const LLVector3 camera = LLViewerCamera::getInstance()->getOrigin();
        followDirection(s, now, wave_dir1, origin.mdV[VX] + camera.mV[VX], origin.mdV[VY] + camera.mV[VY], main_view);
        const F64 cos_a = std::cos(s.direction);
        const F64 sin_a = std::sin(s.direction);

        F64 shift[fft::CASCADES][2];
        F32 side[fft::CASCADES];
        F32 frame[fft::CASCADES];
        for (int i = 0; i < fft::CASCADES; ++i)
        {
            const fft::Cascade& cascade = fft::cascade(i);
            side[i] = (F32)(cascade.side_m * scale);
            fft::tileShift(cos_a, sin_a, origin.mdV[VX], origin.mdV[VY], s.extra_x, s.extra_y, cascade.side_m * scale, shift[i][0], shift[i][1]);
            frame[i] = (F32)fft::framePosition(now, cascade.period_s, scale);
        }

        shader->uniform4f(s_params, strength, whitecaps, debug, 0.f);
        shader->uniform4f(s_frame, frame[0], frame[1], (F32)cos_a, (F32)sin_a);
        shader->uniform4f(s_shift, (F32)shift[0][0], (F32)shift[0][1], (F32)shift[1][0], (F32)shift[1][1]);
        shader->uniform4f(s_tile, 1.f / side[0], 1.f / side[1], 0.f, 0.f);
        shader->uniform4f(s_fade, FADE_WIDE_START_M * scale, FADE_WIDE_END_M * scale, FADE_NARROW_START_M * scale, FADE_NARROW_END_M * scale);
        return units;
    }

    void unbind(const Units& units)
    {
        for (const S32 unit : { units.swell0, units.swell1 })
        {
            if (unit >= 0)
            {
                gGL.getTexUnit(unit)->unbind(LLTexUnit::TT_TEXTURE_2D_ARRAY);
            }
        }
    }
}
