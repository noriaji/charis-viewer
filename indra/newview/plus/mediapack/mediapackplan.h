/**
 * @file mediapackplan.h
 * @brief What the media pack's UI shows when, as pure decisions (no viewer dependencies; mediapack_test.cpp tests every row
 *        of the tables). Internal to plus/mediapack (research/415 3.1, 3.2; the tables are at the top of mediapackui.cpp).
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

#ifndef PLUS_MEDIAPACKPLAN_H
#define PLUS_MEDIAPACKPLAN_H

#include "packspec.h"
#include "packstate.h"

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            namespace plan
            {
                // What the UI knows of one pack.
                struct PackFacts
                {
                    State state = State::Unavailable;
                    bool wanted = false;        // published and not shipped with the viewer
                    bool dismissed = false;     // the chip's failure line was hidden with x
                    bool needed = false;        // something tried to use it while it was not there
                };

                struct Facts
                {
                    PackFacts pack[KIND_COUNT];
                    bool worldUp = false;           // the startup state is STATE_STARTED or later
                    bool reminderDone = false;      // the "get the parts?" chip was answered or timed out
                    bool needDone = false;          // the stream chip was answered or timed out
                    bool offerAsk = false;          // offerNow() == Ask
                    bool consentNever = false;
                };

                // A pack the user may be asked to get: wanted and not there (or failed, or broken).
                inline bool missing(const PackFacts& pack)
                {
                    return pack.wanted && (pack.state == State::NotInstalled || pack.state == State::Failed || pack.state == State::Corrupt);
                }

                enum class Mode { Hidden, Progress, Problem, Offer, Need };

                struct Choice
                {
                    Mode mode = Mode::Hidden;
                    int kind = 0;   // the pack of a Progress or Problem chip
                };

                // The chip: the first that applies.
                //   a pack going (Downloading, Verifying, Extracting, Removing) first, then one only waiting (Queued, WaitingOther);
                //   a pack Failed or Corrupt that x did not hide;
                //   the world is up, consent asks, and a pack is missing, not shown before: Offer;
                //   the world is up, consent is not Never, the stream pack was needed and is NotInstalled, not shown before: Need.
                inline Choice chooseChip(const Facts& facts)
                {
                    Choice choice;
                    for (int pass = 0; pass < 2; ++pass)
                    {
                        for (int i = 0; i < KIND_COUNT; ++i)
                        {
                            const PackFacts& p = facts.pack[i];
                            const bool going = pass == 0 ? (isBusy(p.state) || p.state == State::Removing) : isInProgress(p.state);
                            if (p.wanted && going)
                            {
                                choice.mode = Mode::Progress;
                                choice.kind = i;
                                return choice;
                            }
                        }
                    }
                    for (int i = 0; i < KIND_COUNT; ++i)
                    {
                        const PackFacts& p = facts.pack[i];
                        if (p.wanted && (p.state == State::Failed || p.state == State::Corrupt) && !p.dismissed)
                        {
                            choice.mode = Mode::Problem;
                            choice.kind = i;
                            return choice;
                        }
                    }
                    if (!facts.worldUp)
                    {
                        return choice;
                    }
                    if (!facts.reminderDone && facts.offerAsk && (missing(facts.pack[0]) || missing(facts.pack[1])))
                    {
                        choice.mode = Mode::Offer;
                        return choice;
                    }
                    const PackFacts& stream = facts.pack[int(Kind::Stream)];
                    if (!facts.needDone && !facts.consentNever && stream.needed && stream.wanted && stream.state == State::NotInstalled)
                    {
                        choice.mode = Mode::Need;
                        choice.kind = int(Kind::Stream);
                    }
                    return choice;
                }

                // The band at the login screen: while the login screen waits, the user has not answered in this run, and consent asks.
                inline bool bandWanted(bool loginWait, bool closedThisRun, bool offerAsk)
                {
                    return loginWait && !closedThisRun && offerAsk;
                }

                // Getting what is missing without asking: only when consent was "get without asking" when the viewer started
                // (a user who chose it in this run is asked for the next start's sake, not for this one), once per run, at the
                // login screen or in the world.
                inline bool autoWanted(bool offerAuto, bool autoAtStart, bool doneThisRun, bool loginWaitOrWorld)
                {
                    return offerAuto && autoAtStart && !doneThisRun && loginWaitOrWorld;
                }
            }
        }
    }
}

#endif // PLUS_MEDIAPACKPLAN_H
