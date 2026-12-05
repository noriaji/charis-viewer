/**
 * @file mediapacktext.cpp
 * @brief The words of the media pack's UI that the code composes (see mediapacktext.h).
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

#include "llviewerprecompiledheaders.h"

#include "mediapacktext.h"

#include "plus/photoscreen/psui/psstyle.h"

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            namespace text
            {
                namespace
                {
                    constexpr uint64_t BYTES_PER_MB = 1000000;

                    // The texts (localized) are the <string>s of a panel that is never shown.
                    constinit plus::psui::StringsPanel sStrings("panel_plus_mediapack_strings.xml");

                    std::string number(uint64_t n)
                    {
                        return std::to_string(n);
                    }

                    // The download's size in whole MB: the zip's size when the table has it, else the nominal one.
                    uint64_t megabytes(Kind kind)
                    {
                        const uint64_t bytes = downloadBytes(kind);
                        return bytes > 0 ? (bytes + BYTES_PER_MB / 2) / BYTES_PER_MB : specOf(kind).approxMB;
                    }
                }

                std::string get(const char* name)
                {
                    return sStrings.get(name);
                }

                std::string get(const char* name, const LLStringUtil::format_map_t& args)
                {
                    return sStrings.get(name, args);
                }

                bool wanted(Kind kind)
                {
                    return !shippedPlugin(kind) && state(kind) != State::Unavailable;
                }

                std::string whatWords(bool browser, bool stream)
                {
                    return get(browser && stream ? "what_both" : stream ? "what_stream" : "what_browser");
                }

                std::string sizeMB(bool browser, bool stream)
                {
                    uint64_t total = 0;
                    if (browser)
                    {
                        total += megabytes(Kind::Browser);
                    }
                    if (stream)
                    {
                        total += megabytes(Kind::Stream);
                    }
                    return number(total);
                }

                std::string kindWords(Kind kind)
                {
                    return get(kind == Kind::Browser ? "kind_browser" : "kind_stream");
                }

                std::string failureWords(Kind kind)
                {
                    switch (failureKind(kind))
                    {
                    case FailureKind::Network: return get("why_network");
                    case FailureKind::Size:    return get("why_size");
                    case FailureKind::Hash:    return get("why_hash");
                    case FailureKind::Disk:    return get("why_disk");
                    case FailureKind::Archive: return get("why_archive");
                    case FailureKind::Busy:    return get("why_busy");
                    case FailureKind::None:
                    case FailureKind::Other:   break;
                    }
                    return get("why_other");
                }

                Sig signature()
                {
                    Sig sig;
                    for (int i = 0; i < 2; ++i)
                    {
                        const Kind kind = Kind(i);
                        sig.state[i] = int(state(kind));
                        sig.percent[i] = int(progress(kind) * 100.0 + 0.5);
                        sig.failure[i] = int(failureKind(kind));
                        sig.needed[i] = wasNeeded(kind);
                        sig.older[i] = olderPackPresent(kind);
                    }
                    sig.consent = int(consent());
                    sig.offer = int(offerNow());
                    return sig;
                }

                std::string stateLine(Kind kind)
                {
                    const State s = state(kind);
                    LLStringUtil::format_map_t args;
                    const double fraction = progress(kind);
                    args["[PERCENT]"] = number(uint64_t(fraction * 100.0 + 0.5));
                    const uint64_t total = megabytes(kind);
                    args["[TOTAL]"] = number(total);
                    args["[DONE]"] = number(uint64_t(fraction * double(total) + 0.5));
                    switch (s)
                    {
                    case State::Unavailable:  return get("st_unavailable");
                    case State::NotInstalled: return get("st_notinstalled");
                    case State::Queued:       return get("st_queued");
                    case State::WaitingOther: return get("st_waiting");
                    case State::Downloading:  return get("st_downloading", args);
                    case State::Verifying:    return get("st_verifying");
                    case State::Extracting:   return get("st_extracting", args);
                    case State::Ready:        return get("st_ready");
                    case State::Failed:
                    {
                        args["[WHY]"] = failureWords(kind);
                        return get("st_failed", args);
                    }
                    case State::Corrupt:      return get("st_corrupt");
                    case State::Removing:     return get("st_removing");
                    }
                    return std::string();
                }
            }
        }
    }
}
