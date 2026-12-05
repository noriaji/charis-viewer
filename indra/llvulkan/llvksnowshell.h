/**
 * @file llvksnowshell.h
 * @brief The far shell of the snow (research/421): the land's patches drawn again, raised by the snow's height,
 *        into the G-buffer after the snow's mesh.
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

#ifndef LL_LLVKSNOWSHELL_H
#define LL_LLVKSNOWSHELL_H

#include "llvkmirror.h"

namespace LLRHI
{
    struct SnowMeshPass;
}

namespace LLVKSnowShell
{
    // Draws pass.shell's packets into the target `cmd` records into (the mesh's pass: the same scope, no barrier or
    // new target). `block` is the mesh's uniform block (LLVKSnow::MESH_BLOCK_GLSL: its size `block_size`).
    // False when nothing was drawn.
    bool draw(VkCommandBuffer cmd, const LLVKMirror::Target& target, const LLRHI::SnowMeshPass& pass, const void* block, size_t block_size);

    // research/159 3.1 (--bake-shaders): the shaders made ahead of their first use.
    bool bake();
}

#endif // LL_LLVKSNOWSHELL_H
