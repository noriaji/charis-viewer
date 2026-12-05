/**
 * @file llvksnowmesh.cpp
 * @brief What the snow's mesh and its far shell share: see llvksnowmesh.h.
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

#include "llvksnowmesh.h"

#include "llvkdevice.h"
#include "llvkfullscreen.h"
#include "llvkshader.h"
#include "llvktracker.h"

#include "vk_mem_alloc.h"
#include "llvkdispatch.h"     // after VMA: it declares members with Vulkan function names

#include <cstring>

LLVKSnowMesh::Key LLVKSnowMesh::Key::of(const LLVKMirror::Target& target)
{
    Key key;
    for (U32 i = 0; i < target.color_count && i < MAX_COLORS; ++i)
    {
        key.colors[i] = target.color_formats[i];
    }
    key.depth = target.depth_format;
    key.depth_clamp = LLVKTracker::pipelineState().depth_clamp;
    return key;
}

VkPipeline LLVKSnowMesh::makePipeline(const Key& key, U32 color_count, VkShaderModule vertex_module, VkShaderModule fragment_module,
                                      VkPipelineLayout layout, const VkPipelineVertexInputStateCreateInfo& vertex_input, const char* what)
{
    VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                                  { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex_module;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment_module;
    stages[1].pName = "main";
    VkPipelineInputAssemblyStateCreateInfo assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip_control = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT };
    clip_control.negativeOneToOne = VK_TRUE;    // GL clip-space depth (required, research/124 V1)
    VkPipelineViewportStateCreateInfo viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    viewport.pNext = &clip_control;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1.f;
    raster.depthClampEnable = key.depth_clamp;
    VkPipelineMultisampleStateCreateInfo multisample = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };   // all dynamic
    VkPipelineColorBlendAttachmentState blends[MAX_COLORS] = {};
    for (U32 i = 0; i < color_count; ++i)
    {
        blends[i].colorWriteMask = LLVKFullscreen::WRITE_RGBA;
    }
    VkPipelineColorBlendStateCreateInfo color = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    color.attachmentCount = color_count;
    color.pAttachments = blends;
    const VkDynamicState dynamic_states[] =
    {
        VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS,
        VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
        VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
        VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    };
    VkPipelineDynamicStateCreateInfo dynamic = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dynamic.dynamicStateCount = (U32)(sizeof(dynamic_states) / sizeof(dynamic_states[0]));
    dynamic.pDynamicStates = dynamic_states;
    VkPipelineRenderingCreateInfo rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rendering.colorAttachmentCount = color_count;
    rendering.pColorAttachmentFormats = key.colors;
    rendering.depthAttachmentFormat = key.depth;
    rendering.stencilAttachmentFormat = key.depth;     // the snow's passes take only a target with a stencil
    VkGraphicsPipelineCreateInfo info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex_input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &color;
    info.pDynamicState = &dynamic;
    info.layout = layout;
    VkPipeline result = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(LLVKDevice::instance().getDevice(), LLVKDevice::instance().usePipelineCache(), 1, &info, nullptr,
                                  &result) != VK_SUCCESS)
    {
        result = VK_NULL_HANDLE;
        LL_WARNS("VKSnow") << "No snow " << what << " pipeline for " << color_count << " attachments, depth format " << (U32)key.depth << LL_ENDL;
    }
    return result;
}

VkDescriptorSet LLVKSnowMesh::uniformSet(VkDescriptorSetLayout layout, const void* block, size_t block_size, const VkDescriptorImageInfo* images, U32 image_count)
{
    LLVKMirror& mirror = LLVKMirror::instance();
    const VkDeviceSize alignment = LLVKDevice::instance().getLimits().minUniformBufferOffsetAlignment;
    VkBuffer ring = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    void* data = nullptr;
    VkDescriptorSet set = image_count <= MAX_IMAGES ? mirror.allocateSet(layout) : VK_NULL_HANDLE;
    if (!set || !mirror.allocate(block_size, alignment, ring, offset, data))
    {
        return VK_NULL_HANDLE;
    }
    memcpy(data, block, block_size);
    const VkDescriptorBufferInfo buffer = { ring, offset, block_size };
    VkWriteDescriptorSet writes[1 + MAX_IMAGES] = {};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = set;
    writes[0].dstBinding = LLVKShader::UNIFORM_BLOCK_BINDING_SHIFT;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = &buffer;
    for (U32 i = 0; i < image_count; ++i)
    {
        writes[i + 1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i + 1].dstSet = set;
        writes[i + 1].dstBinding = i + 1;
        writes[i + 1].descriptorCount = 1;
        writes[i + 1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i + 1].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(LLVKDevice::instance().getDevice(), 1 + image_count, writes, 0, nullptr);
    return set;
}
