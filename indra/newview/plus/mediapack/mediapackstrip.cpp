/**
 * @file mediapackstrip.cpp
 * @brief Strip: an RmlUi document in a panel (see mediapackstrip.h).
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

#include "mediapackstrip.h"

#include "plus/rmlui/rmlhost.h"

namespace plus
{
    namespace mediapack
    {
        Strip::~Strip()
        {
            closeDocument();    // (a derived class that holds things the document points at has done it already)
        }

        LLRmlView* Strip::host() const
        {
            return mHost.get();
        }

        bool Strip::usable() const
        {
            const LLRmlView* view = host();
            return view && view->getDocument();
        }

        void Strip::changed()
        {
            if (LLRmlView* view = host())
            {
                view->markDirty();
            }
        }

        bool Strip::postBuild()
        {
            LLRmlView* view = findChild<LLRmlView>("body");
            if (!view)
            {
                return true;    // no view in the XML: an empty strip
            }
            mHost = view->getRmlHandle();
            LLRmlView::Hooks hooks;
            hooks.after_load = [this](Rml::ElementDocument& document) { afterLoad(document); };
            hooks.before_update = [this]() { beforeUpdate(); };
            hooks.on_event = [this](Rml::Event& event) { onEvent(event); };
            view->setHooks(std::move(hooks));
            view->load();
            return true;
        }

        void Strip::closeDocument()
        {
            if (mDocumentClosed)
            {
                return;
            }
            mDocumentClosed = true;
            LLRmlView* view = host();
            if (!view)
            {
                return;
            }
            {
                LLRmlView::Scope scope(view);   // RmlUi works for the view while its focus is taken away
                Rml::Context* context = view->getContext();
                if (Rml::Element* focus = context ? context->GetFocusElement() : nullptr)
                {
                    focus->Blur();
                }
            }
            view->unload();     // (waits until RmlUi's work for it ends: rmlhost.h)
        }
    }
}
