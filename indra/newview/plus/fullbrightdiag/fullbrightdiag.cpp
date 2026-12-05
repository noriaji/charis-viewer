/**
 * @file fullbrightdiag.cpp
 * @brief LLRHI_SCENE_FULLBRIGHT_DIAG (research/419): see fullbrightdiag.h.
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
#include "llimagegl.h"
#include "llmaterial.h"
#include "llmeshrepository.h"
#include "llrhi.h"
#include "llrhihash.h"
#include "llrhiscene.h"
#include "llscenerecords.h"
#include "llselectmgr.h"
#include "llspatialpartition.h"
#include "llvertexbuffer.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerregion.h"
#include "llviewertexture.h"
#include "llviewertextureanim.h"
#include "llvolume.h"
#include "llvovolume.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <unordered_set>
#include <vector>

const bool plus::fullbrightdiag::sOn = LLRHI::envSet("LLRHI_SCENE_FULLBRIGHT_DIAG");

namespace
{
    constexpr U32 MAX_PRIMS = 16;       // of a linkset, per dump (those with a fullbright or glowing face first)
    constexpr U32 MAX_NAME = 63;        // characters of a name in a line
    constexpr U32 MADE_SCANS = 4000;    // group walks of recordMade for the whole run (its lines may run out later)
    constexpr U32 MAX_FACES = 16;       // of a prim, per dump
    constexpr F64 SELECT_POLL_SECONDS = 0.5;

    // The render types from PASS_SIMPLE on (LLRenderPass's enum, in its order).
    const char* const PASS_NAMES[] = {
        "SIMPLE", "SIMPLE_RIGGED", "GRASS", "FULLBRIGHT", "FULLBRIGHT_RIGGED", "INVISIBLE", "INVISIBLE_RIGGED",
        "INVISI_SHINY", "INVISI_SHINY_RIGGED", "FULLBRIGHT_SHINY", "FULLBRIGHT_SHINY_RIGGED", "SHINY",
        "SHINY_RIGGED", "BUMP", "BUMP_RIGGED", "POST_BUMP", "POST_BUMP_RIGGED", "MATERIAL", "MATERIAL_RIGGED",
        "MATERIAL_ALPHA", "MATERIAL_ALPHA_RIGGED", "MATERIAL_ALPHA_MASK", "MATERIAL_ALPHA_MASK_RIGGED",
        "MATERIAL_ALPHA_EMISSIVE", "MATERIAL_ALPHA_EMISSIVE_RIGGED", "SPECMAP", "SPECMAP_RIGGED", "SPECMAP_BLEND",
        "SPECMAP_BLEND_RIGGED", "SPECMAP_MASK", "SPECMAP_MASK_RIGGED", "SPECMAP_EMISSIVE",
        "SPECMAP_EMISSIVE_RIGGED", "NORMMAP", "NORMMAP_RIGGED", "NORMMAP_BLEND", "NORMMAP_BLEND_RIGGED",
        "NORMMAP_MASK", "NORMMAP_MASK_RIGGED", "NORMMAP_EMISSIVE", "NORMMAP_EMISSIVE_RIGGED", "NORMSPEC",
        "NORMSPEC_RIGGED", "NORMSPEC_BLEND", "NORMSPEC_BLEND_RIGGED", "NORMSPEC_MASK", "NORMSPEC_MASK_RIGGED",
        "NORMSPEC_EMISSIVE", "NORMSPEC_EMISSIVE_RIGGED", "GLOW", "GLOW_RIGGED", "GLTF_GLOW", "GLTF_GLOW_RIGGED",
        "ALPHA", "ALPHA_RIGGED", "ALPHA_MASK", "ALPHA_MASK_RIGGED", "FULLBRIGHT_ALPHA_MASK",
        "FULLBRIGHT_ALPHA_MASK_RIGGED", "ALPHA_INVISIBLE", "ALPHA_INVISIBLE_RIGGED", "GLTF_PBR", "GLTF_PBR_RIGGED",
        "GLTF_PBR_ALPHA_MASK", "GLTF_PBR_ALPHA_MASK_RIGGED",
    };
    static_assert(LL_ARRAY_SIZE(PASS_NAMES) == LLRenderPass::NUM_RENDER_TYPES - LLRenderPass::PASS_SIMPLE,
                  "a name per render type from PASS_SIMPLE on");

    const char* pass_name(U32 pass)
    {
        return pass >= LLRenderPass::PASS_SIMPLE && pass < LLRenderPass::NUM_RENDER_TYPES ? PASS_NAMES[pass - LLRenderPass::PASS_SIMPLE]
                                                                                           : "?";
    }

    // The vertex buffer's attributes, as letters: V position, N normal, C colour, E emissive
    // (glow), 0-3 texture coordinates, T tangent, W weight, 4 weight4, K cloth weight,
    // J joint, I texture index.
    std::string format_letters(U32 mask)
    {
        struct Bit
        {
            U32 bit;
            char letter;
        };
        static const Bit BITS[] = {
            { LLVertexBuffer::MAP_VERTEX, 'V' },       { LLVertexBuffer::MAP_NORMAL, 'N' },     { LLVertexBuffer::MAP_COLOR, 'C' },
            { LLVertexBuffer::MAP_EMISSIVE, 'E' },     { LLVertexBuffer::MAP_TEXCOORD0, '0' },  { LLVertexBuffer::MAP_TEXCOORD1, '1' },
            { LLVertexBuffer::MAP_TEXCOORD2, '2' },    { LLVertexBuffer::MAP_TEXCOORD3, '3' },  { LLVertexBuffer::MAP_TANGENT, 'T' },
            { LLVertexBuffer::MAP_WEIGHT, 'W' },       { LLVertexBuffer::MAP_WEIGHT4, '4' },    { LLVertexBuffer::MAP_CLOTHWEIGHT, 'K' },
            { LLVertexBuffer::MAP_JOINT, 'J' },        { LLVertexBuffer::MAP_TEXTURE_INDEX, 'I' },
        };
        std::string out;
        for (const Bit& b : BITS)
        {
            if (mask & b.bit)
            {
                out += b.letter;
            }
        }
        return out;
    }

    // Whether the batch draws the face's indices (same vertex buffer, the face's index range inside the batch's).
    bool batch_holds(const LLDrawInfo& info, const LLFace& face)
    {
        if (info.mVertexBuffer.get() != face.getVertexBuffer() || face.getIndicesCount() == 0)
        {
            return false;
        }
        const U64 start = (U64)face.getIndicesStart();
        return start >= info.mOffset && start + face.getIndicesCount() <= (U64)info.mOffset + info.mCount;
    }

    void texture_brief(std::ostringstream& out, const LLViewerTexture* texture)
    {
        if (!texture)
        {
            out << "none";
            return;
        }
        out << texture->getID();
        const LLImageGL* image = texture->getGLTexture();
        if (!image)
        {
            out << " (no image)";
            return;
        }
        out << " (" << image->getWidth() << "x" << image->getHeight() << " c" << (U32)image->getComponents() << " discard "
            << image->getDiscardLevel() << " gl " << image->getTexName() << " number " << image->rhiTex().id
            << (image->getIsAlphaMask() ? " mask" : "") << ")";
    }

    // A batch as it is now, and what the scene's records hold of it.
    void describe_batch(std::ostringstream& out, const LLDrawInfo& info, U32 pass)
    {
        const LLImageGL* image = info.mTexture.notNull() ? info.mTexture->getGLTexture() : nullptr;
        out << "batch " << pass_name(pass) << ": texture number now " << (image ? image->rhiTex().id : 0u) << ", list "
            << info.mTextureList.size() << ", indices " << info.mCount << " from " << info.mOffset << ", verts " << info.mStart << "-"
            << info.mEnd << ", legacy material " << (info.mMaterial.notNull() ? 1 : 0) << " mask " << info.mShaderMask << ", pbr "
            << (info.mGLTFMaterial.notNull() ? 1 : 0) << ", fullbright " << (info.mFullbright ? 1 : 0) << ", glow "
            << (info.mHasGlow ? 1 : 0) << ", texture matrix " << (info.mTextureMatrix ? 1 : 0) << ", model matrix kind "
            << (U32)info.mRHIMatrixKind << (info.mModelMatrix ? "" : " (none)") << ", extents " << (info.mHasExtents ? 1 : 0)
            << ", band " << (U32)info.mBandKind << ", rigged " << (info.mAvatar.notNull() || info.mSkinInfo ? 1 : 0);
        if (info.mTextureMatrix)
        {
            const F32* m = &info.mTextureMatrix->mMatrix[0][0];
            out << ", texture matrix words";
            for (U32 k = 0; k < 16; ++k)
            {
                out << " " << m[k];
            }
        }
        LLSceneRecords::DiagInfo d;
        if (!gSceneRecords.diagInfo(info, d))
        {
            out << "; records: none kept";
            return;
        }
        out << "; records: record " << d.record << (d.pending ? " (waiting)" : "") << (*d.refused ? ", refused " : "") << d.refused
            << ", pass " << d.pass << ", texture numbers " << d.textures[0] << "/" << d.textures[1] << "/" << d.textures[2]
            << (image && d.record && d.textures[0] != image->rhiTex().id ? " (DIFFERS from now)" : "") << ", model row "
            << d.model_slot << ", uv row " << d.texture_slot << ", described now ";
        if (!d.record)
        {
            out << "(no record)";
        }
        else
        {
            out << (d.desc_now ? (d.desc_same ? "same" : "DIFFERS") : "refused ") << d.why_now << ", model row "
                << (d.model_same ? "same" : "DIFFERS") << ", uv row " << (d.uv_same ? "same" : "DIFFERS");
        }
        out << ", group " << d.group_id << " (records "
            << d.group_records << ", waiting " << d.group_pending << ", refused " << d.group_refused << ", resident "
            << (d.resident ? 1 : 0) << ", drawable " << (d.group_drawable ? 1 : 0) << "), last main view: pass cut "
            << (d.pass_cut_main ? 1 : 0) << ", group cut " << (d.cut_main ? 1 : 0) << " -> "
            << (d.pass_cut_main && d.cut_main ? "DRAWN FROM THE RECORDS" : "drawn the usual way") << ", scene drawing "
            << (d.scene_drawing ? 1 : 0);
        if (d.record && LLRHI::sScene)
        {
            out << "; " << LLRHI::sScene->describeRecord(d.record);
        }
    }

    // A face of an object: its texture entry, its geometry and the passes it is in (its group's draw map).
    void describe_face(std::ostringstream& out, const LLFace& face, U32 index)
    {
        const LLTextureEntry* te = face.getTextureEntry();
        LLVertexBuffer* vb = face.getVertexBuffer();
        out << "face " << index << ": texture ";
        texture_brief(out, face.getTexture());
        if (te)
        {
            const LLMaterial* mat = te->getMaterialParams().get();
            const LLColor4& c = te->getColor();
            out << ", te texture " << te->getID() << ", fullbright " << (U32)te->getFullbright() << ", glow " << te->getGlow()
                << ", color " << c.mV[0] << "," << c.mV[1] << "," << c.mV[2] << "," << c.mV[3] << ", legacy material "
                << (mat ? 1 : 0) << " alpha mode " << (mat ? (S32)mat->getDiffuseAlphaMode() : -1) << ", pbr "
                << (te->getGLTFRenderMaterial() ? 1 : 0) << ", bump " << (U32)te->getBumpmap() << ", shiny " << (U32)te->getShiny();
        }
        out << ", media " << (face.hasMedia() ? 1 : 0) << ", texture anim " << (face.isState(LLFace::TEXTURE_ANIM) ? 1 : 0)
            << ", pool " << face.getPoolType() << ", texture index " << (U32)face.getTextureIndex() << ", virtual size "
            << face.getVirtualSize();
        if (!vb)
        {
            out << ", no vertex buffer";
            return;
        }
        out << "; buffer number " << vb->rhiDrawNumber() << " format " << format_letters(vb->getTypeMask()) << " ("
            << vb->getNumVerts() << " verts, " << vb->getNumIndices() << " indices, "
            << (vb->getIndicesType() == GL_UNSIGNED_INT ? "i32" : "i16") << "), face verts " << face.getGeomCount() << " at "
            << face.getGeomIndex() << ", indices " << face.getIndicesCount() << " at " << face.getIndicesStart();
    }

    // The batches of the face's group that draw the face, by pass.
    void face_batches(const LLFace& face, std::vector<std::pair<U32, const LLDrawInfo*>>& out)
    {
        out.clear();
        const LLDrawable* drawable = face.getDrawable();
        const LLSpatialGroup* group = drawable ? drawable->getSpatialGroup() : nullptr;
        if (!group)
        {
            return;
        }
        for (const auto& kv : group->mDrawMap)
        {
            for (const LLPointer<LLDrawInfo>& info : kv.second)
            {
                if (info.notNull() && batch_holds(*info, face))
                {
                    out.emplace_back(kv.first, info.get());
                }
            }
        }
    }

    // A name from the objects' properties or the region (other people's text) as it goes in a
    // line: control characters as '?', at most MAX_NAME characters.
    std::string safe_text(const std::string& text)
    {
        std::string out = text.substr(0, MAX_NAME);
        for (char& c : out)
        {
            const unsigned char u = (unsigned char)c;
            c = (u < 0x20 || u == 0x7f) ? '?' : c;
        }
        if (text.size() <= MAX_NAME)
        {
            return out;
        }
        // Cut before the last character, which may have been cut in the middle (UTF-8).
        while (!out.empty() && ((unsigned char)out.back() & 0xC0) == 0x80)
        {
            out.pop_back();
        }
        if (!out.empty() && (unsigned char)out.back() >= 0xC0)
        {
            out.pop_back();
        }
        return out + "...";
    }

    void log_line(const std::ostringstream& out)
    {
        LL_INFOS("FullbrightDiag") << "[fbdiag] " << out.str() << LL_ENDL;
    }

    // The face's passes in one line, then a line per batch of the scene's passes.
    void dump_face(const char* head, const LLFace& face, U32 index, std::vector<std::pair<U32, const LLDrawInfo*>>& batches)
    {
        std::ostringstream line;
        line << head;
        describe_face(line, face, index);
        face_batches(face, batches);
        line << "; passes";
        for (const auto& b : batches)
        {
            line << " " << pass_name(b.first);
        }
        if (batches.empty())
        {
            line << " (none: not in its group's draw map)";
        }
        log_line(line);
        for (const auto& b : batches)
        {
            if (!LLSceneRecords::targetPass(b.first))
            {
                continue;   // not a pass the records hold (bump, shiny, alpha's own way)
            }
            std::ostringstream batch;
            batch << head << "  ";
            describe_batch(batch, *b.second, b.first);
            log_line(batch);
        }
    }

    // --- made ------------------------------------------------------------------------

    U32 sMadeLines = 0;
    U32 sMadeScans = 0;
    std::unordered_set<U64> sMadeFaces;     // a hash of the object's id and the face's index (once each)

    U64 face_key(const LLUUID& id, S32 face)
    {
        U64 h = LLRHI::fnv1a(LLRHI::FNV1A_BASIS_SHORT, id.mData, sizeof(id.mData));
        return LLRHI::fnv1a(h, &face, sizeof(face));
    }

    // --- select ----------------------------------------------------------------------

    U32 sDumps = 0;
    U64 sSelectionSeen = 0;
    F64 sNextPoll = 0.0;

    // The selection as a hash: its first root's id, its node count and how many have their
    // properties (names) yet. 0: nothing selected.
    U64 selection_key(LLObjectSelection* selection, LLViewerObject*& root)
    {
        root = selection ? selection->getFirstRootObject(true) : nullptr;
        if (!root)
        {
            return 0;
        }
        U32 nodes = 0, valid = 0;
        for (LLObjectSelection::iterator it = selection->begin(); it != selection->end(); ++it)
        {
            ++nodes;
            valid += (*it)->mValid ? 1 : 0;
        }
        const LLUUID& id = root->getID();
        U64 h = LLRHI::FNV1A_BASIS_SHORT;
        h = LLRHI::fnv1a(h, id.mData, sizeof(id.mData));
        h = LLRHI::fnv1a(h, &nodes, sizeof(nodes));
        h = LLRHI::fnv1a(h, &valid, sizeof(valid));
        return h ? h : 1;
    }

    // Whether a face of the object is fullbright or glows (dumped first).
    bool lit(const LLViewerObject* object)
    {
        for (U8 te = 0; te < object->getNumTEs(); ++te)
        {
            const LLTextureEntry* entry = object->getTE(te);
            if (entry && (entry->getFullbright() || entry->getGlow() > 0.f))
            {
                return true;
            }
        }
        return false;
    }

    void dump_prim(LLObjectSelection* selection, LLViewerObject* object, U32 n, std::vector<std::pair<U32, const LLDrawInfo*>>& batches)
    {
        LLSelectNode* node = selection->findNode(object);
        std::ostringstream line;
        line << " prim " << n << (object->getRootEdit() == object ? " (root)" : n ? "" : " (a part selected alone)") << " \""
             << (node && node->mValid ? safe_text(node->mName) : std::string("(name not received)")) << "\" "
             << object->getID() << " local " << object->getLocalID() << ", pcode " << (U32)object->getPCode() << ", TEs "
             << (U32)object->getNumTEs() << ", scripted " << (object->flagScripted() ? 1 : 0) << ", attachment "
             << (object->isAttachment() ? 1 : 0);
        LLVOVolume* vobj = dynamic_cast<LLVOVolume*>(object);
        if (vobj && vobj->getVolume())
        {
            const LLVolumeParams& params = vobj->getVolume()->getParams();
            const LLVolume* volume = vobj->getVolume();
            line << ", mesh " << (vobj->isMesh() ? 1 : 0) << " asset " << params.getSculptID() << " sculpt type "
                 << (U32)params.getSculptType() << ", LOD now " << vobj->getLOD() << " (faces now " << volume->getNumVolumeFaces() << ")";
            if (vobj->isMesh())
            {
                // Which LOD each asks for is there (the mesh's header; its LOD as asked while the header
                // is not loaded): the faces of the others are not loaded. Main thread, as LLVOVolume::setVolume.
                line << ", LOD there for 0..3 (as asked while the header is not loaded):";
                for (S32 lod = 0; lod < 4; ++lod)
                {
                    line << " " << gMeshRepo.getActualMeshLOD(params, lod);
                }
            }
            line << ", light " << (vobj->getIsLight() ? 1 : 0) << ", flexible " << (vobj->isFlexible() ? 1 : 0) << ", texture anim "
                 << (vobj->mTextureAnimp ? (S32)vobj->mTextureAnimp->mMode : -1);
            for (S32 f = 0; f < volume->getNumVolumeFaces() && f < (S32)MAX_FACES; ++f)
            {
                const LLVolumeFace& vf = volume->getVolumeFace(f);
                line << (f ? " " : ", volume faces (verts/indices):") << " " << vf.mNumVertices << "/" << vf.mNumIndices;
            }
        }
        LLDrawable* drawable = object->mDrawable;
        if (drawable)
        {
            LLSpatialGroup* group = drawable->getSpatialGroup();
            const LLSpatialPartition* part = group ? group->getSpatialPartition() : nullptr;
            line << ", drawable " << (drawable->isActive() ? "active" : "static")
                 << (drawable->isState(LLDrawable::ANIMATED_CHILD) ? " animated child" : "") << ", faces " << drawable->getNumFaces()
                 << ", partition " << (part ? (S32)part->mPartitionType : -1) << ", group batches "
                 << (group ? (U32)group->mDrawMap.size() : 0u) << " passes";
        }
        log_line(line);
        if (!drawable)
        {
            return;
        }
        for (S32 i = 0; i < drawable->getNumFaces() && i < (S32)MAX_FACES; ++i)
        {
            const LLFace* face = drawable->getFace(i);
            if (face)
            {
                dump_face("  ", *face, (U32)i, batches);
            }
        }
    }

    void dump_selection(LLObjectSelection* selection, LLViewerObject* root)
    {
        ++sDumps;
        static LLCachedControl<bool> depth_pre_pass(gSavedSettings, "RenderDepthPrePass", false);
        static const char* const fullbright_env = std::getenv("LLRHI_SCENE_FULLBRIGHT");
        LLViewerRegion* region = root->getRegion();
        const LLVector3 pos = root->getPositionRegion();
        std::ostringstream line;
        line << "select " << sDumps << "/" << plus::fullbrightdiag::SELECT_DUMPS << ": head " << root->getID() << " in "
             << (region ? safe_text(region->getName()) : std::string("?")) << " at " << pos.mV[0] << "," << pos.mV[1] << ","
             << pos.mV[2] << ", prims " << (1 + root->getChildren().size()) << "; RenderDepthPrePass " << (depth_pre_pass ? 1 : 0)
             << ", LLRHI_SCENE_FULLBRIGHT " << (fullbright_env ? fullbright_env : "(unset: cut)") << ", scene drawing "
             << (LLRHI::sScene && LLRHI::sScene->drawing() ? 1 : 0);
        log_line(line);
        static std::vector<std::pair<U32, const LLDrawInfo*>> batches;     // main thread; kept for its capacity
        // The linkset's prims (n: the selection's head 0, the root or a part selected alone with Edit
        // Linked Parts, then its children in their order), those with a fullbright or glowing face
        // first, MAX_PRIMS of them.
        std::vector<std::pair<LLViewerObject*, U32>> prims;
        prims.emplace_back(root, 0u);
        U32 n = 1;
        for (const LLPointer<LLViewerObject>& child : root->getChildren())
        {
            if (child.notNull())
            {
                prims.emplace_back(child.get(), n);
            }
            ++n;
        }
        std::stable_partition(prims.begin(), prims.end(), [](const std::pair<LLViewerObject*, U32>& p) { return lit(p.first); });
        for (size_t i = 0; i < prims.size(); ++i)
        {
            if (i >= MAX_PRIMS)
            {
                std::ostringstream more;
                more << " (" << (prims.size() - i) << " prims more not shown: select the one to see with Edit Linked Parts)";
                log_line(more);
                break;
            }
            dump_prim(selection, prims[i].first, prims[i].second, batches);
        }
    }
}

namespace
{
    // The selection's dump when it changed (at most twice a second).
    void select_poll()
    {
        if (sDumps >= plus::fullbrightdiag::SELECT_DUMPS)
        {
            return;
        }
        const F64 now = LLFrameTimer::getElapsedSeconds();
        if (now < sNextPoll)
        {
            return;
        }
        sNextPoll = now + SELECT_POLL_SECONDS;
        if (!LLSelectMgr::instanceExists())
        {
            return;
        }
        LLObjectSelectionHandle selection = LLSelectMgr::getInstance()->getSelection();
        LLViewerObject* root = nullptr;
        const U64 key = selection_key(selection.get(), root);
        if (key == sSelectionSeen)
        {
            return;
        }
        sSelectionSeen = key;
        if (root && !root->isDead())
        {
            dump_selection(selection.get(), root);
        }
    }
}

void plus::fullbrightdiag::frame()
{
    detail::watchFrame();   // fullbright-diag2: the watched objects (hover, LLRHI_SCENE_FULLBRIGHT_WATCH)
    detail::scanFrame();    // fullbright-diag2: the checks of the batches drawn from the records
    select_poll();
}

// fullbright-diag2: the helpers fullbrightwatch.cpp shares (fullbrightdiag_internal.h).
const char* plus::fullbrightdiag::detail::passName(U32 pass)
{
    return pass_name(pass);
}

bool plus::fullbrightdiag::detail::batchHolds(const LLDrawInfo& info, const LLFace& face)
{
    return batch_holds(info, face);
}

void plus::fullbrightdiag::detail::logLine(const std::ostringstream& out)
{
    log_line(out);
}

void plus::fullbrightdiag::detail::faceBatches(const LLFace& face, std::vector<std::pair<U32, const LLDrawInfo*>>& out)
{
    face_batches(face, out);
}

const LLFace* plus::fullbrightdiag::detail::faceOf(const LLDrawInfo& info, LLSpatialGroup* group, S32& index)
{
    index = -1;
    if (!group)
    {
        return nullptr;
    }
    for (LLSpatialGroup::element_iter it = group->getDataBegin(); it != group->getDataEnd(); ++it)
    {
        LLDrawable* drawable = (LLDrawable*)(*it)->getDrawable();
        for (S32 i = 0; drawable && i < drawable->getNumFaces(); ++i)
        {
            const LLFace* face = drawable->getFace(i);
            if (face && face->getViewerObject() && batch_holds(info, *face))
            {
                index = i;
                return face;
            }
        }
    }
    return nullptr;
}

void plus::fullbrightdiag::recordMade(const LLDrawInfo& info, LLSpatialGroup* group)
{
    if (sMadeLines >= MADE_LINES || sMadeScans >= MADE_SCANS || !group)
    {
        return;
    }
    ++sMadeScans;
    static std::vector<std::pair<U32, const LLDrawInfo*>> batches;     // main thread; kept for its capacity
    for (LLSpatialGroup::element_iter it = group->getDataBegin(); it != group->getDataEnd() && sMadeLines < MADE_LINES; ++it)
    {
        LLDrawable* drawable = (LLDrawable*)(*it)->getDrawable();
        if (!drawable)
        {
            continue;
        }
        for (S32 i = 0; i < drawable->getNumFaces(); ++i)
        {
            const LLFace* face = drawable->getFace(i);
            if (!face || !batch_holds(info, *face))
            {
                continue;
            }
            const LLViewerObject* object = face->getViewerObject();
            if (!object)
            {
                continue;
            }
            if (!sMadeFaces.insert(face_key(object->getID(), i)).second)
            {
                continue;
            }
            const LLViewerRegion* region = object->getRegion();
            const LLVector3 pos = object->getPositionRegion();
            std::ostringstream line;
            line << "made " << (sMadeLines + 1) << "/" << MADE_LINES << ": object " << object->getID() << " in "
                 << (region ? safe_text(region->getName()) : std::string("?")) << " at " << pos.mV[0] << "," << pos.mV[1] << "," << pos.mV[2]
                 << " root " << (object->getRootEdit() ? object->getRootEdit()->getID() : LLUUID::null);
            log_line(line);
            dump_face("  ", *face, (U32)i, batches);
            ++sMadeLines;
            if (sMadeLines >= MADE_LINES)
            {
                break;
            }
        }
    }
}
