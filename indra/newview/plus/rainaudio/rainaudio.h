/**
 * @file rainaudio.h
 * @brief The sound of rain (research/400, part 1): made by the viewer, placed
 *        in 3D, shut out by roofs and walls, different out in the open and
 *        indoors.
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

#ifndef PLUS_RAINAUDIO_H
#define PLUS_RAINAUDIO_H

// The sound plays on OpenAL sources of its own (the official audio engine's
// sources are made to fetch and play assets). While it does not rain, or
// PlusRainSound is off, or the sound is muted, the rain holds no source (and
// update() returns early). The thunder (thunder.h, called from update() and
// shutdown()) is separate: it holds its own sources and buffers while
// PlusLightning is on, rain or not. Main thread only.
namespace plus::rainaudio
{
    // The <plus> hook in the idle loop (llappviewer.cpp), after the official
    // audio engine's idle(): the rain's level and wind decide what is heard,
    // rays from the camera decide what lies around the ear.
    void update();

    // The <plus> hook where the audio engine is shut down (llappviewer.cpp),
    // before gAudiop->shutdown(): stops the worker and deletes the sources,
    // the buffers and the filter while the OpenAL context still lives. Later
    // update() calls do nothing.
    void shutdown();
}

#endif // PLUS_RAINAUDIO_H
