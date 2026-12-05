/**
 * @file fullbrightdiag_internal.h
 * @brief What fullbrightdiag.cpp and fullbrightwatch.cpp share (research/419).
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

#ifndef PLUS_FULLBRIGHTDIAG_FULLBRIGHTDIAG_INTERNAL_H
#define PLUS_FULLBRIGHTDIAG_FULLBRIGHTDIAG_INTERNAL_H

#include "linden_common.h"

#include <sstream>
#include <string>
#include <utility>
#include <vector>

class LLDrawInfo;
class LLFace;
class LLSpatialGroup;

// Main thread only.
namespace plus::fullbrightdiag::detail
{
    // fullbrightdiag.cpp
    const char* passName(U32 pass);                                 // "FULLBRIGHT", "?"...
    bool batchHolds(const LLDrawInfo& info, const LLFace& face);    // the batch draws the face's indices
    void logLine(const std::ostringstream& out);                    // "[fbdiag] " + out
    // The batches of the face's group that draw the face, by pass.
    void faceBatches(const LLFace& face, std::vector<std::pair<U32, const LLDrawInfo*>>& out);
    // The first face of the group's objects the batch draws (index: its face number), null: none.
    const LLFace* faceOf(const LLDrawInfo& info, LLSpatialGroup* group, S32& index);

    // fullbrightwatch.cpp (fullbright-diag2), from plus::fullbrightdiag::frame.
    void watchFrame();
    void scanFrame();
}

#endif // PLUS_FULLBRIGHTDIAG_FULLBRIGHTDIAG_INTERNAL_H
