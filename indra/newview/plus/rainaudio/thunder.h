/**
 * @file thunder.h
 * @brief The thunder's sound (research/401): the strokes plus::lightning queued, made audible once their time
 *        comes, from the stroke's direction, dulled by walls and by water.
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

#ifndef PLUS_RAINAUDIO_THUNDER_H
#define PLUS_RAINAUDIO_THUNDER_H

// Called from plus::rainaudio::update() and shutdown() (no hook of its own in an official file). The sound has
// sources, buffers and a filter of its own, apart from the rain's, and does not depend on the rain sound being
// on or off (thunder queued before the rain stopped is still heard). With no stroke queued and none sounding,
// update() returns at once. Main thread only.
namespace plus::rainaudio::thunder
{
    // Every frame (after the official audio engine's idle()): takes what is due from plus::lightning's queue
    // and plays it, or drops it when muted or when there is no sound to play it with.
    void update();

    // Before the audio engine's shutdown, while the OpenAL context still lives: stops the worker, deletes the
    // sources, the buffers and the filter. Later update() calls do nothing.
    void shutdown();
}

#endif // PLUS_RAINAUDIO_THUNDER_H
