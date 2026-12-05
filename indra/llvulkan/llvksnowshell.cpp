/**
 * @file llvksnowshell.cpp
 * @brief The far shell of the snow (research/421 sections 3, 4): the land's patches drawn again, raised by the
 *        snow's height, into the G-buffer after the snow's mesh (the same pass, no barrier and no new target);
 *        and the pipeline state the shell and the mesh share.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Charis Viewer Source Code
 * Copyright (C) 2026, Charis Viewer contributors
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

#include "linden_common.h"

#include "llvksnowshell.h"

#include "llglheaders.h"
#include "llrhi.h"
#include "llrhisnow.h"
#include "llvkdevice.h"
#include "llvkfullscreen.h"
#include "llvkshader.h"
#include "llvksnow.h"
#include "llvksnowmesh.h"
#include "llvktracker.h"
#include "llvkwetlook.h"

#include "vk_mem_alloc.h"
#include "llvkdispatch.h"     // after VMA: it declares members with Vulkan function names

#include <cmath>
#include <cstring>
#include <map>
#include <string>

namespace
{
    // What both stages read besides the mesh's block: one patch's draw. The model is the region's render matrix
    // (the patch's local -> agent; a translation).
    const char* const SHELL_PUSH = R"GLSL(
layout(push_constant) uniform ShellPush
{
    mat4 model;     // the patch's local -> agent
    vec4 snow;      // x: the snow's greatest height (m), y: the cover, zw: the camera's agent x, y
    vec4 shell;     // x: the patch's region's water height (the patch's own z), y: from where (m) the shell comes in, z: where it ends
} pc;

// The thinnest snow the shell draws: 2.5 cm, and 0.05 % of the distance past 50 m (a layer under a pixel's depth step
// would only flicker against the land, which is drawn after it with LEQUAL). plus/snow/snow.cpp's SHELL_LEAST_SLOPE is the 0.0005.
float shellLeast(float dist)
{
    return max(0.025, 0.0005 * dist);
}
)GLSL";

    const char* const SHELL_VERTEX_HEAD = R"GLSL(#version 450
layout(location = 0) in vec4 in_position;       // the patch's vertex, local (w: unused)
layout(location = 1) in vec4 in_normal;

layout(location = 0) out vec3 vary_eye;         // as the mesh's vertex stage's
layout(location = 1) out vec2 vary_world;
layout(location = 2) out vec3 vary_normal;
layout(location = 3) out float vary_height;
)GLSL";

    // Section 4.1: the height of the snow over the land at a vertex: height x cover x the share by the noise (the swell
    // and the thin cover's patches while the land's vertices are close enough to hold them, their mean beyond: a
    // vertex 8 m from the next cannot hold a 2 m noise; the fragment stage cuts the patches) x how flat the land lies
    // x the shell's coming in and going out; at most twice the vertex's height over the water (the snow lies on the
    // shore at the angle of repose). A vertex under the thinnest layer goes EDGE_SINK under the land.
    const char* const SHELL_VERTEX_BODY = R"GLSL(
const float EDGE_SINK = 0.02;           // LLRHI::SNOW_MESH_EDGE_SINK
const float COMES_IN = 4.0;             // m the shell comes in over
const float WATER_MARGIN = 0.03;        // m
// The land's vertex spacing as LLSurfacePatch::updateVisibility has it at RenderTerrainLODFactor 1, without its steps: 0.15 x
// (the distance - 11.3 m) in 1 to 32 m (the land's own is the largest power of two under that); the noise is held from
// DETAIL_FROM to DETAIL_TO m of it.
const float LOD_SHARE = 0.15;
const float LOD_FIRST = 11.3;
const float DETAIL_FROM = 2.0;
const float DETAIL_TO = 8.0;

// The patches' share at a noise of one half: what a vertex holds when it cannot hold the noise.
float meanShare(float cover)
{
    float ragged = SNOW_RAGGED * smoothstep(0.0, 0.2, cover);
    return smoothstep(0.0, SNOW_EDGE * PATCH_EDGE_SCALE, cover * SNOW_THICKNESS - 0.5 * ragged);
}

void main()
{
    vec3 agent = (pc.model * vec4(in_position.xyz, 1.0)).xyz;
    vec3 normal = normalize(mat3(pc.model) * in_normal.xyz);
    float reach = length(agent.xy - pc.snow.zw);
    vec2 world = agent.xy + u.params.xy;
    float cover = pc.snow.y;
    float spacing = exp2(clamp(log2(max(LOD_SHARE * (reach - LOD_FIRST), 1.0)), 0.0, 5.0));    // (continuous: the land's steps are not seen from here)
    float detail = 1.0 - smoothstep(DETAIL_FROM, DETAIL_TO, spacing);
    float share = meanShare(cover);
    if (detail > 0.0)       // (not while the shell stands past 65 m, SHELL_NEAR is 80: the noise comes in when it comes nearer)
    {
        share = mix(share, swellAt(world) * snowPatches(world, cover), detail);
    }
    float h = pc.snow.x * cover * share * smoothstep(SNOW_FLAT_LOW, SNOW_FLAT_HIGH, normal.z);
    h *= smoothstep(pc.shell.y, pc.shell.y + COMES_IN, reach) * (1.0 - smoothstep(0.8 * pc.shell.z, pc.shell.z, reach));
    h = clamp(min(h, (in_position.z - pc.shell.x - WATER_MARGIN) * 2.0), 0.0, 1.0);
    bool sunk = h < shellLeast(length((u.view * vec4(agent, 1.0)).xyz));
    vec3 top = agent + vec3(0.0, 0.0, sunk ? -EDGE_SINK : h);
    vec4 eye = u.view * vec4(top, 1.0);
    gl_Position = u.view_proj * vec4(top, 1.0);
    vary_eye = eye.xyz;
    vary_world = world;
    vary_normal = normal;
    vary_height = sunk ? 0.0 : h;
}
)GLSL";

    // In front of the mesh's fragment body (which calls shellDrop first when SNOW_SHELL is defined): drop what is under
    // the thinnest layer (the wedge where a raised triangle meets the land) and where the paint is bare (the paint's own
    // noise, so the shell stands where the paint is white).
    const char* const SHELL_FRAGMENT_DROP = R"GLSL(
bool shellDrop()
{
    if (vary_height < shellLeast(length(vary_eye)))
    {
        return true;
    }
    return snowPatches(vary_world, pc.snow.y) <= 0.0;
}
)GLSL";

    struct ShellPush
    {
        F32 model[16];
        F32 snow[4];
        F32 shell[4];
    };
    static_assert(sizeof(ShellPush) == 96, "ShellPush must match the push block ShellPush");

    class ShellPass
    {
    public:
        bool draw(VkCommandBuffer cmd, const LLVKMirror::Target& target, const LLRHI::SnowMeshPass& pass, const void* block, size_t block_size);
        bool bake() { return ready(); }

    private:
        bool ready();
        VkPipeline pipeline(const LLVKMirror::Target& target);

        bool mTried = false;
        bool mReady = false;
        bool mLogged = false;
        VkShaderModule mVertex = VK_NULL_HANDLE;
        VkShaderModule mFragment[LLVKSnowMesh::MAX_COLORS - LLVKSnowMesh::MIN_COLORS + 1] = {};
        VkDescriptorSetLayout mSetLayout = VK_NULL_HANDLE;
        VkPipelineLayout mLayout = VK_NULL_HANDLE;
        std::map<LLVKSnowMesh::Key, VkPipeline> mPipelines;     // null where making it failed (not retried)
    };

    ShellPass sShell;

    bool ShellPass::ready()
    {
        if (mTried)
        {
            return mReady;
        }
        mTried = true;
        const std::string vertex = std::string(SHELL_VERTEX_HEAD) + LLVKSnow::MESH_BLOCK_GLSL + LLVKWetLook::SNOW_NOISE_GLSL +
                                   LLVKWetLook::SNOW_LOOK_GLSL + LLVKSnow::SHAPE_GLSL + SHELL_PUSH + SHELL_VERTEX_BODY;
        LLVKShader::Program vertex_program;
        if (!LLVKShader::build({ { LLVKShader::Stage::Vertex, vertex } }, vertex_program))
        {
            LL_WARNS("VKSnow") << "The snow shell's vertex shader failed: " << vertex_program.log << LL_ENDL;
            return false;
        }
        mVertex = vertex_program.modules[0];
        for (U32 colors = LLVKSnowMesh::MIN_COLORS; colors <= LLVKSnowMesh::MAX_COLORS; ++colors)
        {
            const std::string fragment = std::string("#version 450\n#define COLOR_COUNT ") + std::to_string(colors) + "\n#define SNOW_SHELL\n" +
                                         LLVKSnow::MESH_BLOCK_GLSL + LLVKSnow::MESH_FRAGMENT_HEAD_GLSL + LLVKWetLook::SNOW_NOISE_GLSL +
                                         LLVKWetLook::SNOW_LOOK_GLSL + LLVKSnow::SHAPE_GLSL + SHELL_PUSH + SHELL_FRAGMENT_DROP +
                                         LLVKSnow::MESH_FRAGMENT_BODY_GLSL;
            LLVKShader::Program fragment_program;
            if (!LLVKShader::build({ { LLVKShader::Stage::Fragment, fragment } }, fragment_program))
            {
                LL_WARNS("VKSnow") << "The snow shell's fragment shader (" << colors << " attachments) failed: " << fragment_program.log << LL_ENDL;
                return false;
            }
            mFragment[colors - LLVKSnowMesh::MIN_COLORS] = fragment_program.modules[0];
        }
        // The mesh's block at its shifted binding (LLVKShader::build), both stages; no textures.
        const VkDescriptorSetLayoutBinding binding = { LLVKShader::UNIFORM_BLOCK_BINDING_SHIFT, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
                                                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
        VkDevice device = LLVKDevice::instance().getDevice();
        VkDescriptorSetLayoutCreateInfo set_info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        set_info.bindingCount = 1;
        set_info.pBindings = &binding;
        if (vkCreateDescriptorSetLayout(device, &set_info, nullptr, &mSetLayout) != VK_SUCCESS)
        {
            return false;
        }
        const VkPushConstantRange push = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ShellPush) };
        VkPipelineLayoutCreateInfo layout_info = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layout_info.setLayoutCount = 1;
        layout_info.pSetLayouts = &mSetLayout;
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &push;
        mReady = vkCreatePipelineLayout(device, &layout_info, nullptr, &mLayout) == VK_SUCCESS;
        return mReady;
    }

    VkPipeline ShellPass::pipeline(const LLVKMirror::Target& target)
    {
        const LLVKSnowMesh::Key key = LLVKSnowMesh::Key::of(target);
        auto it = mPipelines.find(key);
        if (it != mPipelines.end())
        {
            return it->second;
        }
        // Positions and normals, LLVector4 arrays of the patch's buffer (the offsets come with the bind).
        const VkVertexInputBindingDescription bindings[2] = { { 0, 16, VK_VERTEX_INPUT_RATE_VERTEX }, { 1, 16, VK_VERTEX_INPUT_RATE_VERTEX } };
        const VkVertexInputAttributeDescription attributes[2] = { { 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0 }, { 1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0 } };
        VkPipelineVertexInputStateCreateInfo vertex = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        vertex.vertexBindingDescriptionCount = 2;
        vertex.pVertexBindingDescriptions = bindings;
        vertex.vertexAttributeDescriptionCount = 2;
        vertex.pVertexAttributeDescriptions = attributes;
        VkPipeline result = LLVKSnowMesh::makePipeline(key, target.color_count, mVertex, mFragment[target.color_count - LLVKSnowMesh::MIN_COLORS],
                                                       mLayout, vertex, "shell");
        mPipelines[key] = result;
        return result;
    }

    // A packet the shell can draw: the indices and vertices it names are inside what its buffers hold (the shadow's
    // packets are checked the same way), the matrix is there.
    bool usable(const LLRHI::SnowShellPacket& p)
    {
        return p.model && p.vertex_buffer && p.index_buffer && p.index_count && p.vertex_count && p.index_total &&
               (U64)p.first_index + p.index_count <= p.index_total;
    }

    bool ShellPass::draw(VkCommandBuffer cmd, const LLVKMirror::Target& target, const LLRHI::SnowMeshPass& pass, const void* block, size_t block_size)
    {
        // What came over the boundary (plus/snow's numbers): finite, in range (as the ring pass takes its height and cover).
        if (!pass.shell || !pass.shell_count || !std::isfinite(pass.shell_near) || !std::isfinite(pass.shell_far) || !(pass.shell_far > pass.shell_near) ||
            pass.shell_near < 0.f || !std::isfinite(pass.height) || !std::isfinite(pass.cover) || !std::isfinite(pass.camera[0]) ||
            !std::isfinite(pass.camera[1]) || !ready())
        {
            return false;
        }
        VkPipeline pipeline = this->pipeline(target);
        VkDescriptorSet set = pipeline ? LLVKSnowMesh::uniformSet(mSetLayout, block, block_size, nullptr, 0) : VK_NULL_HANDLE;
        if (!set)
        {
            return false;
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mLayout, 0, 1, &set, 0, nullptr);
        ShellPush push = {};
        push.snow[0] = llclamp(pass.height, 0.f, 1.f);
        push.snow[1] = llclamp(pass.cover, 0.f, 1.f);
        push.snow[2] = pass.camera[0];
        push.snow[3] = pass.camera[1];
        push.shell[1] = pass.shell_near;
        push.shell[2] = pass.shell_far;
        VkBuffer bound_vertex = VK_NULL_HANDLE;
        VkBuffer bound_index = VK_NULL_HANDLE;
        U32 bound_positions = U32_MAX;
        U32 bound_normals = U32_MAX;
        U32 bound_type = 0;
        U32 drawn = 0;
        const U32 count = llmin(pass.shell_count, LLRHI::SNOW_SHELL_MAX_PACKETS);
        for (U32 i = 0; i < count; ++i)
        {
            const LLRHI::SnowShellPacket& p = pass.shell[i];
            if (!usable(p))
            {
                continue;
            }
            VkBuffer vertex = LLVKTracker::drawBuffer(p.vertex_buffer);
            VkBuffer index = LLVKTracker::drawBuffer(p.index_buffer);
            if (!vertex || !index)
            {
                continue;
            }
            if (vertex != bound_vertex || p.position_offset != bound_positions || p.normal_offset != bound_normals)
            {
                const VkBuffer buffers[2] = { vertex, vertex };
                const VkDeviceSize offsets[2] = { p.position_offset, p.normal_offset };
                vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
                bound_vertex = vertex;
                bound_positions = p.position_offset;
                bound_normals = p.normal_offset;
            }
            if (index != bound_index || p.index_type != bound_type)
            {
                vkCmdBindIndexBuffer(cmd, index, 0, p.index_type == GL_UNSIGNED_INT ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
                bound_index = index;
                bound_type = p.index_type;
            }
            memcpy(push.model, p.model, sizeof(push.model));
            push.shell[0] = std::isfinite(p.water) ? llclamp(p.water, LLRHI::SNOW_NO_TERRAIN, 10000.f) : LLRHI::SNOW_NO_TERRAIN;
            vkCmdPushConstants(cmd, mLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
            vkCmdDrawIndexed(cmd, p.index_count, 1, p.first_index, 0, 0);
            ++drawn;
        }
        if (drawn && !mLogged)
        {
            mLogged = true;
            LL_INFOS("VKSnow") << "Snow: far shell, " << drawn << " draws of " << count << " packets, " << pass.shell_near << " to "
                               << pass.shell_far << " m" << LL_ENDL;
        }
        return drawn > 0;
    }
}

bool LLVKSnowShell::draw(VkCommandBuffer cmd, const LLVKMirror::Target& target, const LLRHI::SnowMeshPass& pass, const void* block, size_t block_size)
{
    return sShell.draw(cmd, target, pass, block, block_size);
}

bool LLVKSnowShell::bake()
{
    return sShell.bake();
}
