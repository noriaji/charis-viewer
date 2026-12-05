/**
 * @file mediapackstrip.h
 * @brief Strip: the base of a small piece of the media pack's UI (the login band, the corner chip, the words over a
 *        browser view) whose content is one RmlUi document in a plus_rml_view named "body" (research/415 3, research/380).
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

// What plus/rmlui's RmlFloater is to a window, this is to a panel that is not a window: an LLPanel built from an XML
// file (its <string>s are the words of the document, "[[name]]"; a plus_rml_view named "body" fills it). The host's
// hooks are set and the document loaded from postBuild(); the hooks call the virtuals below. The document goes in one
// order (closeDocument(): once, from the destructor of the base; a derived class calls it first in its own destructor,
// as its members go before the base's destructor runs): the focused element is blurred, then the host unloads.
//
// Rules of RmlUi's callbacks (research/380, coder-brief section 3): beforeUpdate() is where the DOM is changed (never in
// onEvent()); an event only records what was asked (a flag, a verb to run later), and the work is done from the next
// draw() of this panel, outside RmlUi's work. A strip is never deleted from inside its own event: the owner deletes it
// from its idle callback.

#ifndef PLUS_MEDIAPACKSTRIP_H
#define PLUS_MEDIAPACKSTRIP_H

#include "llpanel.h"

namespace Rml
{
    class ElementDocument;
    class Event;
}

class LLRmlView;

namespace plus
{
    namespace mediapack
    {
        class Strip : public LLPanel
        {
        public:
            ~Strip() override;
            bool postBuild() override;

            // The host's view: null before postBuild() and after closeDocument().
            LLRmlView* host() const;
            // The document is loaded (false in a safe start, or when RmlUi or the document could not be started: the host
            // then shows its own message, and the strip would take clicks and show nothing). Judge it right after the build.
            bool usable() const;
            // Something the document shows changed: the next frame runs beforeUpdate() and draws again.
            void changed();

        protected:
            Strip() = default;
            virtual void afterLoad(Rml::ElementDocument& document) { (void)document; }
            virtual void beforeUpdate() {}
            virtual void onEvent(Rml::Event& event) { (void)event; }

            // For the derived class's destructor (idempotent).
            void closeDocument();

        private:
            LLHandle<LLRmlView> mHost;
            bool mDocumentClosed = false;
        };
    }
}

#endif // PLUS_MEDIAPACKSTRIP_H
