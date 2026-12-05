/**
 * @file fullbrightwatch.cpp
 * @brief LLRHI_SCENE_FULLBRIGHT_DIAG, part 2 (research/419): the watched objects, the checks of
 *        the fullbright batches drawn from the scene's records, the pass state. See fullbrightdiag.h.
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

#include "plus/fullbrightdiag/fullbrightdiag.h"
#include "plus/fullbrightdiag/fullbrightdiag_internal.h"

#include "lldrawable.h"
#include "lldrawpool.h"
#include "llface.h"
#include "llframetimer.h"
#include "llglslshader.h"
#include "llimagegl.h"
#include "llrender.h"
#include "llrhi.h"
#include "llrhihash.h"
#include "llrhipassstate.h"
#include "llrhiscene.h"
#include "llscenerecords.h"
#include "llselectmgr.h"
#include "llspatialpartition.h"
#include "llstaticstringtable.h"
#include "llvertexbuffer.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewertexture.h"
#include "pipeline.h"         // fullbright-diag3: LLPipeline::sShadowRender, sRenderingHUDs
#include "llthread.h"        // fullbright-diag3: on_main_thread

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

extern bool gCubeSnapshot;      // llviewerdisplay.cpp: a reflection probe face or mirror is being drawn

namespace
{
    using namespace plus::fullbrightdiag;
    using Batches = std::vector<std::pair<U32, const LLDrawInfo*>>;

    constexpr F64 WATCH_REFRESH_SECONDS = 1.0;
    constexpr F64 WATCH_REPEAT_SECONDS = 10.0;
    constexpr F64 HOVER_SECONDS = 1.0;
    constexpr F64 SUM_SECONDS = 10.0;
    constexpr U32 SCAN_PER_FRAME = 150;     // batches checked a frame (the scan's list spread over frames)
    constexpr U32 WATCH_BATCHES = 32;       // of a watched linkset
    constexpr U32 WATCH_PRIMS = 16;
    constexpr U32 PASS_LINES = 40;          // the pass state's lines in all

    bool fullbright_pass(U32 pass)
    {
        return pass == LLRenderPass::PASS_FULLBRIGHT || pass == LLRenderPass::PASS_FULLBRIGHT_RIGGED;
    }

    U64 hash_key(const LLUUID& id, S32 face, U32 extra)
    {
        U64 h = LLRHI::fnv1a(LLRHI::FNV1A_BASIS_SHORT, id.mData, sizeof(id.mData));
        h = LLRHI::fnv1a(h, &face, sizeof(face));
        return LLRHI::fnv1a(h, &extra, sizeof(extra));
    }

    const char* drawn_name(LLSceneRecords::DiagDrawn drawn)
    {
        return drawn == LLSceneRecords::DIAG_RECORDS ? "records" : drawn == LLSceneRecords::DIAG_USUAL ? "usual" : "no record";
    }

    // ---- what is known of a batch drawn from its record (the scan and the watch) ----

    enum Odd : U32
    {
        ODD_NUMBER,         // the record's texture number is not the texture's now
        ODD_WHITE,          // the scene's slot for the number is the white stand-in while its texture has an image
        ODD_PUBLISHED,      // the number is published at another slot than the scene's
        ODD_OWN_SLOT,       // the texture's own slot is not the scene's
        ODD_SLOT_CHECK,     // the bindless table at the scene's slot does not hold the texture's view (owner, wanted, written)
        ODD_IMAGE,          // the number's image (GL name) is not the viewer's texture's now
        ODD_NO_IMAGE,       // the number has no live entry, texture, image or levels
        ODD_PLACE_STATE,    // the record's place is not placed (its row's or the pool's now)
        ODD_ROW,            // the record's row range is not its place's now
        ODD_ATTRIBUTES,     // its pass reads an attribute the place has not copied
        ODD_UNSEEN,         // GL wrote one of the place's buffers after the place's last copy without telling it
        ODD_GL_NAMES,       // the place's GL buffers are not the vertex buffer's now
        ODD_DESC,           // describing the batch now gives another description than its record's
        ODD_MODEL,          // its model matrix row is not its matrix now
        ODD_UV,             // its texture matrix row is not its matrix now
        ODD_BAND,           // the materialize band draws the batch
        ODD_RGB_ZERO,       // every vertex colour's RGB is 0 (GL's copy)
        ODD_ALPHA_ZERO,     // every vertex colour's alpha is 0
        ODD_POS_NAN,        // a position not finite
        ODD_UV_NAN,         // a UV not finite
        ODD_UV_HUGE,        // a UV past 1e4
        ODD_TEX_INDEX,      // a texture index (position w) not 0
        ODD_COUNT,
    };
    const char* const ODD_NAMES[ODD_COUNT] = {
        "number", "white", "published", "own slot", "slot check", "image", "no image", "place state", "row", "attributes",
        "unseen write", "gl names", "desc", "model", "uv", "band", "rgb 0", "alpha 0", "pos nan", "uv nan", "uv huge", "tex index",
    };

    struct Facts
    {
        U32 record = 0;
        LLSceneRecords::DiagInfo info;
        LLRHI::Scene::DiagRecord rec;
        bool rec_known = false;
        LLRHI::Scene::DiagTexture tex;
        bool tex_known = false;
        LLRHI::Scene::DiagPlace place;
        bool place_known = false;
        LLRHI::Scene::DiagVertices verts;
        U32 number_now = 0;
        U32 image_now = 0;
        U32 vb_now = 0, ib_now = 0;
        U8 band = 0;
    };

    // Reads what the records, the backend and GL's copy hold of the batch (main thread).
    void gather(const LLDrawInfo& info, U32 record, Facts& f)
    {
        f = Facts();
        f.record = record;
        f.band = info.mBandKind;
        const LLImageGL* image = info.mTexture.notNull() ? info.mTexture->getGLTexture() : nullptr;
        f.number_now = image ? image->rhiTex().id : 0;
        f.image_now = image ? image->getTexName() : 0;
        // A rigged batch is not described again (describe() would ask its avatar for a palette row).
        const bool rigged = info.mAvatar.notNull() || info.mSkinInfo;
        gSceneRecords.diagInfo(info, f.info, rigged ? LLSceneRecords::DiagDescribe::No : LLSceneRecords::DiagDescribe::Yes);
        LLRHI::Scene* scene = LLRHI::sScene;
        if (!scene)
        {
            return;
        }
        f.rec_known = scene->diagRecord(record, f.rec);
        if (f.rec_known && f.rec.textures[0])
        {
            f.tex_known = scene->diagTexture(f.rec.textures[0], f.tex);
        }
        if (f.rec_known && f.rec.number)
        {
            f.place_known = scene->diagPlace(f.rec.number, f.place);
        }
        const LLVertexBuffer* vb = info.mVertexBuffer.get();
        if (vb)
        {
            f.vb_now = vb->getGLBuffer();
            f.ib_now = vb->getGLIndices();
            LLRHI::Scene::DiagVertices& v = f.verts;
            v.gl_buffer = vb->getGLBuffer();
            v.first = info.mStart;
            v.count = info.mEnd >= info.mStart ? (U32)(info.mEnd - info.mStart) + 1 : 0;
            v.position_offset = vb->hasDataType(LLVertexBuffer::TYPE_VERTEX) ? vb->getOffset(LLVertexBuffer::TYPE_VERTEX) : 0xffffffffu;
            v.color_offset = vb->hasDataType(LLVertexBuffer::TYPE_COLOR) ? vb->getOffset(LLVertexBuffer::TYPE_COLOR) : 0xffffffffu;
            v.uv_offset = vb->hasDataType(LLVertexBuffer::TYPE_TEXCOORD0) ? vb->getOffset(LLVertexBuffer::TYPE_TEXCOORD0) : 0xffffffffu;
            v.texture_index = vb->hasDataType(LLVertexBuffer::TYPE_TEXTURE_INDEX);
            scene->diagVertices(v);
        }
    }

    // The checks the facts fail (a bit per Odd).
    U32 odd_bits(const Facts& f)
    {
        U32 bits = 0;
        auto set = [&](Odd odd, bool on) { bits |= on ? 1u << odd : 0u; };
        const LLRHI::Scene::DiagTexture& t = f.tex;
        const U32 number = f.rec_known ? f.rec.textures[0] : 0;
        set(ODD_NUMBER, f.number_now && number != f.number_now);
        if (f.tex_known)
        {
            set(ODD_WHITE, !t.table_slot && t.has_image && t.defined_levels);
            set(ODD_PUBLISHED, t.pub_slot1 && t.table_slot != t.pub_slot1 - 1);
            set(ODD_OWN_SLOT, t.table_slot && t.bindless_slot != 0xffffffffu && t.bindless_slot != t.table_slot);
            set(ODD_SLOT_CHECK, t.table_slot && t.has_view && t.table_check != 7);
            set(ODD_IMAGE, t.live && f.image_now && t.image != f.image_now);
        }
        set(ODD_NO_IMAGE, number && (!f.tex_known || !t.live || !t.texture || !t.has_image || !t.defined_levels));
        if (f.rec_known)
        {
            set(ODD_PLACE_STATE, f.rec.state != 0 || f.rec.state_now != 0);
            set(ODD_ROW, !f.rec.row_same);
            set(ODD_ATTRIBUTES, (f.rec.attributes & ~f.rec.copied) != 0);
        }
        if (f.place_known)
        {
            set(ODD_UNSEEN, f.place.vertices_written_unseen || f.place.indices_written_unseen);
            set(ODD_GL_NAMES, f.place.placed && (f.place.vertex_buffer != f.vb_now || f.place.index_buffer != f.ib_now));
        }
        if (f.info.known && f.info.record)
        {
            set(ODD_DESC, f.info.desc_asked && !f.info.desc_same);
            set(ODD_MODEL, !f.info.model_same);
            set(ODD_UV, !f.info.uv_same);
        }
        set(ODD_BAND, f.band != 0);
        const LLRHI::Scene::DiagVertices& v = f.verts;
        if (v.read && v.checked)
        {
            set(ODD_RGB_ZERO, v.rgb_zero == v.checked);
            set(ODD_ALPHA_ZERO, v.alpha_zero == v.checked);
            set(ODD_POS_NAN, v.position_nan != 0);
            set(ODD_UV_NAN, v.uv_nan != 0);
            set(ODD_UV_HUGE, v.uv_huge != 0);
            set(ODD_TEX_INDEX, v.index_nonzero != 0);
        }
        return bits;
    }

    void write_facts(std::ostringstream& out, const Facts& f)
    {
        const LLRHI::Scene::DiagTexture& t = f.tex;
        out << "record " << f.record << "; texture number " << (f.rec_known ? f.rec.textures[0] : 0u) << " now " << f.number_now;
        if (f.tex_known)
        {
            out << " slot " << t.table_slot << " pub " << (S32)t.pub_slot1 - 1 << " own "
                << (t.bindless_slot == 0xffffffffu ? -1 : (S64)t.bindless_slot) << " check " << t.table_check << " image " << t.image
                << " now " << f.image_now << " live " << (t.live ? 1 : 0) << " has image " << (t.has_image ? 1 : 0) << " levels 0x"
                << std::hex << t.defined_levels << std::dec << " " << t.width << "x" << t.height << (t.bc7 ? " bc7" : "");
        }
        if (f.rec_known)
        {
            out << "; place state " << (U32)f.rec.state << "/" << (U32)f.rec.state_now << " row " << (f.rec.row_same ? "same" : "DIFFERS")
                << " reads 0x" << std::hex << f.rec.attributes << " copied 0x" << f.rec.copied << std::dec << " number " << f.rec.number
                << " uv row " << f.rec.uv;
        }
        if (f.place_known)
        {
            out << " placed " << (f.place.placed ? 1 : 0) << " unseen " << (f.place.vertices_written_unseen ? 1 : 0) << "/"
                << (f.place.indices_written_unseen ? 1 : 0) << (f.place.overflow ? " (overflow)" : "") << " gl " << f.place.vertex_buffer << "/"
                << f.place.index_buffer << " now " << f.vb_now << "/" << f.ib_now << " writes " << f.place.writes;
        }
        if (f.info.known && f.info.record)
        {
            out << "; desc " << (!f.info.desc_asked ? "not asked" : f.info.desc_same ? "same" : "DIFFERS") << " model " << (f.info.model_same ? "same" : "DIFFERS") << " uv "
                << (f.info.uv_same ? "same" : "DIFFERS");
        }
        out << "; band " << (U32)f.band;
        const LLRHI::Scene::DiagVertices& v = f.verts;
        if (v.read)
        {
            out << "; verts " << v.checked << " rgb0 " << v.rgb_zero << " a0 " << v.alpha_zero << " pos nan " << v.position_nan << " uv nan "
                << v.uv_nan << " uv huge " << v.uv_huge << " index " << v.index_nonzero;
        }
        else
        {
            out << "; verts not read";
        }
    }

    // ---- the scan ----

    struct Scan
    {
        std::vector<std::pair<const LLDrawInfo*, LLSpatialGroup*>> list;    // kept for its capacity
        size_t cursor = 0;
        F64 next_scan = 0.0;
        F64 next_sum = 0.0;
        U32 scans = 0;
        U64 checked = 0;
        U64 clean = 0;
        U64 hits[ODD_COUNT] = {};
        U32 odd_lines = 0;
        bool place_overflow = false;        // the pool's unseen-write marks ran out of room (unseen write unknown)
        std::unordered_set<U64> logged;     // object id x face x odd (once each)
        std::unordered_set<U64> logged_batches;     // batch address x record x odd, asked first (no face looked for)
    };
    constexpr size_t LOGGED_BATCHES_MAX = 65536;

    U64 batch_key(const LLDrawInfo* info, U32 record, U32 odd)
    {
        const uintptr_t address = (uintptr_t)info;
        U64 h = LLRHI::fnv1a(LLRHI::FNV1A_BASIS_SHORT, &address, sizeof(address));
        h = LLRHI::fnv1a(h, &record, sizeof(record));
        return LLRHI::fnv1a(h, &odd, sizeof(odd));
    }
    Scan sScan;

    // ---- the pass state at the fullbright pass's entry ----

    struct PassSample
    {
        F64 next = 0.0;
        std::string last;           // the state (compared between the two ways)
        std::string uniforms;       // the uniforms (shown, not compared: they may change with the time of day, a band)
        U32 samples = 0;
    };
    PassSample sPassSample[2];      // [0] the usual way, [1] from the records
    U32 sPassLines = 0;

    void uniform_text(std::ostringstream& out, LLGLSLShader* shader, const LLStaticHashedString& name, const char* label)
    {
        const GLint location = shader->getUniformLocation(name);
        const LLVector4* value = location >= 0 ? shader->cachedUniform(location) : nullptr;
        out << " " << label << " ";
        if (location < 0)
        {
            out << "-";
        }
        else if (!value)
        {
            out << "?";
        }
        else
        {
            out << value->mV[0] << "," << value->mV[1] << "," << value->mV[2] << "," << value->mV[3];
        }
    }

    void pass_state_text(LLGLSLShader* shader, std::string& state, std::string& uniforms)
    {
        static const LLStaticHashedString LIGHT("plus_light_factors");
        static const LLStaticHashedString MAT_PLANE("materialize_plane");
        static const LLStaticHashedString MAT_PARAMS("materialize_params");
        static const LLStaticHashedString MAT_COLOR("materialize_color");
        static const LLStaticHashedString CLIP_PLANE("clipPlane");
        static const LLStaticHashedString CLIP_SIGN("clipSign");
        LLRHI::PassState ps;
        gGL.readStateCopy(ps);
        std::ostringstream out;
        out << "blend " << (ps.blend ? 1 : 0) << " " << ps.blend_src_rgb << "/" << ps.blend_dst_rgb << "/" << ps.blend_src_a << "/" << ps.blend_dst_a
            << " mask " << (ps.color_mask[0] ? 1 : 0) << (ps.color_mask[1] ? 1 : 0) << (ps.color_mask[2] ? 1 : 0) << (ps.color_mask[3] ? 1 : 0)
            << " depth " << (ps.depth_test ? 1 : 0) << (ps.depth_write ? 1 : 0) << " 0x" << std::hex << ps.depth_func << std::dec << " cull "
            << (ps.cull ? 1 : 0) << " 0x" << std::hex << ps.cull_face << std::dec << " offset " << (ps.polygon_offset ? 1 : 0) << " program "
            << (shader ? shader->mName : std::string("none"));
        state = out.str();
        std::ostringstream u;
        if (shader)
        {
            uniform_text(u, shader, LIGHT, "light");
            uniform_text(u, shader, MAT_PLANE, "mat plane");
            uniform_text(u, shader, MAT_PARAMS, "mat params");
            uniform_text(u, shader, MAT_COLOR, "mat color");
            uniform_text(u, shader, CLIP_PLANE, "clip");
            uniform_text(u, shader, CLIP_SIGN, "clip sign");
        }
        uniforms = u.str();
    }

    // ---- the watch ----

    struct WatchBatch
    {
        LLUUID prim;
        S32 face = 0;
        U32 pass = 0;
        const LLDrawInfo* info = nullptr;   // only looked up in the records' map each frame (never read there); null: gone
        U32 record = 0;                     // its record when the list was made (0: none then)
        U8 last = 0xff;
        std::string last_line;
    };
    struct Watched
    {
        LLUUID root;
        bool from_env = false;
        bool seen = false;          // found in the object list once (its "not here" said once)
        F64 next_repeat = 0.0;
        std::vector<WatchBatch> batches;
    };
    std::vector<Watched> sWatched;
    F64 sNextRefresh = 0.0;
    std::vector<U32> sWatchNumbers;     // fullbright-diag3: the watched batches' vertex buffer numbers (kept for its capacity)
    LLUUID sHoverRoot;
    F64 sHoverSince = 0.0;
    bool sEnvRead = false;

    bool lit_linkset(const LLViewerObject* root)
    {
        auto lit = [](const LLViewerObject* object)
        {
            for (U8 te = 0; te < object->getNumTEs(); ++te)
            {
                const LLTextureEntry* entry = object->getTE(te);
                if (entry && entry->getFullbright())
                {
                    return true;
                }
            }
            return false;
        };
        if (lit(root))
        {
            return true;
        }
        for (const LLPointer<LLViewerObject>& child : root->getChildren())
        {
            if (child.notNull() && lit(child.get()))
            {
                return true;
            }
        }
        return false;
    }

    void watch_add(const LLUUID& root, bool from_env, const char* why)
    {
        for (const Watched& w : sWatched)
        {
            if (w.root == root)
            {
                return;
            }
        }
        if (sWatched.size() >= WATCH_OBJECTS)
        {
            // The oldest one the mouse added gives way (those named by the switch stay).
            auto oldest = std::find_if(sWatched.begin(), sWatched.end(), [](const Watched& w) { return !w.from_env; });
            if (oldest == sWatched.end())
            {
                std::ostringstream line;
                line << "watch: " << root << " (" << why << ") not added, the " << WATCH_OBJECTS << " watched are all named by LLRHI_SCENE_FULLBRIGHT_WATCH";
                detail::logLine(line);
                return;
            }
            sWatched.erase(oldest);
        }
        Watched w;
        w.root = root;
        w.from_env = from_env;
        sWatched.push_back(w);
        std::ostringstream line;
        line << "watch add " << root << " (" << why << "), watching " << sWatched.size() << "/" << WATCH_OBJECTS;
        detail::logLine(line);
    }

    // fullbright-diag3: what the viewer is drawing now, for the vertex pool's drop lines
    // (LLRHI::sDiagDrawContext): the bound program, the scene view, shadow, cube face, HUD.
    const char* draw_context()
    {
        static char text[112];
        if (!on_main_thread())
        {
            return "not the main thread";
        }
        const LLGLSLShader* shader = LLGLSLShader::sCurBoundShaderPtr;
        const U32 view = LLSceneRecords::currentView();
        const char* view_name = view == LLRHI::SCENE_VIEW_MAIN ? "main" : view == LLRHI::SCENE_VIEW_PROBE ? "probe"
                              : view == LLRHI::SCENE_VIEW_MIRROR ? "mirror" : view == LLRHI::SCENE_VIEW_WATER ? "water" : "none";
        snprintf(text, sizeof(text), "%s, view %s%s%s%s", shader ? shader->mName.c_str() : "no program", view_name,
                 LLPipeline::sShadowRender ? ", shadow" : "", gCubeSnapshot ? ", cube" : "", LLPipeline::sRenderingHUDs ? ", hud" : "");
        return text;
    }

    // LLRHI_SCENE_FULLBRIGHT_WATCH: object IDs, comma separated (read once; others ignored).
    void read_env()
    {
        sEnvRead = true;
        const char* env = std::getenv("LLRHI_SCENE_FULLBRIGHT_WATCH");
        if (!env)
        {
            return;
        }
        std::string text(env, strnlen(env, 1024));
        size_t at = 0;
        while (at <= text.size() && sWatched.size() < WATCH_OBJECTS)
        {
            const size_t comma = text.find(',', at);
            std::string item = text.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
            item.erase(0, item.find_first_not_of(" \t"));
            item.erase(item.find_last_not_of(" \t") + 1);
            if (LLUUID::validate(item))
            {
                watch_add(LLUUID(item), true, "LLRHI_SCENE_FULLBRIGHT_WATCH");
            }
            if (comma == std::string::npos)
            {
                break;
            }
            at = comma + 1;
        }
    }

    // The mouse resting on a linkset with a fullbright face for HOVER_SECONDS adds it.
    void hover_poll(F64 now)
    {
        if (!LLSelectMgr::instanceExists())
        {
            return;
        }
        LLSelectNode* node = LLSelectMgr::getInstance()->getHoverNode();
        LLViewerObject* object = node ? node->getObject() : nullptr;
        LLViewerObject* root = object && !object->isDead() ? object->getRootEdit() : nullptr;
        const LLUUID id = root ? root->getID() : LLUUID::null;
        if (id != sHoverRoot)
        {
            sHoverRoot = id;
            sHoverSince = now;
            return;
        }
        if (id.notNull() && now - sHoverSince >= HOVER_SECONDS)
        {
            if (lit_linkset(root))
            {
                watch_add(id, false, "the mouse rested on it");
            }
            sHoverSince = now + 1e9;    // asked once while it stays, lit or not
        }
    }

    // The watched linkset's fullbright batches now (by prim, face and pass; a batch's last state kept).
    void refresh(Watched& w, F64 now)
    {
        LLViewerObject* root = gObjectList.findObject(w.root);
        if (!root || root->isDead())
        {
            w.batches.clear();      // their addresses may be other batches' from now on
            if (w.seen)
            {
                std::ostringstream line;
                line << "watch " << w.root << ": not in the object list now";
                detail::logLine(line);
                w.seen = false;
            }
            return;
        }
        w.seen = true;
        static std::vector<WatchBatch> fresh;   // main thread; kept for their capacity
        static Batches batches;
        static std::vector<LLViewerObject*> prims;
        fresh.clear();
        prims.clear();
        prims.push_back(root);
        for (const LLPointer<LLViewerObject>& child : root->getChildren())
        {
            if (child.notNull() && prims.size() < WATCH_PRIMS)
            {
                prims.push_back(child.get());
            }
        }
        for (LLViewerObject* prim : prims)
        {
            LLDrawable* drawable = prim->mDrawable;
            for (S32 i = 0; drawable && i < drawable->getNumFaces() && fresh.size() < WATCH_BATCHES; ++i)
            {
                const LLFace* face = drawable->getFace(i);
                if (!face)
                {
                    continue;
                }
                detail::faceBatches(*face, batches);
                for (const auto& b : batches)
                {
                    if (!fullbright_pass(b.first) || fresh.size() >= WATCH_BATCHES)
                    {
                        continue;
                    }
                    WatchBatch wb;
                    wb.prim = prim->getID();
                    wb.face = i;
                    wb.pass = b.first;
                    wb.info = b.second;
                    gSceneRecords.diagDrawn(wb.info, wb.record);    // a batch of the face's group now (alive)
                    for (const WatchBatch& old : w.batches)
                    {
                        if (old.prim == wb.prim && old.face == wb.face && old.pass == wb.pass)
                        {
                            wb.last = old.last;
                            wb.last_line = old.last_line;
                            if (old.info != wb.info)
                            {
                                std::ostringstream line;
                                line << "watch " << wb.prim << " face " << wb.face << " " << detail::passName(wb.pass) << ": batch made again";
                                detail::logLine(line);
                            }
                            break;
                        }
                    }
                    fresh.push_back(wb);
                }
            }
        }
        w.batches.swap(fresh);
        // A line per batch when what it shows changed, and every WATCH_REPEAT_SECONDS anyway.
        const bool repeat = now >= w.next_repeat;
        if (repeat)
        {
            w.next_repeat = now + WATCH_REPEAT_SECONDS;
        }
        for (WatchBatch& wb : w.batches)
        {
            U32 record = 0;
            const LLSceneRecords::DiagDrawn drawn = gSceneRecords.diagDrawn(wb.info, record);
            wb.record = record;
            std::ostringstream text;
            text << drawn_name(drawn);
            if (record)
            {
                Facts f;
                gather(*wb.info, record, f);    // alive: the records track it (diagDrawn found it)
                const U32 bits = odd_bits(f);
                text << ", odd";
                for (U32 k = 0; k < ODD_COUNT; ++k)
                {
                    if (bits & (1u << k))
                    {
                        text << " [" << ODD_NAMES[k] << "]";
                    }
                }
                text << ", ";
                write_facts(text, f);
            }
            const std::string now_text = text.str();
            if (repeat || now_text != wb.last_line)
            {
                std::ostringstream line;
                line << "watch " << wb.prim << " face " << wb.face << " " << detail::passName(wb.pass) << ": " << now_text;
                detail::logLine(line);
                wb.last_line = now_text;
            }
        }
    }

    // Every frame: a watched batch's change between the usual way and its record.
    void flips()
    {
        const U32 frame = LLFrameTimer::getFrameCount();
        const F64 now = LLFrameTimer::getElapsedSeconds();
        for (Watched& w : sWatched)
        {
            for (WatchBatch& wb : w.batches)
            {
                if (!wb.info)
                {
                    continue;   // gone until the next list
                }
                U32 record = 0;
                const U8 drawn = (U8)gSceneRecords.diagDrawn(wb.info, record);
                if (wb.record && record && record != wb.record)
                {
                    // Another record at the address: the batch was made again (or another batch has its
                    // address). Not followed until the next list (WATCH_REFRESH_SECONDS).
                    std::ostringstream line;
                    line << "watch " << wb.prim << " face " << wb.face << " " << detail::passName(wb.pass) << ": batch gone (record "
                         << wb.record << " -> " << record << ") at frame " << frame << " (" << now << " s)";
                    detail::logLine(line);
                    wb.info = nullptr;
                    continue;
                }
                wb.record = record ? record : wb.record;
                if (wb.last != 0xff && drawn != wb.last)
                {
                    std::ostringstream line;
                    line << "watch flip " << wb.prim << " face " << wb.face << " " << detail::passName(wb.pass) << ": "
                         << drawn_name((LLSceneRecords::DiagDrawn)wb.last) << " -> " << drawn_name((LLSceneRecords::DiagDrawn)drawn)
                         << " at frame " << frame << " (" << now << " s), record " << record;
                    detail::logLine(line);
                }
                wb.last = drawn;
            }
        }
    }
}

void plus::fullbrightdiag::detail::watchFrame()
{
    if (!sEnvRead)
    {
        read_env();
        LLRHI::sDiagDrawContext = &draw_context;    // fullbright-diag3 (the vertex pool's drop lines)
    }
    const F64 now = LLFrameTimer::getElapsedSeconds();
    hover_poll(now);
    flips();
    if (now < sNextRefresh)
    {
        return;
    }
    sNextRefresh = now + WATCH_REFRESH_SECONDS;
    sWatchNumbers.clear();
    for (Watched& w : sWatched)
    {
        refresh(w, now);
        for (const WatchBatch& wb : w.batches)
        {
            // fullbright-diag3: alive (the list was just made from the faces' draw maps)
            const LLVertexBuffer* vb = wb.info ? wb.info->mVertexBuffer.get() : nullptr;
            const U32 number = vb ? vb->rhiDrawNumber() : 0;
            if (number)
            {
                sWatchNumbers.push_back(number);
            }
        }
    }
    if (LLRHI::sScene)
    {
        LLRHI::sScene->diagWatchNumbers(sWatchNumbers.data(), (U32)sWatchNumbers.size());     // fullbright-diag3
    }
}

void plus::fullbrightdiag::detail::scanFrame()
{
    Scan& s = sScan;
    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (s.cursor >= s.list.size() && now >= s.next_scan)
    {
        s.next_scan = now + SCAN_SECONDS;
        gSceneRecords.diagFullbrightDrawn(s.list, SCAN_BATCHES);
        s.cursor = 0;
        ++s.scans;
    }
    static Facts facts;     // main thread (its members hold no memory of their own)
    for (U32 n = 0; n < SCAN_PER_FRAME && s.cursor < s.list.size(); ++n, ++s.cursor)
    {
        const LLDrawInfo* info = s.list[s.cursor].first;
        U32 record = 0;
        // Still tracked (alive) and still drawn from its record by the last main view.
        if (gSceneRecords.diagDrawn(info, record) != LLSceneRecords::DIAG_RECORDS)
        {
            continue;
        }
        gather(*info, record, facts);
        if (!facts.info.known || !fullbright_pass(facts.info.pass))
        {
            continue;   // another batch at a listed address since (not a fullbright one)
        }
        const U32 bits = odd_bits(facts);
        ++s.checked;
        s.place_overflow = s.place_overflow || (facts.place_known && facts.place.overflow);
        if (!bits)
        {
            ++s.clean;
            continue;
        }
        for (U32 k = 0; k < ODD_COUNT; ++k)
        {
            s.hits[k] += (bits >> k) & 1;
        }
        if (s.odd_lines >= ODD_LINES)
        {
            continue;
        }
        // Logged for this batch and record already (asked before its face is looked for)?
        if (s.logged_batches.size() >= LOGGED_BATCHES_MAX)
        {
            s.logged_batches.clear();   // (then the object x face keys below still keep lines from repeating)
        }
        bool fresh_batch = false;
        for (U32 k = 0; k < ODD_COUNT; ++k)
        {
            if (bits & (1u << k))
            {
                fresh_batch = s.logged_batches.insert(batch_key(info, record, k)).second || fresh_batch;
            }
        }
        if (!fresh_batch)
        {
            continue;
        }
        S32 face_index = -1;
        const LLFace* face = detail::faceOf(*info, gSceneRecords.diagGroupOf(info), face_index);
        const LLViewerObject* object = face ? face->getViewerObject() : nullptr;
        const LLUUID id = object ? object->getID() : LLUUID::null;
        bool fresh = false;
        for (U32 k = 0; k < ODD_COUNT; ++k)
        {
            if (bits & (1u << k))
            {
                fresh = s.logged.insert(hash_key(id, face_index, k)).second || fresh;
            }
        }
        if (!fresh)
        {
            continue;   // logged for these checks already
        }
        ++s.odd_lines;
        std::ostringstream line;
        line << "odd " << s.odd_lines << "/" << ODD_LINES << ":";
        for (U32 k = 0; k < ODD_COUNT; ++k)
        {
            if (bits & (1u << k))
            {
                line << " [" << ODD_NAMES[k] << "]";
            }
        }
        line << " object " << id << " face " << face_index << " root "
             << (object && object->getRootEdit() ? object->getRootEdit()->getID() : LLUUID::null) << " pass "
             << detail::passName(facts.info.pass) << "; ";
        write_facts(line, facts);
        detail::logLine(line);
    }
    if (now < s.next_sum)
    {
        return;
    }
    s.next_sum = now + SUM_SECONDS;
    std::ostringstream line;
    line << "sum: scans " << s.scans << ", batches checked " << s.checked << " (clean " << s.clean << "), found wrong:";
    for (U32 k = 0; k < ODD_COUNT; ++k)
    {
        line << " " << ODD_NAMES[k] << " " << s.hits[k];
    }
    line << "; odd lines " << s.odd_lines << "/" << ODD_LINES << "; watching " << sWatched.size() << " (" << sWatchNumbers.size()
         << " batches' numbers)"
         << (s.place_overflow ? "; unseen-write marks OVERFLOWED (unseen write unknown from then on)" : "");
    detail::logLine(line);
    // fullbright-diag3: the vertex pool's place drops by reason.
    const std::string drops = LLRHI::sScene ? LLRHI::sScene->diagDropSummary() : std::string();
    if (!drops.empty())
    {
        std::ostringstream drop_line;
        drop_line << "sum: " << drops;
        detail::logLine(drop_line);
    }
    for (U32 way = 0; way < 2; ++way)
    {
        if (!sPassSample[way].samples)
        {
            continue;
        }
        std::ostringstream pass;
        // The state compared (not the uniforms); the two ways' samples come at other times.
        pass << "sum: fullbright pass " << (way ? "from the records" : "the usual way") << ": " << sPassSample[way].last
             << (way && sPassSample[0].samples ? (sPassSample[0].last == sPassSample[1].last ? " (state same as the usual way)" : " (state DIFFERS from the usual way)") : "")
             << "; uniforms" << sPassSample[way].uniforms;
        detail::logLine(pass);
    }
}

void plus::fullbrightdiag::passEntry(U32 pass, bool from_records, LLGLSLShader* shader)
{
    PassSample& sample = sPassSample[from_records ? 1 : 0];
    const F64 now = LLFrameTimer::getElapsedSeconds();
    if (now < sample.next)
    {
        return;
    }
    sample.next = now + 1.0;
    static std::string state, uniforms;     // main thread; kept for their capacity
    pass_state_text(shader, state, uniforms);
    ++sample.samples;
    if (state == sample.last && uniforms == sample.uniforms)
    {
        return;
    }
    sample.last.swap(state);
    sample.uniforms.swap(uniforms);
    if (sPassLines < PASS_LINES)
    {
        ++sPassLines;
        std::ostringstream line;
        line << "pass " << detail::passName(pass) << " " << (from_records ? "from the records" : "the usual way") << ": " << sample.last
             << "; uniforms" << sample.uniforms;
        detail::logLine(line);
    }
}
