/**
 * @file mediapackparts.h
 * @brief Small changes to an RmlUi document that the pieces of the media pack's UI share (internal to plus/mediapack).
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

// Every function is called from a strip's beforeUpdate() (never from an event), with element possibly null (an id the
// document does not have: nothing happens). A text is put in as RML text (plus::rmlui::escapeRml): the words may carry
// "<", "&" or "[".

#ifndef PLUS_MEDIAPACKPARTS_H
#define PLUS_MEDIAPACKPARTS_H

#include "plus/rmlui/rmlcommon.h"
#include "plus/rmlui/rmllist.h"

#include "lltimer.h"

#include <string>

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            namespace parts
            {
                inline void setText(Rml::Element* element, const std::string& text)
                {
                    if (element)
                    {
                        element->SetInnerRML(plus::rmlui::escapeRml(text));
                    }
                }

                inline void setTip(Rml::Element* element, const std::string& text)
                {
                    if (element)
                    {
                        element->SetAttribute("title", Rml::String(text));
                    }
                }

                // The class "hidden" (charis.rcss: display none) is on when shown is false.
                inline void showIf(Rml::Element* element, bool shown)
                {
                    if (element)
                    {
                        element->SetClass("hidden", !shown);
                    }
                }

                // A button that shows when shown, and takes clicks when enabled.
                inline void setButton(Rml::Element* button, bool shown, bool enabled, const std::string& label)
                {
                    if (!button)
                    {
                        return;
                    }
                    showIf(button, shown);
                    plus::rmlui::setElementDisabled(button, !enabled);
                    if (!label.empty())
                    {
                        setText(button, label);
                    }
                }

                // A bar of width percent of its box (fill is the bar's one child); hidden when shown is false.
                inline void setBar(Rml::Element* bar, Rml::Element* fill, bool shown, int percent)
                {
                    showIf(bar, shown);
                    if (fill)
                    {
                        const int clamped = percent < 0 ? 0 : percent > 100 ? 100 : percent;
                        fill->SetProperty("width", std::to_string(clamped) + "%");
                    }
                }

                // A few words that take the place of a line for a moment (a verb the pack did not take: the user pressed a button and
                // nothing seemed to happen). raise() starts it; active() is false once the time has passed; a piece of UI that shows
                // it composes its view again when raise() was called and when expired() says it ended (once).
                class Notice
                {
                public:
                    static constexpr F64 SECONDS = 4.0;
                    void raise(const std::string& words)
                    {
                        mText = words;
                        mUntil = LLTimer::getTotalSeconds() + SECONDS;
                    }
                    bool active() const
                    {
                        return mUntil > 0.0;
                    }
                    const std::string& text() const
                    {
                        return mText;
                    }
                    // True once, when the time has passed (the notice is then gone).
                    bool expired()
                    {
                        if (mUntil > 0.0 && LLTimer::getTotalSeconds() > mUntil)
                        {
                            mUntil = 0.0;
                            mText.clear();
                            return true;
                        }
                        return false;
                    }

                private:
                    std::string mText;
                    F64 mUntil = 0.0;
                };

                // The element of the document with this id, or null.
                inline Rml::Element* byId(Rml::ElementDocument* document, const char* id)
                {
                    return document ? document->GetElementById(id) : nullptr;
                }
            }
        }
    }
}

#endif // PLUS_MEDIAPACKPARTS_H
