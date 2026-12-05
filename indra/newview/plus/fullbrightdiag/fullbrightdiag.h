/**
 * @file fullbrightdiag.h
 * @brief LLRHI_SCENE_FULLBRIGHT_DIAG: what the scene's records hold of the fullbright
 *        faces that come out black (research/419), and of the selected objects.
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

#ifndef PLUS_FULLBRIGHTDIAG_FULLBRIGHTDIAG_H
#define PLUS_FULLBRIGHTDIAG_FULLBRIGHTDIAG_H

#include "linden_common.h"

class LLDrawInfo;
class LLGLSLShader;
class LLSpatialGroup;

// LLRHI_SCENE_FULLBRIGHT_DIAG=1 (read once; off: each hook is one flag test). Lines
// "[fbdiag]" in the log (tag FullbrightDiag). Reading only: nothing the viewer draws from is
// changed (a batch is described again only when it has a record: describe() of a rigged one
// without could make its avatar a palette row; the backend may take its tables back from the
// render thread to read them, as for the perf line). Names (other people's text) go in with
// control characters as '?' and at most 63 characters.
//  - "made": each PASS_FULLBRIGHT record the scene's records make (LLSceneRecords::
//    registerInfo), once per object face, for the first MADE_LINES faces (and at most
//    MADE_SCANS walks of a group's objects for them in the run): the face, the passes its
//    batches are in, the batch and the record (its texture numbers, matrices, bounds) and
//    the backend's row.
//  - "select": the objects selected (the linkset of the first root), when the selection
//    changes (at most twice a second; the names come with the objects' properties, so a
//    dump without names is followed by one with them), for the first SELECT_DUMPS dumps:
//    up to 16 prims (those with a fullbright or glowing face first; another one is seen by
//    selecting it alone, Edit Linked Parts), each prim's name, ID, mesh asset ID, LODs, and
//    per face (up to 16) its texture, fullbright, glow,
//    alpha mode, PBR, vertex format, vertex and index counts, the passes it is in and, for
//    each batch of the scene's passes, what the records hold and whether the last main
//    view cut it (drawn from the records) or not. Selected whether it is black or not, so
//    a black object and one like it that is not can be compared.
// fullbright-diag2 (fullbrightwatch.cpp), without selecting anything (a selection rebuilds the
// object's vertices and moves it to the usual way for a while):
//  - "watch": up to WATCH_OBJECTS linksets, those named in LLRHI_SCENE_FULLBRIGHT_WATCH (object
//    IDs, comma separated) and those the mouse rests on for a second (the hover pick, which
//    selects nothing). Each frame, a "flip" line when one of their fullbright batches goes from
//    being drawn the usual way to being drawn from its record or back (or loses its record),
//    with the frame and the time; once a second, a line per batch when what it shows changed
//    (every 10 s anyway).
//  - "odd": every SCAN_SECONDS, the fullbright batches the last main view drew from their
//    records (their list made in one frame, at most SCAN_BATCHES; then checked 150 a frame; a rigged
//    batch is not described again), each checked: its texture number (the
//    record's and the texture's now; the scene's slot for it, the number's publication, the
//    texture's own slot, the bindless table at the slot), its vertex place (its state, range,
//    attributes, a GL write into its buffers it was not told of, its buffers' GL names), its
//    matrices and description, the materialize band, and its vertices in GL's copy (colours
//    all 0, positions or UVs not finite, UVs huge, texture indices). A line per batch and check
//    found wrong (once each, ODD_LINES in all).
//  - "sum": every 10 s, the batches checked and how many each check found wrong (a check that
//    finds most of them wrong tells nothing), and the fullbright pass's state at its entry
//    (blend, colour mask, depth, cull, program; the uniforms shown, not compared) drawn from the
//    records and the usual way (sampled at other times: once a second for each way).
// Main thread only.
namespace plus::fullbrightdiag
{
    extern const bool sOn;

    constexpr U32 MADE_LINES = 400;
    constexpr U32 SELECT_DUMPS = 40;
    constexpr U32 WATCH_OBJECTS = 4;
    constexpr U32 SCAN_SECONDS = 3;
    constexpr U32 SCAN_BATCHES = 3000;
    constexpr U32 ODD_LINES = 300;

    // LLSceneRecords::beginFrame (sOn): the selection's dump when it changed; the watch and the scan.
    void frame();
    // LLSceneRecords::drawPassInView (sOn), the main view's PASS_FULLBRIGHT (or its rigged map's)
    // entry with its program bound: its state (taken at most once a second for each way).
    void passEntry(U32 pass, bool from_records, LLGLSLShader* shader);
    // LLSceneRecords::registerInfo (sOn): a fullbright record was made for the batch.
    void recordMade(const LLDrawInfo& info, LLSpatialGroup* group);
}

#endif // PLUS_FULLBRIGHTDIAG_FULLBRIGHTDIAG_H
