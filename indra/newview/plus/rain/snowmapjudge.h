/**
 * @file snowmapjudge.h
 * @brief Rain: the snow's map's decisions on plain values (research/431):
 *        what moves, a texture's alpha, a masked batch, the redraws.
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

// No viewer object in here (the objects are templates' arguments): tools/snowmap-test builds these with stand-ins
// and runs them. plus/rain/overhead.cpp and plus/snow/snow.cpp feed them what the viewer's objects say.

#ifndef PLUS_RAIN_SNOWMAPJUDGE_H
#define PLUS_RAIN_SNOWMAPJUDGE_H

#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <vector>

namespace plus::rain::overhead::judge
{
    // Over this (rad/s, squared) a part spins: LLViewerObject::applyAngularVelocity turns it every frame from there.
    constexpr F32 SPIN_LEAST_SQUARED = 0.00001f;

    // A part of a linkset (its root or a child) that moves now, as the viewer moves it every frame: physical (a car,
    // parked or not), with a velocity or an acceleration (keyframed motion, a mover the server moves:
    // LLViewerObject::interpolateLinearMotion moves it while either is not exactly zero), or with a spin
    // (llTargetOmega: a sign that turns, a windmill's blade). One moved without them (llSetPos and llSetRot steps,
    // an edit) does not: research/431 section 10 takes those that keep on moving so (Activity).
    inline bool partMoves(bool physical, bool translating, F32 spin_squared)
    {
        return physical || translating || spin_squared > SPIN_LEAST_SQUARED;
    }

    template <class Object>
    bool objectMoves(const Object& object)
    {
        return partMoves(object.flagUsePhysics(),
                         !object.getVelocity().isExactlyZero() || !object.getAcceleration().isExactlyZero(),
                         object.getAngularVelocity().lengthSquared());
    }

    // The bridge a part's linkset has (LLDrawable::makeActive gives one to the root only; a child's own is none, and
    // getSpatialBridge does not look up the parents).
    template <class Drawable>
    auto rootBridge(Drawable& drawable) -> decltype(drawable.getRoot()->getSpatialBridge())
    {
        return drawable.getRoot()->getSpatialBridge();
    }

    // How far a part's transform may change and count as not moved: its position or scale by 0.1 mm (squared, m²),
    // its rotation by 1 - |cos(half the angle)| (1e-6: about 0.16 degrees). A part asked to move that stays where it
    // is (a root an avatar sits on, the grid of a selection: every frame), or one that only takes the rounding of a
    // normalised lerp to itself, did not move.
    constexpr F32 MOVED_DISTANCE_SQUARED = 1.0e-8f;
    constexpr F32 MOVED_TURN = 1.0e-6f;

    // Whether a part (a root or a child) moved, turned or was scaled (LLDrawable::updateXform: its transform before
    // against the one it takes). dist_vec_squared and dot as LLVector3's and LLQuaternion's (found by their types).
    template <class Vector, class Rotation>
    bool partMoved(const Vector& old_position, const Vector& new_position, const Rotation& old_rotation,
                   const Rotation& new_rotation, const Vector& old_scale, const Vector& new_scale)
    {
        return dist_vec_squared(old_position, new_position) > MOVED_DISTANCE_SQUARED ||
               1.f - std::fabs(dot(old_rotation, new_rotation)) > MOVED_TURN ||
               dist_vec_squared(old_scale, new_scale) > MOVED_DISTANCE_SQUARED;
    }

    // A linkset by its root and its children: whether a part moves now, and whether a part is flexible (its geometry
    // is built again every frame while it waves). An avatar sitting on the root is no part of it.
    struct Linkset
    {
        bool moves = false;
        bool flexible = false;
    };

    template <class Object>
    Linkset linksetOf(const Object& root)
    {
        Linkset out;
        auto add = [&out](const Object& part)
        {
            out.moves = out.moves || objectMoves(part);
            out.flexible = out.flexible || part.isFlexible();
        };
        add(root);
        for (const auto& child : root.getChildren())
        {
            if (child && !child->isAvatar())
            {
                add(*child);
            }
        }
        return out;
    }

    // Whether a change of a linkset with a spatial bridge in the map's box (a part of it moved, or a group of it was
    // built again; the caller takes the linksets' own bridges, not an attachment's) asks for the snow's map again: not
    // one hidden as stepping (it stays hidden while it keeps on moving: Activity), not one with a flexible part (it
    // would ask for good), and not one hidden at the last draw as moving that still moves. One in the map that moves
    // now asks (a train that leaves: the redraw hides it), as one that stopped (it goes in where it stands), one moved
    // by steps and one being edited.
    inline bool bridgeChangeAsks(bool stepping, const Linkset& linkset, bool hidden_at_draw)
    {
        return !stepping && !linkset.flexible && !(linkset.moves && hidden_at_draw);
    }

    // Whether a linkset with a spatial bridge in the map's box that goes (derez, kill) asks for the snow's map again:
    // unless it was hidden at the last draw, as moving or as stepping (it was not in the map). Its parts are not asked
    // (they go with it).
    inline bool bridgeKillAsks(bool stepping, bool hidden_at_draw)
    {
        return !stepping && !hidden_at_draw;
    }

    // research/431 section 10: a linkset whose parts' transforms keep on changing, no gap between two changes over
    // MOVING_GAP s, from the first change of that run to its last over MOVING_SECONDS or more, is hidden as stepping
    // (a sign a timer turns, a prim animation, a clock's second hand). Decided by the changes' times alone, not by the
    // snow map's draws, whose intervals last from 1 to 15 s (a walk's 12 m, the settling, the asks, the refresh).
    // Not hidden: a door's opening, a wait of up to MOVING_GAP and its closing (some 6 s), a door used 4 times back to
    // back (some 19 s), a gate that swings 5 s each way with a wait of up to 4 s (14 s), a lift's ride of 15 s by
    // steps; a sign turned every 5 s or more makes no run (it asks at each turn: research/431 section 10.3). Taken as
    // they come (the sixth review): a gate swinging 8 s or more each way with a wait of 4 s (20 s or more) is hidden,
    // and a sign turned every second asks some 6 to 11 times before it is.
    constexpr F64 MOVING_GAP = 4.0;
    constexpr F64 MOVING_SECONDS = 20.0;

    // The linksets with a spatial bridge that change between the snow map's draws (research/431 section 10.2's
    // table), by a key of each (its root's id): each asks for a redraw once an interval at the most (from one draw to
    // the next), and the asks are not the settling's account; the runs of their transforms' changes tell those to
    // hide as stepping at a draw (steppingAtDraw), until a draw after the run ended.
    template <class Key>
    class Activity
    {
    public:
        // Hidden as stepping at the last draw (its changes ask for nothing; they still make its run).
        bool stepping(const Key& key) const
        {
            return mStepping.count(key) != 0;
        }

        // A change of the linkset `key` at `now` (s; moved: a part's transform, which makes its run: a new one after a
        // gap over MOVING_GAP). True when it asked already in this interval: the caller decides nothing more. A change
        // of one hidden as moving that still moves is not noted (the caller's: it would make a run of it).
        bool note(const Key& key, bool moved, F64 now)
        {
            if (moved)
            {
                const auto run = mRuns.find(key);
                if (run == mRuns.end() || now - run->second.last > MOVING_GAP)
                {
                    mRuns[key] = Run{ now, now };
                }
                else
                {
                    run->second.last = now;
                }
            }
            return mAsked.count(key) != 0;
        }

        // It asks for a redraw: once an interval; the first ask of the interval, at `now` (s), starts the wait.
        void ask(const Key& key, F64 now)
        {
            if (!mAsked.insert(key).second)
            {
                return;
            }
            if (mAskedSince < 0.0)
            {
                mAskedSince = now;
            }
        }

        // Whether this interval's asks want a redraw now: the first is `wait` s old (a door's swing of a second
        // or two then lies in one interval).
        bool due(F64 now, F64 wait) const
        {
            return !mAsked.empty() && now - mAskedSince >= wait;
        }

        // The linksets that asked in this interval.
        U32 asked() const
        {
            return (U32)mAsked.size();
        }

        // The linksets to hide as stepping at a draw at `now` (s): a run still going (its last change MOVING_GAP or
        // less ago) whose changes span MOVING_SECONDS or more, from its first to its last (not to now: a door's run
        // read just after its closing would reach it). One whose run ended is restored, changes or none since.
        std::vector<Key> steppingAtDraw(F64 now) const
        {
            std::vector<Key> out;
            for (const auto& entry : mRuns)
            {
                const Run& run = entry.second;
                if (now - run.last <= MOVING_GAP && run.last - run.since >= MOVING_SECONDS)
                {
                    out.push_back(entry.first);
                }
            }
            return out;
        }

        // The draw at `now` (s) was made, hiding `stepping` (steppingAtDraw's): the runs that ended go, the asks
        // start again. Not called for a draw that failed: the asks stay (the runs are times, not draws).
        void drawn(const std::vector<Key>& stepping, F64 now)
        {
            for (auto it = mRuns.begin(); it != mRuns.end();)
            {
                it = now - it->second.last > MOVING_GAP ? mRuns.erase(it) : std::next(it);
            }
            mStepping = std::set<Key>(stepping.begin(), stepping.end());
            mAsked.clear();
            mAskedSince = -1.0;
        }

        // The map is gone (plus/snow's releaseAll: the snow off or on standby, the app quitting; not a teleport, after
        // which the old keys' runs end, and go at the first draw over MOVING_GAP after their last change): all
        // forgotten.
        void clear()
        {
            mRuns.clear();
            mStepping.clear();
            mAsked.clear();
            mAskedSince = -1.0;
        }

        // How many runs are kept (until a draw after they ended: drawn), for the tests.
        size_t runs() const
        {
            return mRuns.size();
        }

    private:
        struct Run
        {
            F64 since;      // its first change (s)
            F64 last;       // its last change (s)
        };
        std::map<Key, Run> mRuns;       // the runs of the transforms' changes, until a draw after they ended
        std::set<Key> mAsked;           // those that asked in this interval
        std::set<Key> mStepping;        // hidden as stepping at the last draw
        F64 mAskedSince = -1.0;
    };

    // A texture as the snow's map reads its alpha.
    enum class Alpha
    {
        SOLID,          // wholly opaque: a mask draws all of it (OPAQUE is a Windows macro)
        NOT_SOLID,      // a clear or partly clear part, or nothing to tell by (no image, a failed fetch, never analysed)
        WAITING         // to be analysed: its data has not come yet
    };

    // The pixel formats a one channel image comes in (GL's numbers; overhead.cpp checks them against GL's).
    constexpr U32 FORMAT_RED = 0x1903;          // GL_RED
    constexpr U32 FORMAT_ALPHA = 0x1906;        // GL_ALPHA
    constexpr U32 FORMAT_LUMINANCE = 0x1909;    // GL_LUMINANCE

    // Whether the renderer reads an image's alpha as one: no alpha channel (3 channels), or one channel of luminance
    // (llvkgl_texture.cpp: as (R, R, R, ONE); the official analysis counts the luminance as alpha) or red. One channel of
    // alpha is its alpha.
    inline bool alphaReadAsOne(S32 components, U32 primary_format)
    {
        return components == 3 || (components == 1 && (primary_format == FORMAT_LUMINANCE || primary_format == FORMAT_RED));
    }

    // What a texture and its image say.
    struct Texture
    {
        bool image = false;         // there is a texture with an image
        bool missing = false;       // its fetch failed (LLViewerTexture::isMissingAsset)
        S32 components = 0;         // the image's channels (0 until its data comes)
        U32 format = 0;             // its primary format (LLImageGL::getPrimaryFormat)
        bool analyses = false;      // its alpha is analysed when its data comes (LLImageGL::plusAnalysesAlpha)
        bool analysed = false;      // it was (LLImageGL::ALPHA_PARTS_VALID)
        bool clear_parts = false;   // the analysis found a clear or partly clear part
    };

    inline Alpha textureAlpha(const Texture& texture)
    {
        if (!texture.image)
        {
            return Alpha::NOT_SOLID;
        }
        if (alphaReadAsOne(texture.components, texture.format))
        {
            return Alpha::SOLID;        // a 24-bit texture under a material's mask, a luminance one: whatever was analysed
        }
        if (texture.analysed)
        {
            return texture.clear_parts ? Alpha::NOT_SOLID : Alpha::SOLID;
        }
        if (texture.missing || !texture.analyses)
        {
            return Alpha::NOT_SOLID;   // never analysed: nothing to wait for
        }
        return Alpha::WAITING;
    }

    // The least alpha (of 255) a texture holds all over to be taken for opaque: its analysis's "partly clear" part
    // ends under it (LLImageGL::getAlphaParts), and a batch whose cutoff is over it leaves out some of what it holds.
    constexpr F32 OPAQUE_ALPHA_LEAST = 208.f / 255.f;

    // The textures a masked batch reads (as LLRenderPass::pushBatch: its list, else its one).
    struct MaskTextures
    {
        bool not_solid = false;
        bool waiting = false;

        void add(Alpha alpha)
        {
            not_solid = not_solid || alpha == Alpha::NOT_SOLID;
            waiting = waiting || alpha == Alpha::WAITING;
        }
    };

    enum class Mask
    {
        TAKEN,          // drawn into the map as opaque
        LEFT_OUT,
        WAITING         // left out for now: a texture of it is still to be analysed (counted: masksWaiting)
    };

    // A masked batch: taken where its cutoff is at most OPAQUE_ALPHA_LEAST (the main view draws all of it) and every
    // texture it reads is wholly opaque; waiting where none is not opaque but one is still to be analysed.
    inline Mask maskVerdict(F32 cutoff, const MaskTextures& textures)
    {
        if (cutoff > OPAQUE_ALPHA_LEAST || textures.not_solid)
        {
            return Mask::LEFT_OUT;
        }
        return textures.waiting ? Mask::WAITING : Mask::TAKEN;
    }

    // The waits stop asking for redraws after this many draws in a row that left at least as many batches waiting as
    // the one before (a texture that takes long, a box whose batches keep changing): at most MASK_STALLS_MOST x
    // REBUILD_SECONDS of such redraws; the refresh still comes, and a draw that waits for fewer starts them again.
    constexpr U32 MASK_STALLS_MOST = 3;

    // After a draw: the stalls, from those before it (pending_before batches waiting at the draw before, pending_now
    // at this one).
    inline U32 maskStalls(U32 stalls_before, U32 pending_before, U32 pending_now)
    {
        if (pending_now == 0 || pending_before == 0 || pending_now < pending_before)
        {
            return 0;
        }
        return stalls_before < MASK_STALLS_MOST ? stalls_before + 1 : MASK_STALLS_MOST;
    }

    // A map that left batches waiting, not stalled, and an analysis since it was drawn (of any texture: one it waits
    // for may be among them).
    inline bool masksWaiting(bool valid, U32 pending, U32 stalls, U32 generation_at_draw, U32 generation_now)
    {
        return valid && pending > 0 && stalls < MASK_STALLS_MOST && generation_now != generation_at_draw;
    }
}

#endif // PLUS_RAIN_SNOWMAPJUDGE_H
