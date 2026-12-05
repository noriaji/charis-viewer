/**
 * @file llvksnowmesh.h
 * @brief What the snow's mesh and its far shell share (research/421): the pipeline state into the G-buffer and the
 *        descriptor set of one draw.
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

#ifndef LL_LLVKSNOWMESH_H
#define LL_LLVKSNOWMESH_H

#include "llvkmirror.h"

#include <tuple>

namespace LLVKSnowMesh
{
    // The G-buffer's attachments the snow's pipelines take (base colour, ORM, normal; the emissive one; the motion vectors).
    constexpr U32 MIN_COLORS = 3;
    constexpr U32 MAX_COLORS = 5;
    static_assert(MAX_COLORS <= LLVKMirror::MAX_COLORS, "the G-buffer's attachments");

    // What a pipeline of the snow's meshes depends on in the bound target: its formats and the depth clamp.
    struct Key
    {
        VkFormat colors[MAX_COLORS] = {};
        VkFormat depth = VK_FORMAT_UNDEFINED;
        bool depth_clamp = false;

        static Key of(const LLVKMirror::Target& target);
        bool operator<(const Key& other) const
        {
            for (U32 i = 0; i < MAX_COLORS; ++i)
            {
                if (colors[i] != other.colors[i])
                {
                    return colors[i] < other.colors[i];
                }
            }
            return std::tie(depth, depth_clamp) < std::tie(other.depth, other.depth_clamp);
        }
    };

    // A graphics pipeline into the bound G-buffer (key's formats, `color_count` attachments, depth with stencil): colour
    // writes and polygon fill fixed, the depth, stencil, cull and viewport state dynamic (they come from the GL state
    // LLVKTracker::beginPass records, as llvknative's packets take them). VK_NULL_HANDLE (and a log line) when it cannot be made.
    VkPipeline makePipeline(const Key& key, U32 color_count, VkShaderModule vertex, VkShaderModule fragment, VkPipelineLayout layout,
                            const VkPipelineVertexInputStateCreateInfo& vertex_input, const char* what);

    // A descriptor set of `layout` for one draw: the uniform block (the mesh's, at its shifted binding) copied into the
    // frame's ring, and up to MAX_IMAGES combined image samplers at bindings 1.. (the vertex stage's atlas and land).
    // VK_NULL_HANDLE when the set or the ring has no room.
    constexpr U32 MAX_IMAGES = 2;
    VkDescriptorSet uniformSet(VkDescriptorSetLayout layout, const void* block, size_t block_size, const VkDescriptorImageInfo* images, U32 image_count);
}

#endif // LL_LLVKSNOWMESH_H
