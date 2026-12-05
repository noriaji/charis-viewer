/**
 * @file sea.h
 * @brief The ocean swell: an FFT sea baked once into two looping tiles (on a
 *        worker thread) that the water shader adds to its normals, and a
 *        little foam on the crests (research/402-shore-waves.md in the
 *        sl-viewer repository, stage 1).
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

#ifndef PLUS_SEA_SEA_H
#define PLUS_SEA_SEA_H

#include "stdtypes.h"

class LLGLSLShader;
class LLVector2;

namespace plus::sea
{
    // The texture units the swell's two tile arrays took in a program, -1 for none.
    struct Units
    {
        S32 swell0 = -1;
        S32 swell1 = -1;
    };

    // The water's clock, seconds: plus::freeze::worldSeconds() (it stops with the world), but
    // held at its value from the start of a snapshot until the snapshot's end, so the tiles and
    // the 360 of a high resolution snapshot see one sea and not a different one per tile.
    // For the official waves' phase too (lldrawpoolwater.cpp). Main thread.
    F64 clockSeconds();

    // From LLViewerShaderMgr::loadShadersWater(): PLUS_SEA_SWELL for the water program while
    // PlusSeaSwell is on (and notes it, unless the background reload is only planning; see
    // plus/shaderreload). Main thread.
    void addWaterShaderDefine(LLGLSLShader& shader);

    // The <plus> hook in LLDrawPoolWater::renderPostDeferred(), after the official uniforms
    // and before the water planes are drawn (not for the program under water): binds the tiles
    // and sets the swell's uniforms. A program without the swell (the setting off, a reload on
    // its way) gets nothing; with no tiles yet it is told the strength is 0. wave_dir1: the
    // water's direction (the EEP water's waveDir1). Returns the units bound (for the pass state
    // and unbind()). Main thread, inside a frame.
    Units bind(LLGLSLShader* shader, const LLVector2& wave_dir1);

    // After the water's pass: lets go of the units bind() took.
    void unbind(const Units& units);

    // (No cleanup() call: the idle lets go of the tiles and the worker when the setting is off or the
    // viewer is quitting; a quit that does not come back to the idle leaves the GL names to the
    // backend's own teardown, and the worker is joined by the destructor of the static state.)
}

#endif // PLUS_SEA_SEA_H
