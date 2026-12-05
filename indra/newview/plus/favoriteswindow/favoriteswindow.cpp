/**
 * @file favoriteswindow.cpp
 * @brief The inventory's Favorites tab in a window of its own (plus/favoriteswindow).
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

// The XUI version of the favorites window (the RmlUi one, favoriteswindowrml.cpp, is the window; this one is
// used in safe mode and with PlusRmlUiWindows off). What the Favorites tab of the inventory shows (the items and
// folders marked with "Add to Favorites"), in a window of its own that the toolbar button plus_favorites
// (commands_plus.xml) and the Charis menu (menu_plus.xml) open: the window holds a second official
// favorites_inventory_panel (the one of the tab is LLPanelMainInventory's), so the rows, the right-click menu, the double click and the drag and drop are the
// tab's. Nothing is kept here: the marks are the inventory's (set_favorite()), so the tab and the window always
// agree, and no folder or setting is made. Firestorm's Favorite Wearables (a folder of links) is not used.
//
// What this window does: the sort order (read each time the window opens) and the empty text as the tab sets
// them (LLPanelMainInventory's constructor), and the filter box over the panel (Ctrl+F), which keeps and restores
// the open folders as LLPanelMainInventory::onFilterEdit() does. The folders open and close on a double click
// whatever MultiModeDoubleClickFolder is: the "show one folder in the same window" mode belongs to the main
// inventory window (LLInventoryPanel::setSFViewAndOpenFolder needs it as an ancestor), so the XML does not
// set double_click_override. The window is not kept when closed (reuse_instance="false"), so its panel and
// its inventory observers are gone with it.

#include "llviewerprecompiledheaders.h"

#include "favoriteswindowrml.h"
#include "plus.h"
#include "plus/safemode/safemode.h"

#include "llfiltereditor.h"
#include "llfloater.h"
#include "llfloaterreg.h"
#include "llfolderview.h"
#include "llinventoryfilter.h"
#include "llinventorypanel.h"
#include "llviewercontrol.h"

namespace plus::favoriteswindow
{
    namespace
    {
        const char* const FLOATER_NAME = "plus_favorites";

        class FavoritesFloater : public LLFloater
        {
            friend class ::LLFloaterReg;

        public:
            explicit FavoritesFloater(const LLSD& key) : LLFloater(key) {}

            bool postBuild() override
            {
                mPanel  = getChild<LLInventoryPanel>("favorites_panel");
                mFilter = getChild<LLFilterEditor>("filter_input");

                loadSortOrder();
                LLInventoryFilter& filter = mPanel->getFilter();
                filter.setEmptyLookupMessage("InventoryNoMatchingFavorites");
                filter.markDefault();

                mFilter->setCommitCallback([this](LLUICtrl*, const LLSD& value)
                                           { onFilterEdit(value.asString()); });
                return true;
            }

            void onOpen(const LLSD& key) override
            {
                LLFloater::onOpen(key);
                loadSortOrder();
            }

            // Ctrl+F: the filter.
            bool handleKeyHere(KEY key, MASK mask) override
            {
                if (key == 'F' && mask == MASK_CONTROL)
                {
                    mFilter->setFocus(true);
                    return true;
                }
                return LLFloater::handleKeyHere(key, mask);
            }
            bool hasAccelerators() const override { return true; }

        private:
            void loadSortOrder() { mPanel->setSortOrder(gSavedSettings.getU32(LLInventoryPanel::DEFAULT_SORT_ORDER)); }

            // As LLPanelMainInventory::onFilterEdit() and onClearSearch(): the open folders are kept when a
            // filter starts and come back when it is emptied.
            void onFilterEdit(const std::string& words)
            {
                if (words.empty() && mPanel->getFilterSubString().empty())
                {
                    return;
                }
                LLFolderView* root = mPanel->getRootFolder();
                if (root && !mPanel->getFilter().isNotDefault())
                {
                    mSavedFolderState.setApply(false);
                    root->applyFunctorRecursively(mSavedFolderState);
                }
                mPanel->setFilterSubString(words);
                if (root && words.empty())
                {
                    mSavedFolderState.setApply(true);
                    root->applyFunctorRecursively(mSavedFolderState);
                    LLOpenFoldersWithSelection opener;
                    root->applyFunctorRecursively(opener);
                    root->scrollToShowSelection();
                }
            }

            LLSaveFolderState mSavedFolderState;
            LLInventoryPanel* mPanel  = nullptr;
            LLFilterEditor*   mFilter = nullptr;
        };

        // The window is the RmlUi one (favoriteswindowrml.cpp). This XUI version (the tab's own panel) is used in safe
        // mode, where RmlUi is not started, and with PlusRmlUiWindows off (the choice is made once, here: it takes
        // effect at the next start). The toolbar button (commands_plus.xml) uses the inventory's own star (textures.xml).
        void init()
        {
            if (plus::safemode::active() || !gSavedSettings.getBOOL("PlusRmlUiWindows"))
            {
                LLFloaterReg::add(FLOATER_NAME, "floater_plus_favorites.xml",
                                  (LLFloaterBuildFunc)&LLFloaterReg::build<FavoritesFloater>);
            }
            else
            {
                addRmlFloater(FLOATER_NAME);
            }
        }

        plus::FeatureRegistration sRegistration({ "favoriteswindow", &init, {} });
    }
}
