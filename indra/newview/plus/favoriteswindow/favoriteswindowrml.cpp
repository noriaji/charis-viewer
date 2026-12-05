/**
 * @file favoriteswindowrml.cpp
 * @brief The favorites window made with RmlUi (plus/favoriteswindow).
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

// What the Favorites tab of the inventory lists (every item and folder marked "Add to Favorites"), as a plus::rmlui::RmlList
// (name and kind) with a filter, in a window whose content is app_settings/plus/rmlui/favorites.rml. The XUI version
// (favoriteswindow.cpp: the tab's own panel in a floater) is used in safe mode and with PlusRmlUiWindows off.
//
// The window keeps nothing of the favorites: the marks are the inventory's (get_is_favorite() / set_favorite()), so it and
// the tab agree. It keeps what it shows (PlusFavoritesShowFolders) and which folders are open (PlusFavoritesOpenFolders,
// of the account).
//
// Two ways to show them (the "Folders" button, as the outfits window's):
//   - flat (the default): every marked item and folder in one list, the order of the inventory's sort setting
//     (LLInventoryPanel::DEFAULT_SORT_ORDER: by name or by date, folders first) until a heading is clicked;
//   - folders: as the inventory's Favorites tab: a marked folder is a row that opens (its whole content under it, any
//     depth), and what is marked inside a marked folder is not a row of its own but one inside it. A filter shows what
//     matches, also what is inside the marked folders and is not marked itself, with the folders above it open.
//
// Rows: a double click, Enter and "Open" do what a double click on the item does in the inventory (a wearable is worn or
// taken off, a landmark's page opens, ...; an attachment is rezzed as the inventory does: rez_attachment, which asks the
// RLVa locks); a folder opens or closes in the folders view (shown in the inventory in the flat view and while a filter
// is on). The right button opens a menu (menu_plus_favorites.xml): the items of the inventory's menu for what is selected
// (open or teleport, about a landmark, activate a gesture, wear, add, take off, edit and touch an attachment, show in
// inventory, properties, rename, share, copy, cut, paste into a folder, delete, remove from favorites). Each is offered
// when the inventory's own menu (and its gallery's) offers it; with nothing to offer no menu opens. Delete asks as the
// gallery does (worn things, also an item itself, are taken off after a question); what goes is put in the trash. A row can be
// dragged out of the window to the world, an avatar, a chat or the inventory: the viewer's drag and drop
// (LLToolDragAndDrop) is started after RmlUi's update, not inside its event, and only while the mouse button is held. A
// worn item's name is bold.
//
// What is done in the window's own events is only flags and the list's selection: everything that opens a window, wears
// something, or takes the focus (the viewer's, not RmlUi's) is queued and made at the top of draw(), outside RmlUi's work.
//
//   - scan:   the marked items and folders of the whole inventory are collected (mFavorites). mSnap keeps what the window
//             knows of each of them and of every folder above them (the place, and for the marked ones the name and the
//             mark). The inventory's notification (LLInventoryObserver) starts a scan only when something that matters
//             changed: a mark (UPDATE_FAVORITE), an id of mSnap that is gone, in another place, or (a marked one) with
//             another name or mark, or an object that is marked and not in mSnap (it arrived, came back from the trash or
//             got its mark from another viewer). What only touches the rows shown (a name or a place inside an open
//             folder) makes the rows again, no scan. Either waits for MIN_SCAN_SECONDS after the last work.
//             Wearing an item changes its links and sends a name change for it: its name is the same, so no scan; the
//             outfit folder's version (the worn marks) makes the rows.
//   - rows:   a filter, the way of showing, an opened folder and a change of what is worn make the rows again from the
//             scan (the folders view and a filter in it read the content of the folders: mIndex, made when a filter is
//             typed in the folders view and again after a change under a marked folder). Links are left out of the flat
//             list (a link shows its original's mark and would list the same thing twice); what is in the trash is left out;
//             at most MAX_ROWS, with a last line that says how many are not shown (it stays last when a heading sorts).

#include "llviewerprecompiledheaders.h"

#include "favoriteswindowrml.h"

#include "plus/invguard/invguard.h"
#include "plus/rlv/rlvhooks.h"
#include "plus/rmlui/rmlfloater.h"
#include "plus/rmlui/rmlhost.h"
#include "plus/rmlui/rmllist.h"
#include "plus/rmlui/rmlmenu.h"
#include "plus/rmlui/rmlsearch.h"

#include "llagent.h"
#include "llappearancemgr.h"
#include "llavataractions.h"
#include "llclipboard.h"
#include "llfloaterreg.h"
#include "llfloatersidepanelcontainer.h"
#include "llfocusmgr.h"
#include "llgesturemgr.h"
#include "llinventorybridge.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llinventoryobserver.h"
#include "llinventorypanel.h"
#include "llnotifications.h"
#include "llnotificationsutil.h"
#include "llpreview.h"
#include "lltimer.h"
#include "lltooldraganddrop.h"
#include "lltrans.h"
#include "llviewercontrol.h"
#include "llviewerassettype.h"
#include "llviewerinventory.h"
#include "llviewermenu.h"
#include "llwearabletype.h"

#include <algorithm>
#include <map>
#include <set>

namespace plus::favoriteswindow
{
    namespace
    {
        constexpr F32 MIN_SCAN_SECONDS = 1.f;       // the work caused by the inventory's changes is not made more often than this
        constexpr size_t MAX_ROWS = 1000;           // RmlList makes an element a row
        constexpr size_t MAX_OPEN_FOLDERS = 100;    // what is remembered of the open folders (the oldest goes first)
        constexpr size_t MAX_KEPT_SELECTION = 1000; // the selection the window gives back after the rows were made again
        constexpr int FILTER_MAX_BYTES = 256 * 4;   // favorites.rml's maxlength (256 characters, up to 4 bytes each)
        constexpr int TYPE_COLUMN_DP = 120;
        constexpr int MAX_DEPTH = 64;               // a chain of folders above an item is followed this far
        constexpr char SETTING_SHOW_FOLDERS[] = "PlusFavoritesShowFolders";
        constexpr char SETTING_OPEN_FOLDERS[] = "PlusFavoritesOpenFolders";    // PerAccount

        // What changes the list: a mark (UPDATE_FAVORITE: always), or an add, a remove, a name and a place (looked at by
        // onInventoryChanged).
        constexpr U32 WATCH_MASK = LLInventoryObserver::UPDATE_FAVORITE | LLInventoryObserver::ADD |
                                   LLInventoryObserver::REMOVE | LLInventoryObserver::LABEL | LLInventoryObserver::STRUCTURE;

        // The kinds the list names; their texts are the window's strings "type_<name>".
        enum Kind { K_FOLDER, K_CLOTHING, K_BODYPART, K_OBJECT, K_LANDMARK, K_NOTECARD, K_TEXTURE, K_SOUND, K_ANIMATION,
                    K_GESTURE, K_SCRIPT, K_MESH, K_MATERIAL, K_SETTINGS, K_CALLINGCARD, K_OTHER, K_COUNT };
        const char* const KIND_STRINGS[K_COUNT] = {
            "type_folder", "type_clothing", "type_bodypart", "type_object", "type_landmark", "type_notecard",
            "type_texture", "type_sound", "type_animation", "type_gesture", "type_script", "type_mesh",
            "type_material", "type_settings", "type_callingcard", "type_other" };

        Kind kindOf(LLAssetType::EType type)
        {
            switch (type)
            {
            case LLAssetType::AT_CLOTHING:    return K_CLOTHING;
            case LLAssetType::AT_BODYPART:    return K_BODYPART;
            case LLAssetType::AT_OBJECT:      return K_OBJECT;
            case LLAssetType::AT_LANDMARK:    return K_LANDMARK;
            case LLAssetType::AT_NOTECARD:    return K_NOTECARD;
            case LLAssetType::AT_TEXTURE:     return K_TEXTURE;
            case LLAssetType::AT_SOUND:       return K_SOUND;
            case LLAssetType::AT_ANIMATION:   return K_ANIMATION;
            case LLAssetType::AT_GESTURE:     return K_GESTURE;
            case LLAssetType::AT_LSL_TEXT:    return K_SCRIPT;
            case LLAssetType::AT_MESH:        return K_MESH;
            case LLAssetType::AT_MATERIAL:    return K_MATERIAL;
            case LLAssetType::AT_SETTINGS:    return K_SETTINGS;
            case LLAssetType::AT_CALLINGCARD: return K_CALLINGCARD;
            default:                          return K_OTHER;
            }
        }

        bool isWearableKind(Kind kind)
        {
            return kind == K_CLOTHING || kind == K_BODYPART || kind == K_OBJECT;
        }

        // An id as the list's row key gives it: a key that is no id (the "N more" line) is no id, and is not parsed (it would
        // be a "Bad UUID string" in the log).
        LLUUID idOf(const std::string& key)
        {
            return LLUUID::validate(key) ? LLUUID(key) : LLUUID::null;
        }

        bool inTrash(const LLUUID& id)
        {
            const LLUUID trash = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
            return trash.notNull() && gInventory.isObjectDescendentOf(id, trash);
        }

        // Where a paste may go: as the inventory's gallery, not into the current outfit, the received items, the
        // marketplace listings, or what is not the account's.
        bool pasteAllowedInto(const LLUUID& dest)
        {
            if (!gInventory.getCategory(dest) || !gInventory.isObjectDescendentOf(dest, gInventory.getRootFolderID()) ||
                LLAppearanceMgr::instance().getIsInCOF(dest))
            {
                return false;
            }
            for (const LLFolderType::EType type : { LLFolderType::FT_INBOX, LLFolderType::FT_MARKETPLACE_LISTINGS })
            {
                const LLUUID folder = gInventory.findCategoryUUIDForType(type);
                if (folder.notNull() && gInventory.isObjectDescendentOf(dest, folder))
                {
                    return false;
                }
            }
            return true;
        }

        // What the window knows of an item or a folder for its rows.
        struct Entry
        {
            LLUUID id;
            LLUUID parent;              // the folder it is in (the index of a filter climbs by it)
            std::string name;
            std::string lower;          // the name in lower case (the filter)
            Kind kind = K_OTHER;
            bool folder = false;
            bool favorite = false;
            time_t date = 0;
            bool inside_favorite_folder = false;    // a marked folder is above it: the folders view shows it inside that
        };

        Entry entryOf(const LLUUID& id)
        {
            Entry entry;
            entry.id = id;
            if (const LLInventoryObject* object = gInventory.getObject(id))
            {
                entry.parent = object->getParentUUID();
            }
            if (const LLViewerInventoryCategory* cat = gInventory.getCategory(id))
            {
                entry.folder = true;
                entry.kind = K_FOLDER;
                entry.name = cat->getName();
                entry.favorite = cat->getIsFavorite();
            }
            else if (const LLViewerInventoryItem* item = gInventory.getItem(id))
            {
                entry.kind = kindOf(item->getType());
                entry.name = item->getName();
                entry.favorite = get_is_favorite(item);
                entry.date = item->getCreationDate();
            }
            entry.lower = entry.name;
            LLStringUtil::toLower(entry.lower);
            return entry;
        }

        // The inventory's sort order setting: folders before items; by name, or (SO_DATE) the items newest first, a folder by
        // name when SO_FOLDERS_BY_NAME is set (the folders have no date here: always by name).
        void sortEntries(std::vector<Entry>& entries, U32 order)
        {
            const bool by_date = (order & LLInventoryFilter::SO_DATE) != 0;
            std::stable_sort(entries.begin(), entries.end(), [by_date](const Entry& a, const Entry& b)
            {
                if (a.folder != b.folder)
                {
                    return a.folder;
                }
                if (by_date && !a.folder && a.date != b.date)
                {
                    return a.date > b.date;
                }
                return LLStringUtil::compareDict(a.name, b.name) < 0;
            });
        }

        // What the window knew of an object when it scanned: where it was, and for a marked one its name and its mark.
        struct Snapshot
        {
            LLUUID parent;
            std::string name;
            bool favorite = false;
            bool entry = false;     // a marked item or folder (the others are the folders above them)
        };

        // Tells the window that the inventory changed.
        class InventoryWatch : public LLInventoryObserver
        {
        public:
            void changed(U32 mask) override
            {
                if ((mask & WATCH_MASK) && mOnChange)
                {
                    mOnChange(mask);
                }
            }
            std::function<void(U32)> mOnChange;
        };

        class FavoritesRmlFloater : public plus::rmlui::RmlFloater
        {
            friend class ::LLFloaterReg;

        public:
            ~FavoritesRmlFloater() override
            {
                closeDocument();    // before the list, the menu and the observer go
                stopWatching();
                mMenu.hide();
            }

            bool postBuild() override
            {
                for (int kind = 0; kind < K_COUNT; ++kind)
                {
                    mKindText[kind] = getString(KIND_STRINGS[kind]);
                }
                mTreeMode = gSavedSettings.getBOOL(SETTING_SHOW_FOLDERS);
                loadOpenFolders();
                return RmlFloater::postBuild();
            }

            void draw() override
            {
                runQueued();    // before RmlUi's work for this frame: what opens windows or moves the viewer's focus
                if (mDragRequested)
                {
                    mDragRequested = false;
                    startViewerDrag();
                }
                // A change the inventory told of while the last work was too near: made now (a scan includes the rows).
                if ((mPending || mPendingRows) && mSinceWork.getElapsedTimeF32() >= MIN_SCAN_SECONDS)
                {
                    (mPending ? mScanDirty : mRowsDirty) = true;
                    mPending = mPendingRows = false;
                    markHostDirty();
                }
                // Worn items changed (what is worn is the outfit folder's links): the bold names are written again.
                const S32 cof_version = LLAppearanceMgr::instance().getCOFVersion();
                if (cof_version != mCofVersion)
                {
                    mCofVersion = cof_version;
                    mRowsDirty = true;
                    markHostDirty();
                }
                RmlFloater::draw();
            }

            // Ctrl+F also when the window has the focus but the document does not (its frame): the filter gets the
            // focus, as in Firestorm.
            bool handleKeyHere(KEY key, MASK mask) override
            {
                if (key == 'F' && mask == MASK_CONTROL)
                {
                    focusFilter();
                    return true;
                }
                return RmlFloater::handleKeyHere(key, mask);
            }
            bool hasAccelerators() const override { return true; }

        protected:
            void afterLoad(Rml::ElementDocument& document) override
            {
                LLRmlView* view = host();
                if (!view)
                {
                    return;
                }
                mList.attach(document, "list", true);
                mList.attachHead(document, "list_head");
                mList.setActivateOnEnter(true);
                mList.setDragEnabled(true);
                mList.setEmptyText(getString("empty"));
                mEmptyText = getString("empty");
                mTreeApplied = !mTreeMode;      // the first rows set the columns
                for (const char* event : { "click", "dblclick", "keydown", "mousedown", "dragstart", "drag", "dragend" })
                {
                    view->listen(document.GetElementById("list"), event);
                }
                view->listen(mList.headElement(), "click");
                view->listen(&document, "keydown");        // Ctrl+F anywhere in the window
                mSearch.attach(*view, document, "filter", FILTER_MAX_BYTES);
                for (const char* id : { "open", "show", "unfavorite", "opt_folders" })
                {
                    view->listen(document.GetElementById(id), "click");
                }
                mButtonVersion = ~mList.selectionVersion();     // the first frame sets the buttons
                mFoldersButtonShown = !mTreeMode;               // ... and the "Folders" button's state
                startWatching();
                mScanDirty = true;
                mRowsDirty = true;
            }

            void beforeUpdate() override
            {
                if (mScanDirty)
                {
                    mScanDirty = false;
                    rescan();
                    mRowsDirty = true;
                }
                if (mRowsDirty)
                {
                    mRowsDirty = false;
                    mSinceWork.reset();
                    makeRows();
                }
                mList.apply();
                updateButtons();
            }

            void afterUpdate() override
            {
                mList.afterUpdate();
            }

            // In RmlUi's event: no element is removed here (the rows change in beforeUpdate), and nothing that opens a
            // window or moves the viewer's focus is done here (it is queued: draw()).
            void onEvent(Rml::Event& event) override
            {
                const Rml::Element* element = event.GetCurrentElement();
                if (!element)
                {
                    return;
                }
                if (mSearch.handleEvent(event))
                {
                    if (mSearch.takeChanged())
                    {
                        requestRows();      // the list narrows: the scan is not made again
                    }
                    return;
                }
                const std::string id = element->GetId();
                const Rml::EventId type = event.GetId();
                if (type == Rml::EventId::Dragend)
                {
                    mDragRequested = false;     // the press ended before the drag could begin: no drag
                }
                if (type == Rml::EventId::Click && plus::rmlui::isElementDisabled(element))
                {
                    return;     // a disabled button takes no click (RmlUi 6.3 does not stop it)
                }
                if (id == "list" || id == "list_head")
                {
                    const plus::rmlui::RmlList::Result result = mList.handleEvent(event);
                    if (result == plus::rmlui::RmlList::Result::Selection || result == plus::rmlui::RmlList::Result::ContextMenu)
                    {
                        keepSelection();    // what the user chose: it comes back when the rows are made again
                    }
                    switch (result)
                    {
                    case plus::rmlui::RmlList::Result::Activate:
                        activateKey(mList.activatedKey());
                        break;
                    case plus::rmlui::RmlList::Result::Fold:
                        toggleOpen(idOf(mList.foldedKey()));
                        break;
                    case plus::rmlui::RmlList::Result::Drag:
                        mDragRequested = true;
                        break;
                    case plus::rmlui::RmlList::Result::ContextMenu:
                        openContextMenu(event);
                        break;
                    default:
                        break;
                    }
                }
                else if (id == "open")
                {
                    const std::vector<LLUUID> ids = selectedIds();
                    if (ids.size() == 1)
                    {
                        activateKey(ids.front().asString());    // as a double click on the row
                    }
                }
                else if (id == "show")
                {
                    queueShow(selectedIds());
                }
                else if (id == "unfavorite")
                {
                    unfavorite(selectedIds());
                }
                else if (id == "opt_folders")
                {
                    toggleFoldersView();
                }
                else if (type == Rml::EventId::Keydown)
                {
                    // Ctrl+F (anywhere in the window): the filter, as in Firestorm
                    if (event.GetParameter<int>("key_identifier", 0) == Rml::Input::KI_F && event.GetParameter<bool>("ctrl_key", false) &&
                        !event.GetParameter<bool>("alt_key", false) && !event.GetParameter<bool>("shift_key", false))
                    {
                        focusFilter();
                        event.StopPropagation();
                    }
                }
            }

            void unbind() override
            {
                stopWatching();
                mSearch.detach();
                mList.detach();
                mMenu.hide();
            }

        private:
            explicit FavoritesRmlFloater(const LLSD& key)
            :   RmlFloater(key)
            {
            }

            // ---- the inventory ------------------------------------------------------------------------------------

            void startWatching()
            {
                if (mWatching)
                {
                    return;
                }
                mWatch.mOnChange = [this](U32 mask) { onInventoryChanged(mask); };
                gInventory.addObserver(&mWatch);
                mWatching = true;
            }

            void stopWatching()
            {
                if (!mWatching)
                {
                    return;
                }
                mWatching = false;
                gInventory.removeObserver(&mWatch);
                mWatch.mOnChange = nullptr;
            }

            // Inside the inventory's notification: flags only, and a few lookups for each changed id (no walk). A scan is
            // wanted (mPending) for a mark; for an id of mSnap that is gone, is in another place, or (a marked one) has another
            // name or mark; and for an object that is marked and not in mSnap. The rows only (mPendingRows) are wanted for
            // an id shown in the folders view, or whose folder is shown (a name or a place inside an open folder), and for
            // an id under a marked folder while the content of the marked folders is indexed (mIndex).
            void onInventoryChanged(U32 mask)
            {
                if (mPending || mScanDirty)
                {
                    return;     // a scan is asked for already (it makes the rows too)
                }
                if (mask & LLInventoryObserver::UPDATE_FAVORITE)
                {
                    mPending = true;
                    return;
                }
                for (const LLUUID& id : gInventory.getChangedIDs())
                {
                    const LLInventoryObject* object = gInventory.getObject(id);
                    const auto snap = mSnap.find(id);
                    if (snap != mSnap.end())
                    {
                        const Snapshot& known = snap->second;
                        // (also a folder above a marked one: its mark may come from another viewer or the server)
                        if (!object || object->getParentUUID() != known.parent || get_is_favorite(object) != known.favorite ||
                            (known.entry && object->getName() != known.name))
                        {
                            mPending = true;
                            return;
                        }
                    }
                    else if (object && !object->getIsLinkType() && object->getIsFavorite() && !inTrash(id))
                    {
                        // (a marked object in the trash is no entry: the scan leaves it out, so it is not "new" either)
                        mPending = true;
                        return;
                    }
                    const LLUUID parent = object ? object->getParentUUID() : LLUUID::null;
                    if (mShownIds.count(id) || mShownIds.count(parent))
                    {
                        mPendingRows = true;
                    }
                    if (mIndexValid && (mIndexIds.count(id) || mIndexIds.count(parent)))
                    {
                        mIndexValid = false;    // made again with the rows
                        mPendingRows = true;
                    }
                }
            }

            // Every marked item and folder of the inventory (not the trash), and what the window knows of them and of the
            // folders above them (mSnap).
            void rescan()
            {
                mFavorites.clear();
                mSnap.clear();
                mIndexValid = false;
                pruneOpenFolders();

                LLInventoryModel::cat_array_t  cats;
                LLInventoryModel::item_array_t items;
                LLFavoritesCollector           favorite;
                gInventory.collectDescendentsIf(gInventory.getRootFolderID(), cats, items,
                                                LLInventoryModel::EXCLUDE_TRASH, favorite);

                std::set<LLUUID> favorite_folders;
                for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
                {
                    if (cat->getIsFavorite())
                    {
                        favorite_folders.insert(cat->getUUID());
                    }
                }
                auto add = [&](const LLUUID& id)
                {
                    Entry entry = entryOf(id);
                    entry.favorite = true;
                    const LLInventoryObject* object = gInventory.getObject(id);
                    Snapshot& own = mSnap[id];
                    own.parent = object ? object->getParentUUID() : LLUUID::null;
                    own.name = entry.name;
                    own.favorite = true;
                    own.entry = true;
                    LLUUID parent = own.parent;
                    for (int depth = 0; parent.notNull() && depth < MAX_DEPTH; ++depth)
                    {
                        entry.inside_favorite_folder = entry.inside_favorite_folder || favorite_folders.count(parent) != 0;
                        const LLInventoryObject* above = gInventory.getObject(parent);
                        Snapshot& up = mSnap[parent];       // (a marked one that comes later takes it over)
                        if (!up.entry)
                        {
                            up.parent = above ? above->getParentUUID() : LLUUID::null;
                        }
                        parent = above ? above->getParentUUID() : LLUUID::null;
                    }
                    mFavorites.push_back(std::move(entry));
                };
                for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
                {
                    if (cat->getIsFavorite())
                    {
                        add(cat->getUUID());
                    }
                }
                for (const LLPointer<LLViewerInventoryItem>& item : items)
                {
                    if (item->getIsFavorite() && !item->getIsLinkType())
                    {
                        add(item->getUUID());
                    }
                }
                sortEntries(mFavorites, gSavedSettings.getU32(LLInventoryPanel::DEFAULT_SORT_ORDER));
            }

            // The content of the marked folders (any depth), for the filter of the folders view: an entry for each, and the
            // list of a folder's children. Made when a filter is typed in the folders view, until a scan or a change under a
            // marked folder.
            void ensureIndex()
            {
                if (mIndexValid)
                {
                    return;
                }
                mIndex.clear();
                mIndexChildren.clear();
                mIndexIds.clear();
                mIndexAt.clear();
                for (const Entry& root : mFavorites)
                {
                    if (!root.folder || root.inside_favorite_folder)
                    {
                        continue;   // (one inside a marked folder is found by that folder's own walk: no root of its own)
                    }
                    mIndexIds.insert(root.id);
                    LLInventoryModel::cat_array_t  cats;
                    LLInventoryModel::item_array_t items;
                    gInventory.collectDescendents(root.id, cats, items, false);
                    auto add = [this](const LLUUID& id)
                    {
                        if (mIndexIds.insert(id).second)
                        {
                            mIndex.push_back(entryOf(id));
                        }
                    };
                    for (const LLPointer<LLViewerInventoryCategory>& cat : cats)
                    {
                        add(cat->getUUID());
                    }
                    for (const LLPointer<LLViewerInventoryItem>& item : items)
                    {
                        add(item->getUUID());
                    }
                }
                for (size_t i = 0; i < mIndex.size(); ++i)
                {
                    mIndexChildren[mIndex[i].parent].push_back(i);
                    mIndexAt[mIndex[i].id] = i;
                }
                mIndexValid = true;
            }

            // ---- the rows -----------------------------------------------------------------------------------------

            void markHostDirty()
            {
                if (LLRmlView* view = host())
                {
                    view->markDirty();
                }
            }

            void requestRows()
            {
                mRowsDirty = true;
                markHostDirty();
            }

            plus::rmlui::RmlList::Row rowOf(const Entry& entry, int depth, plus::rmlui::RmlList::Fold fold) const
            {
                plus::rmlui::RmlList::Row row;
                row.key = entry.id.asString();
                row.depth = depth;
                row.fold = fold;
                row.cells.resize(2);
                row.cells[0].text = entry.name;
                row.cells[0].bold = !entry.folder && isWearableKind(entry.kind) && get_is_item_worn(entry.id);
                row.cells[1].text = mKindText[entry.kind];
                return row;
            }

            // The rows from the scan (flat, or the favorites at the top of the folders view), and the content of the open
            // folders from the inventory.
            void makeRows()
            {
                std::string needle = mSearch.text();
                LLStringUtil::trim(needle);
                LLStringUtil::toLower(needle);
                const bool filtering = !needle.empty();

                applyMode(mTreeMode);
                mFiltering = filtering;
                setEmptyTextFor(filtering);
                mShownIds.clear();

                std::vector<plus::rmlui::RmlList::Row> rows;
                size_t total = 0;       // what would be rows without MAX_ROWS
                if (!mTreeMode)
                {
                    for (const Entry& entry : mFavorites)
                    {
                        if (filtering && entry.lower.find(needle) == std::string::npos)
                        {
                            continue;
                        }
                        if (++total <= MAX_ROWS)
                        {
                            rows.push_back(rowOf(entry, 0, plus::rmlui::RmlList::Fold::None));
                        }
                    }
                }
                else
                {
                    const U32 order = gSavedSettings.getU32(LLInventoryPanel::DEFAULT_SORT_ORDER);
                    std::set<LLUUID> visible;       // a filter: what matches and the folders above it
                    if (filtering)
                    {
                        ensureIndex();
                        markVisible(needle, visible);
                    }
                    for (const Entry& entry : mFavorites)
                    {
                        if (entry.inside_favorite_folder)
                        {
                            continue;
                        }
                        if (filtering)
                        {
                            if (entry.lower.find(needle) != std::string::npos || visible.count(entry.id))
                            {
                                addFilteredRow(entry, 0, order, needle, visible, rows, total, 0);
                            }
                        }
                        else
                        {
                            addTreeRow(entry, 0, order, rows, total, 0);
                        }
                    }
                }
                if (total > rows.size())
                {
                    LLStringUtil::format_map_t args;
                    args["[COUNT]"] = std::to_string(total - rows.size());
                    plus::rmlui::RmlList::Row more;
                    more.key = "more";      // not an id: no action takes it
                    more.italic = true;
                    more.pinned_last = true;
                    more.cells.resize(2);
                    more.cells[0].text = getString("more_rows", args);
                    rows.push_back(std::move(more));
                }
                mList.setRows(std::move(rows));
                if (!mKeepSelection.empty() && !sameKeys(mList.selectedKeys(), mKeepSelection))
                {
                    // What the user chose, also what a filter hid for a while. (When the list holds just that, nothing is
                    // given back: giving it back would move the cursor and the start of a Shift range to the last row.)
                    mList.setSelectedKeys(mKeepSelection);
                }
                mButtonsDirty = true;       // what is marked or worn may have changed under the selection
            }

            // One row of the folders view and, when it is an open folder, what is in it (sorted as the inventory's setting).
            void addTreeRow(const Entry& entry, int depth, U32 order, std::vector<plus::rmlui::RmlList::Row>& rows,
                            size_t& total, int levels)
            {
                if (++total > MAX_ROWS)
                {
                    return;
                }
                mShownIds.insert(entry.id);
                const bool open = entry.folder && mOpen.count(entry.id) != 0;
                rows.push_back(rowOf(entry, depth, !entry.folder ? plus::rmlui::RmlList::Fold::None
                                                                 : (open ? plus::rmlui::RmlList::Fold::Open
                                                                         : plus::rmlui::RmlList::Fold::Closed)));
                if (!open || levels >= MAX_DEPTH)
                {
                    return;
                }
                // An open folder whose content is not all here (opened before the last start, or not asked for yet): asked
                // for once; the content comes with a change of the folder.
                if (!gInventory.isCategoryComplete(entry.id) && mFetchAsked.insert(entry.id).second)
                {
                    gInventory.fetchDescendentsOf(entry.id);
                }
                LLInventoryModel::cat_array_t*  cats  = nullptr;
                LLInventoryModel::item_array_t* items = nullptr;
                gInventory.getDirectDescendentsOf(entry.id, cats, items);
                std::vector<Entry> children;
                if (cats)
                {
                    for (const LLPointer<LLViewerInventoryCategory>& cat : *cats)
                    {
                        children.push_back(entryOf(cat->getUUID()));
                    }
                }
                if (items)
                {
                    for (const LLPointer<LLViewerInventoryItem>& item : *items)
                    {
                        children.push_back(entryOf(item->getUUID()));
                    }
                }
                sortEntries(children, order);
                for (const Entry& child : children)
                {
                    addTreeRow(child, depth + 1, order, rows, total, levels + 1);
                }
            }

            // A filter in the folders view: what matches, in the index of the marked folders' content, and the folders above
            // it up to the marked folder they are in (those are shown open).
            void markVisible(const std::string& needle, std::set<LLUUID>& visible) const
            {
                for (const Entry& entry : mIndex)
                {
                    if (entry.lower.find(needle) == std::string::npos)
                    {
                        continue;
                    }
                    LLUUID up = entry.parent;
                    for (int depth = 0; up.notNull() && depth < MAX_DEPTH && visible.insert(up).second; ++depth)
                    {
                        const auto above = mIndexAt.find(up);
                        up = above != mIndexAt.end() ? mIndex[above->second].parent : LLUUID::null;
                    }
                }
            }

            // A row of the folders view under a filter, and the children of it that match or hold what matches.
            void addFilteredRow(const Entry& entry, int depth, U32 order, const std::string& needle,
                                const std::set<LLUUID>& visible, std::vector<plus::rmlui::RmlList::Row>& rows,
                                size_t& total, int levels)
            {
                if (++total > MAX_ROWS)
                {
                    return;
                }
                mShownIds.insert(entry.id);
                std::vector<Entry> children;
                const auto found = mIndexChildren.find(entry.id);
                if (entry.folder && found != mIndexChildren.end() && levels < MAX_DEPTH)
                {
                    for (const size_t index : found->second)
                    {
                        const Entry& child = mIndex[index];
                        if (child.lower.find(needle) != std::string::npos || visible.count(child.id))
                        {
                            children.push_back(child);
                        }
                    }
                }
                // (no disclosure: under a filter the folders are open as the matches need, and a click on one does nothing)
                rows.push_back(rowOf(entry, depth, plus::rmlui::RmlList::Fold::None));
                sortEntries(children, order);
                for (const Entry& child : children)
                {
                    addFilteredRow(child, depth + 1, order, needle, visible, rows, total, levels + 1);
                }
            }

            // The columns of the way of showing: a heading sorts the flat list, the folders view is in its own order.
            void applyMode(bool tree)
            {
                if (tree == mTreeApplied)
                {
                    return;
                }
                mTreeApplied = tree;
                const auto kind = tree ? plus::rmlui::RmlList::SortKind::None : plus::rmlui::RmlList::SortKind::Text;
                mList.setTree(tree);
                mList.setColumns({ { "name", getString("col_name"), std::string(), 0, true, kind },
                                   { "type", getString("col_type"), std::string(), TYPE_COLUMN_DP, true, kind } });
            }

            // With a filter that matches nothing the tab says so, and with nothing marked the window says that.
            void setEmptyTextFor(bool filtering)
            {
                const std::string text = filtering ? LLTrans::getString("InventoryNoMatchingFavorites") : getString("empty");
                if (text != mEmptyText)
                {
                    mEmptyText = text;
                    mList.setEmptyText(text);
                }
            }

            void updateButtons()
            {
                LLRmlView* view = host();
                Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                if (!document)
                {
                    return;
                }
                if (mFoldersButtonShown != mTreeMode)
                {
                    mFoldersButtonShown = mTreeMode;
                    if (Rml::Element* button = document->GetElementById("opt_folders"))
                    {
                        button->SetClass("on", mTreeMode);
                    }
                }
                if (mButtonVersion == mList.selectionVersion() && !mButtonsDirty)
                {
                    return;
                }
                mButtonVersion = mList.selectionVersion();
                mButtonsDirty = false;
                const std::vector<LLUUID> ids = selectedIds();
                bool any_favorite = false;
                for (const LLUUID& id : ids)
                {
                    any_favorite = any_favorite || isFavorite(id);
                }
                plus::rmlui::setElementDisabled(document->GetElementById("open"), ids.size() != 1);
                plus::rmlui::setElementDisabled(document->GetElementById("show"), ids.size() != 1);
                plus::rmlui::setElementDisabled(document->GetElementById("unfavorite"), !any_favorite);
            }

            static bool sameKeys(std::vector<std::string> a, std::vector<std::string> b)
            {
                std::sort(a.begin(), a.end());
                std::sort(b.begin(), b.end());
                return a == b;
            }

            // What the user selected last: given back after the rows were made again (the way of showing or a filter hid some
            // of them, the open folders changed what is there).
            void keepSelection()
            {
                mKeepSelection = mList.selectedKeys();
                if (mKeepSelection.size() > MAX_KEPT_SELECTION)
                {
                    mKeepSelection.resize(MAX_KEPT_SELECTION);
                }
            }

            // ---- what the rows do ---------------------------------------------------------------------------------

            std::vector<LLUUID> selectedIds() const
            {
                std::vector<LLUUID> ids;
                for (const std::string& key : mList.selectedKeys())
                {
                    const LLUUID id = idOf(key);
                    if (id.notNull() && gInventory.getObject(id))
                    {
                        ids.push_back(id);
                    }
                }
                return ids;
            }

            static bool isFavorite(const LLUUID& id)
            {
                const LLInventoryObject* object = gInventory.getObject(id);
                return object && get_is_favorite(object);
            }

            void focusFilter()
            {
                LLRmlView* view = host();
                Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                Rml::Element* filter = document ? document->GetElementById("filter") : nullptr;
                if (!filter)
                {
                    return;
                }
                view->setFocus(true);
                {
                    LLRmlView::Scope scope(view);
                    filter->Focus();
                }
                view->markDirty();
            }

            void toggleFoldersView()
            {
                mTreeMode = !mTreeMode;
                gSavedSettings.setBOOL(SETTING_SHOW_FOLDERS, mTreeMode);
                requestRows();      // the selection, the filter and what is open stay
            }

            // The open folders: remembered by the account, the oldest forgotten when there are MAX_OPEN_FOLDERS.
            void toggleOpen(const LLUUID& id)
            {
                if (id.isNull() || !gInventory.getCategory(id) || mFiltering)
                {
                    return;     // (a filter shows the folders above what matched open: nothing to toggle)
                }
                const auto at = std::find(mOpenOrder.begin(), mOpenOrder.end(), id);
                if (at != mOpenOrder.end())
                {
                    mOpenOrder.erase(at);
                    mOpen.erase(id);
                    mFetchAsked.erase(id);      // opened again: asked for again if it is still not all here
                }
                else
                {
                    mOpenOrder.push_back(id);
                    mOpen.insert(id);
                    while (mOpenOrder.size() > MAX_OPEN_FOLDERS)
                    {
                        mOpen.erase(mOpenOrder.front());
                        mFetchAsked.erase(mOpenOrder.front());
                        mOpenOrder.erase(mOpenOrder.begin());
                    }
                }
                saveOpenFolders();
                requestRows();
            }

            void loadOpenFolders()
            {
                mOpen.clear();
                mOpenOrder.clear();
                std::vector<std::string> words;
                LLStringUtil::getTokens(gSavedPerAccountSettings.getString(SETTING_OPEN_FOLDERS), words, " ");
                for (const std::string& word : words)
                {
                    const LLUUID id = idOf(word);
                    if (id.notNull() && mOpen.insert(id).second)
                    {
                        mOpenOrder.push_back(id);
                    }
                }
                while (mOpenOrder.size() > MAX_OPEN_FOLDERS)
                {
                    mOpen.erase(mOpenOrder.front());
                    mOpenOrder.erase(mOpenOrder.begin());
                }
            }

            void saveOpenFolders() const
            {
                std::string text;
                for (const LLUUID& id : mOpenOrder)
                {
                    text += (text.empty() ? "" : " ") + id.asString();
                }
                gSavedPerAccountSettings.setString(SETTING_OPEN_FOLDERS, text);
            }

            // The folders the account no longer has are forgotten (once the inventory's folders are known).
            void pruneOpenFolders()
            {
                if (!gInventory.isInventoryUsable())
                {
                    return;
                }
                const size_t before = mOpenOrder.size();
                mOpenOrder.erase(std::remove_if(mOpenOrder.begin(), mOpenOrder.end(), [this](const LLUUID& id)
                                 {
                                     if (gInventory.getCategory(id))
                                     {
                                         return false;
                                     }
                                     mOpen.erase(id);
                                     mFetchAsked.erase(id);
                                     return true;
                                 }), mOpenOrder.end());
                if (mOpenOrder.size() != before)
                {
                    saveOpenFolders();
                }
            }

            // A double click or Enter on a row: a folder opens or closes in the folders view and is shown in the inventory in
            // the flat one (and while a filter is on); an item is opened as the inventory does.
            void activateKey(const std::string& key)
            {
                const LLUUID id = idOf(key);
                if (id.isNull())
                {
                    return;
                }
                if (gInventory.getCategory(id))
                {
                    if (mTreeApplied && !mFiltering)
                    {
                        toggleOpen(id);
                    }
                    else
                    {
                        queueShow({ id });
                    }
                }
                else if (gInventory.getItem(id))
                {
                    queue([id]() { openItem(id); });
                }
            }

            void queue(std::function<void()> action)
            {
                mQueue.push_back(std::move(action));    // draw() of the next frame runs it
            }

            void runQueued()
            {
                if (mQueue.empty())
                {
                    return;
                }
                std::vector<std::function<void()>> actions;
                actions.swap(mQueue);
                for (std::function<void()>& action : actions)
                {
                    action();
                }
            }

            void queueShow(const std::vector<LLUUID>& ids)
            {
                if (ids.size() == 1)
                {
                    const LLUUID id = ids.front();
                    queue([id]() { show_item_original(id); });
                }
            }

            void unfavorite(const std::vector<LLUUID>& ids)
            {
                for (const LLUUID& id : ids)
                {
                    if (isFavorite(id))
                    {
                        set_favorite(id, false);
                    }
                }
            }

            // What a double click on the item does in the inventory. A folder is shown there. An attachment goes through
            // rez_attachment as LLObjectBridge::performAction does (the RLVa locks; the viewer's focus leaves the list).
            static void openItem(const LLUUID& id)
            {
                if (gInventory.getCategory(id))
                {
                    show_item_original(id);
                    return;
                }
                LLViewerInventoryItem* item = gInventory.getItem(id);
                if (!item)
                {
                    return;
                }
                if (item->getType() == LLAssetType::AT_OBJECT)
                {
                    if (get_is_item_worn(id))
                    {
                        LLAppearanceMgr::instance().removeItemFromAvatar(id);
                    }
                    else
                    {
                        static LLCachedControl<U32> add_attachment_behavior(gSavedSettings, "InventoryAddAttachmentBehavior", 0);
                        rez_attachment(item, nullptr, add_attachment_behavior() == 1);
                        gFocusMgr.setKeyboardFocus(nullptr);
                    }
                    return;
                }
                LLUUID item_id = id;    // the action keeps a reference to it while it runs
                LLInvFVBridgeAction::doAction(item_id, &gInventory);
            }

            // ---- the drag -------------------------------------------------------------------------------------------

            // The selected rows go into the viewer's drag and drop (to the world, an avatar, a chat, the inventory), the way
            // the inventory's tree and its gallery start it. Only while the window's host still holds the mouse (the press
            // was not ended in the frame between the move and now: a drag that began after the button was up would stay on
            // the cursor). A protected folder and a system folder are not dragged. The mouse capture goes from the host to
            // the tool: the host ends its press (onMouseCaptureLost).
            void startViewerDrag()
            {
                LLRmlView* view = host();
                if (!view || !view->hasMouseCapture())
                {
                    return;
                }
                std::vector<EDragAndDropType> types;
                uuid_vec_t cargo;
                for (const LLUUID& id : selectedIds())
                {
                    if (const LLViewerInventoryCategory* cat = gInventory.getCategory(id))
                    {
                        if (plus::invguard::blocksDrag(id) || LLFolderType::lookupIsProtectedType(cat->getPreferredType()))
                        {
                            continue;
                        }
                        types.push_back(LLViewerAssetType::lookupDragAndDropType(cat->getType()));
                        cargo.push_back(id);
                    }
                    else if (const LLViewerInventoryItem* item = gInventory.getItem(id))
                    {
                        types.push_back(LLViewerAssetType::lookupDragAndDropType(item->getType()));
                        cargo.push_back(id);
                    }
                }
                if (!cargo.empty())
                {
                    LLToolDragAndDrop::getInstance()->beginMultiDrag(types, cargo, LLToolDragAndDrop::SOURCE_AGENT);
                }
            }

            // ---- the right-click menu -----------------------------------------------------------------------------

            void openContextMenu(Rml::Event& event)
            {
                event.StopPropagation();    // else the host offers the field's edit menu
                LLRmlView* view = host();
                const std::vector<LLUUID> ids = selectedIds();
                if (!view || ids.empty())
                {
                    return;
                }

                bool all_items = true, all_wearable = true, any_worn = false, any_not_worn = false, any_bodypart = false;
                bool any_favorite = false, all_copyable = true, all_deletable = true, all_cuttable = true, all_shareable = true;
                for (const LLUUID& id : ids)
                {
                    any_favorite = any_favorite || isFavorite(id);
                    all_shareable = all_shareable && can_share_item(id);
                    if (gInventory.getCategory(id))
                    {
                        all_items = false;
                        all_wearable = false;
                        all_copyable = false;
                        // Delete: the folder and what is in it, worn things included (they are taken off after a question: as
                        // the gallery's). Cut: nothing worn in it (it would move with the clipboard's paste).
                        all_deletable = all_deletable && deletable(id);
                        all_cuttable = all_cuttable && get_is_category_and_children_removable(&gInventory, id, true);
                        continue;
                    }
                    const LLViewerInventoryItem* item = gInventory.getItem(id);
                    const Kind kind = item ? kindOf(item->getType()) : K_OTHER;
                    const bool worn = item && isWearableKind(kind) && get_is_item_worn(id);
                    all_wearable = all_wearable && isWearableKind(kind);
                    any_bodypart = any_bodypart || kind == K_BODYPART;
                    any_worn = any_worn || worn;
                    any_not_worn = any_not_worn || !worn;
                    all_copyable = all_copyable && item &&
                                   item->getPermissions().allowOperationBy(PERM_COPY, gAgent.getID(), gAgent.getGroupID());
                    // Delete: a worn item too (taken off after a question). Cut: not a worn item itself (a link to one goes).
                    all_deletable = all_deletable && deletable(id);
                    all_cuttable = all_cuttable && get_is_item_removable(&gInventory, id, true);
                }
                const bool single = ids.size() == 1;
                const bool single_item = single && all_items;
                const LLViewerInventoryItem* one = single_item ? gInventory.getItem(ids.front()) : nullptr;
                const Kind one_kind = one ? kindOf(one->getType()) : K_OTHER;
                const bool single_wearable = single_item && all_wearable;
                const bool single_worn_object = single_wearable && one_kind == K_OBJECT && get_is_item_worn(ids.front());
                bool renameable = single;
                if (single && !all_items)
                {
                    renameable = get_is_category_renameable(&gInventory, ids.front());
                }
                else if (single)
                {
                    renameable = !plus::invguard::blocksItemRename(ids.front());
                }
                const bool wear_group = all_wearable && any_not_worn;
                const bool paste_here = single && !all_items && LLClipboard::instance().hasContents() && pasteAllowedInto(ids.front());

                const bool show_open = single_item && !single_wearable && one_kind != K_LANDMARK;
                const bool show_teleport = single_item && one_kind == K_LANDMARK;
                const bool show_activate = single_item && one_kind == K_GESTURE && !LLGestureMgr::instance().isGestureActive(ids.front());
                const bool show_deactivate = single_item && one_kind == K_GESTURE && LLGestureMgr::instance().isGestureActive(ids.front());
                const bool show_wear = wear_group;
                const bool show_add = wear_group && !any_bodypart;
                const bool show_take_off = all_wearable && any_worn && !any_bodypart;
                const bool group_a = show_open || show_teleport || show_activate || show_deactivate || show_wear || show_add ||
                                     show_take_off || single_worn_object || (single_item && one_kind == K_LANDMARK);
                const bool show_touch = single_worn_object && enable_attachment_touch(ids.front());
                const bool group_b = single || all_shareable;           // show in inventory, properties, rename, share
                const bool show_cut = all_cuttable;
                const bool show_copy = all_items && all_copyable;
                const bool group_c = show_cut || show_copy || paste_here || all_deletable;
                if (!group_a && !group_b && !group_c && !any_favorite)
                {
                    return;     // nothing to offer: no empty menu
                }

                LLUICtrl::CommitCallbackRegistry::ScopedRegistrar registrar;
                registrar.add("Plus.Favorites.Action", [this, ids](LLUICtrl*, const LLSD& param)
                              { menuAction(param.asString(), ids); });
                if (!mMenu.create("menu_plus_favorites.xml"))
                {
                    return;
                }
                mMenu.setItemVisible("open", show_open);
                mMenu.setItemVisible("teleport", show_teleport);
                mMenu.setItemVisible("about", single_item && one_kind == K_LANDMARK);
                mMenu.setItemVisible("activate", show_activate);
                mMenu.setItemVisible("deactivate", show_deactivate);
                mMenu.setItemVisible("wear", show_wear);
                mMenu.setItemVisible("wear_add", show_add);
                mMenu.setItemVisible("take_off", show_take_off);
                mMenu.setItemVisible("edit", single_worn_object);
                mMenu.setItemVisible("touch", show_touch);
                mMenu.setItemVisible("separator_a", group_a && (group_b || group_c));
                mMenu.setItemVisible("show", single);
                mMenu.setItemVisible("properties", single_item);
                mMenu.setItemVisible("rename", renameable);
                mMenu.setItemVisible("share", all_shareable);
                mMenu.setItemVisible("separator_b", (group_a || group_b) && group_c);
                mMenu.setItemVisible("copy", show_copy);
                mMenu.setItemVisible("cut", show_cut);
                mMenu.setItemVisible("paste", paste_here);
                mMenu.setItemVisible("delete", all_deletable);
                mMenu.setItemVisible("separator_favorite", any_favorite && (group_a || group_b || group_c));
                mMenu.setItemVisible("unfavorite", any_favorite);
                mMenu.open(*view, Rml::Vector2f(event.GetParameter<float>("mouse_x", 0.f), event.GetParameter<float>("mouse_y", 0.f)));
            }

            // The menu's item (inside the viewer's menu handling, not RmlUi's): re-checks what it acts on.
            void menuAction(const std::string& action, const std::vector<LLUUID>& ids)
            {
                if (ids.empty())
                {
                    return;
                }
                if (action == "open" || action == "teleport")
                {
                    openItem(ids.front());      // (a landmark asks the first time, as the inventory's double click)
                }
                else if (action == "about")
                {
                    if (const LLViewerInventoryItem* item = gInventory.getItem(ids.front()))
                    {
                        LLSD key;
                        key["type"] = "landmark";
                        key["id"] = item->getUUID();
                        LLFloaterSidePanelContainer::showPanel("places", key);
                    }
                }
                else if (action == "activate" || action == "deactivate")
                {
                    LLViewerInventoryItem* item = gInventory.getItem(ids.front());
                    if (item && item->getType() == LLAssetType::AT_GESTURE)
                    {
                        if (action == "activate")
                        {
                            LLGestureMgr::instance().activateGesture(ids.front());
                        }
                        else
                        {
                            LLGestureMgr::instance().deactivateGesture(ids.front());
                        }
                        gInventory.updateItem(item);
                        gInventory.notifyObservers();
                    }
                }
                else if (action == "wear" || action == "wear_add")
                {
                    for (const LLUUID& id : ids)
                    {
                        LLViewerInventoryItem* item = gInventory.getItem(id);
                        if (!item || !isWearableKind(kindOf(item->getType())) || get_is_item_worn(id))
                        {
                            continue;
                        }
                        const bool replace = action == "wear";
                        if (item->getType() == LLAssetType::AT_OBJECT && replace)
                        {
                            rez_attachment(item, nullptr, true);
                        }
                        else if (item->getType() != LLAssetType::AT_BODYPART || replace)
                        {
                            LLAppearanceMgr::instance().wearItemOnAvatar(id, true, replace);
                        }
                    }
                    gFocusMgr.setKeyboardFocus(nullptr);
                }
                else if (action == "take_off")
                {
                    for (const LLUUID& id : ids)
                    {
                        const LLViewerInventoryItem* item = gInventory.getItem(id);
                        if (item && item->getType() != LLAssetType::AT_BODYPART && get_is_item_worn(id))
                        {
                            LLAppearanceMgr::instance().removeItemFromAvatar(id);
                        }
                    }
                }
                else if (action == "edit" || action == "touch")
                {
                    const LLViewerInventoryItem* item = gInventory.getItem(ids.front());
                    if (item && item->getType() == LLAssetType::AT_OBJECT && get_is_item_worn(ids.front()))
                    {
                        if (action == "edit")
                        {
                            handle_attachment_edit(ids.front());
                        }
                        else
                        {
                            handle_attachment_touch(ids.front());
                        }
                    }
                }
                else if (action == "show")
                {
                    show_item_original(ids.front());
                }
                else if (action == "properties")
                {
                    if (gInventory.getItem(ids.front()))
                    {
                        show_item_profile(ids.front());
                    }
                }
                else if (action == "rename")
                {
                    renamePrompt(ids.front());
                }
                else if (action == "share")
                {
                    uuid_set_t shared;
                    for (const LLUUID& id : ids)
                    {
                        if (can_share_item(id))     // (a folder too)
                        {
                            shared.insert(id);
                        }
                    }
                    if (!shared.empty())
                    {
                        LLAvatarActions::shareWithAvatars(shared, this);
                    }
                }
                else if (action == "copy" || action == "cut")
                {
                    LLClipboard::instance().reset();
                    LLClipboard::instance().setCutMode(action == "cut");
                    for (const LLUUID& id : ids)
                    {
                        if (action == "cut")
                        {
                            const bool removable = gInventory.getCategory(id) ? get_is_category_and_children_removable(&gInventory, id, true)
                                                                              : (gInventory.getItem(id) && get_is_item_removable(&gInventory, id, true));
                            if (removable)
                            {
                                LLClipboard::instance().addToClipboard(id);
                            }
                        }
                        else
                        {
                            const LLViewerInventoryItem* item = gInventory.getItem(id);
                            if (item && item->getPermissions().allowOperationBy(PERM_COPY, gAgent.getID(), gAgent.getGroupID()))
                            {
                                LLClipboard::instance().addToClipboard(id);
                            }
                        }
                    }
                }
                else if (action == "paste")
                {
                    if (gInventory.getCategory(ids.front()))
                    {
                        pasteInto(ids.front());
                    }
                }
                else if (action == "delete")
                {
                    deletePrompt(ids);
                }
                else if (action == "unfavorite")
                {
                    unfavorite(ids);
                }
            }

            // The inventory's paste into a folder (as the gallery's): what was cut moves, what was copied is copied (an item
            // that is a link is linked); the guards of plus/invguard (an RLVa folder lock) may refuse.
            static void pasteInto(const LLUUID& dest)
            {
                if (!LLClipboard::instance().hasContents() || !pasteAllowedInto(dest))
                {
                    return;
                }
                const bool cut = LLClipboard::instance().isCutMode();
                std::vector<LLUUID> objects;
                LLClipboard::instance().pasteFromClipboard(objects);
                for (const LLUUID& pasted : objects)
                {
                    if ((gInventory.getCategory(pasted) || gInventory.getItem(pasted)) &&
                        plus::invguard::refusesPaste(pasted, gInventory.getCategory(pasted) != nullptr, dest))
                    {
                        return;
                    }
                }
                const LLUUID marketplace = gInventory.getMarketplaceListingsUUID();
                for (const LLUUID& pasted : objects)
                {
                    if (marketplace.notNull() && gInventory.isObjectDescendentOf(pasted, marketplace))
                    {
                        continue;   // the marketplace's folders have their own rules
                    }
                    if (LLViewerInventoryCategory* cat = gInventory.getCategory(pasted))
                    {
                        if (cut)
                        {
                            gInventory.changeCategoryParent(cat, dest, false);
                        }
                        else
                        {
                            copy_inventory_category(&gInventory, cat, dest, LLUUID::null, false);
                        }
                    }
                    else if (LLViewerInventoryItem* item = gInventory.getItem(pasted))
                    {
                        if (cut)
                        {
                            gInventory.changeItemParent(item, dest, false);
                        }
                        else if (item->getIsLinkType())
                        {
                            link_inventory_object(dest, pasted, LLPointer<LLInventoryCallback>(nullptr));
                        }
                        else
                        {
                            copy_inventory_item(gAgent.getID(), item->getPermissions().getOwner(), item->getUUID(), dest,
                                                std::string(), LLPointer<LLInventoryCallback>(nullptr));
                        }
                    }
                }
                LLClipboard::instance().setCutMode(false);
            }

            // The inventory's rename question ("RenameItem"), for an item or a folder (the guards of plus/invguard).
            static void renamePrompt(const LLUUID& id)
            {
                const LLInventoryObject* object = gInventory.getObject(id);
                if (!object)
                {
                    return;
                }
                if (gInventory.getCategory(id) ? !get_is_category_renameable(&gInventory, id) : plus::invguard::blocksItemRename(id))
                {
                    return;
                }
                LLSD args;
                args["NAME"] = object->getName();
                LLSD payload;
                payload["id"] = id;
                LLNotificationsUtil::add("RenameItem", args, payload, [](const LLSD& notification, const LLSD& response)
                {
                    if (LLNotificationsUtil::getSelectedOption(notification, response) != 0)
                    {
                        return;     // cancelled
                    }
                    std::string new_name = response["new_name"].asString();
                    LLStringUtil::trim(new_name);
                    const LLUUID target = notification["payload"]["id"].asUUID();
                    if (new_name.empty())
                    {
                        return;
                    }
                    if (LLViewerInventoryCategory* cat = gInventory.getCategory(target))
                    {
                        if (cat->getName() != new_name && get_is_category_renameable(&gInventory, target))
                        {
                            rename_category(&gInventory, target, new_name);
                        }
                    }
                    else if (LLViewerInventoryItem* item = gInventory.getItem(target))
                    {
                        if (item->getName() != new_name && !plus::invguard::blocksItemRename(target))
                        {
                            LLSD updates;
                            updates["name"] = new_name;
                            update_inventory_item(target, updates, nullptr);
                        }
                    }
                });
            }

            // Can this go (the menu's test, and the answer's test again)? Not what is in the trash already; a folder with
            // all that is in it (what is worn is taken off in deleteConfirmed); an item, worn or not (as the gallery's menu).
            static bool deletable(const LLUUID& id)
            {
                if (inTrash(id))
                {
                    return false;   // (the removable tests say yes there: it would be put in the trash again)
                }
                return gInventory.getCategory(id) ? get_is_category_and_children_removable(&gInventory, id, false)
                                                  : (gInventory.getItem(id) && get_is_item_removable(&gInventory, id, false));
            }

            // What is worn at or under an id (a link to a worn item is not counted: deleting a link does not take the thing
            // off), and whether one of it is a shape, skin, hair or eyes (which must be replaced, not removed). An active
            // gesture counts as worn for the inventory but is not taken off with removeItemsFromAvatar (that only drops the
            // outfit's link): it goes in `gestures`, which only makes the question "worn things" (trash() deactivates it).
            static void wornIn(const LLUUID& id, uuid_vec_t& worn, uuid_vec_t& gestures, bool& required)
            {
                LLInventoryModel::cat_array_t  cats;
                LLInventoryModel::item_array_t items;
                if (gInventory.getCategory(id))
                {
                    gInventory.collectDescendents(id, cats, items, false);
                }
                else if (LLViewerInventoryItem* item = gInventory.getItem(id))
                {
                    items.push_back(item);
                }
                for (const LLPointer<LLViewerInventoryItem>& item : items)
                {
                    if (item->getIsLinkType() || !get_is_item_worn(item))
                    {
                        continue;
                    }
                    if (item->getType() == LLAssetType::AT_GESTURE)
                    {
                        gestures.push_back(item->getUUID());
                        continue;
                    }
                    worn.push_back(item->getUUID());
                    const LLWearableType::EType type = item->getWearableType();
                    required = required || type == LLWearableType::WT_SHAPE || type == LLWearableType::WT_SKIN ||
                               type == LLWearableType::WT_HAIR || type == LLWearableType::WT_EYES;
                }
            }

            // The selection without what is inside another selected folder (that goes with the folder, once): each id's
            // chain of folders above it is followed once (not every id against every other).
            static std::vector<LLUUID> topLevel(const std::vector<LLUUID>& ids)
            {
                uuid_set_t folders;
                for (const LLUUID& id : ids)
                {
                    if (gInventory.getCategory(id))
                    {
                        folders.insert(id);
                    }
                }
                std::vector<LLUUID> top;
                for (const LLUUID& id : ids)
                {
                    bool inside = false;
                    const LLInventoryObject* object = gInventory.getObject(id);
                    LLUUID parent = object ? object->getParentUUID() : LLUUID::null;
                    for (int depth = 0; parent.notNull() && depth < MAX_DEPTH && !inside; ++depth)
                    {
                        inside = folders.count(parent) != 0;
                        const LLInventoryObject* above = gInventory.getObject(parent);
                        parent = above ? above->getParentUUID() : LLUUID::null;
                    }
                    if (!inside)
                    {
                        top.push_back(id);
                    }
                }
                return top;
            }

            // "Delete" as the inventory's gallery asks it (LLInventoryGallery::deleteSelection): a worn shape, skin, hair or
            // eyes inside is said to be needed; worn things inside are taken off after a question; else the usual question.
            static void deletePrompt(const std::vector<LLUUID>& ids)
            {
                bool has_worn = false;
                bool needs_replacement = false;
                for (const LLUUID& id : ids)
                {
                    uuid_vec_t worn, gestures;
                    wornIn(id, worn, gestures, needs_replacement);
                    has_worn = has_worn || !worn.empty() || !gestures.empty();
                }
                if (needs_replacement)
                {
                    LLNotificationsUtil::add("CantDeleteRequiredClothing");
                    return;
                }
                auto answer = [ids](const LLSD& notification, const LLSD& response)
                {
                    if (LLNotificationsUtil::getSelectedOption(notification, response) == 0)
                    {
                        deleteConfirmed(ids);
                    }
                };
                if (has_worn)
                {
                    LLNotificationsUtil::add("DeleteWornItems", LLSD(), LLSD(), answer);
                    return;
                }
                if (!LLInventoryAction::sDeleteConfirmationDisplayed)    // ask for the confirmation at least once per session
                {
                    LLNotifications::instance().setIgnored("DeleteItems", false);
                    LLInventoryAction::sDeleteConfirmationDisplayed = true;
                }
                LLSD args;
                args["QUESTION"] = LLTrans::getString("DeleteItem");
                LLNotificationsUtil::add("DeleteItems", args, LLSD(), answer);
            }

            // After the answer: everything is looked at again (what was worn or allowed may have changed while the question
            // was open). What is not worn goes to the trash at once (trash(): the way the inventory's tree deletes, on purpose
            // not the gallery's remove_inventory_*, which erases on the server and would take what is inside a folder with
            // it). What is worn (and a folder with worn things in it) goes to the trash after it was taken off. A shape, skin,
            // hair or eyes worn now keeps its row; an RLV lock keeps what it locks. The trash's "full" question is asked once
            // for what went at once and once for what went after the take-off, and only when something went.
            static void deleteConfirmed(const std::vector<LLUUID>& ids)
            {
                uuid_vec_t worn;
                uuid_vec_t item_deletion_list;
                uuid_vec_t cat_deletion_list;
                bool moved = false;
                for (const LLUUID& id : topLevel(ids))
                {
                    if (!deletable(id))
                    {
                        continue;
                    }
                    uuid_vec_t worn_here, gestures;
                    bool required = false;
                    wornIn(id, worn_here, gestures, required);
                    if (required)
                    {
                        continue;
                    }
                    if (worn_here.empty())
                    {
                        moved = trash(id) || moved;
                        continue;
                    }
                    worn.insert(worn.end(), worn_here.begin(), worn_here.end());
                    (gInventory.getCategory(id) ? cat_deletion_list : item_deletion_list).push_back(id);
                }
                if (plus::rlv::enabled())
                {
                    plus::rlv::dropLockedFromDeletion(worn, item_deletion_list, cat_deletion_list);
                }
                if (!worn.empty())
                {
                    // (the answer of the avatar comes later: what was asked may be in the trash by then: trash() looks)
                    LLAppearanceMgr::instance().removeItemsFromAvatar(worn, [item_deletion_list, cat_deletion_list]()
                    {
                        bool moved_later = false;
                        for (const LLUUID& id : item_deletion_list)
                        {
                            moved_later = trash(id) || moved_later;
                        }
                        for (const LLUUID& id : cat_deletion_list)
                        {
                            moved_later = trash(id) || moved_later;
                        }
                        if (moved_later)
                        {
                            gInventory.checkTrashOverflow();
                        }
                    });
                }
                if (moved)
                {
                    gInventory.checkTrashOverflow();
                }
            }

            // To the trash, as the inventory's tree does it (LLInvFVBridge::removeBatch): an active gesture (one that is no
            // link: a link's reading is the original's, and deleting a link does not switch the original off) is switched
            // off first, also in a folder; an open preview of an item is closed (a script's not); a folder is moved
            // (removeCategory would ask about a full trash for each one). False when nothing was moved.
            static bool trash(const LLUUID& id)
            {
                const LLUUID trash_id = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
                if (trash_id.isNull() || inTrash(id))
                {
                    return false;
                }
                if (LLViewerInventoryCategory* cat = gInventory.getCategory(id))
                {
                    if (!get_is_category_removable(&gInventory, id))
                    {
                        return false;
                    }
                    LLInventoryModel::cat_array_t  cats;
                    LLInventoryModel::item_array_t items;
                    gInventory.collectDescendents(id, cats, items, false);
                    for (const LLPointer<LLViewerInventoryItem>& item : items)
                    {
                        deactivateGestureItem(item);
                    }
                    gInventory.changeCategoryParent(cat, trash_id, true);
                    return true;
                }
                if (LLViewerInventoryItem* item = gInventory.getItem(id))
                {
                    if (item->getType() != LLAssetType::AT_LSL_TEXT)
                    {
                        LLPreview::hide(id, true);
                    }
                    deactivateGestureItem(item);
                    gInventory.removeItem(id);
                    return true;
                }
                return false;
            }

            static void deactivateGestureItem(const LLViewerInventoryItem* item)
            {
                if (item && !item->getIsLinkType() && item->getType() == LLAssetType::AT_GESTURE &&
                    LLGestureMgr::instance().isGestureActive(item->getUUID()))
                {
                    LLGestureMgr::instance().deactivateGesture(item->getUUID());
                }
            }

            plus::rmlui::RmlList mList;
            plus::rmlui::SearchBox mSearch;     // the filter field, its hint and clear button
            plus::rmlui::ContextMenu mMenu;
            std::string mKindText[K_COUNT];
            std::string mEmptyText;
            InventoryWatch mWatch;
            std::vector<Entry> mFavorites;      // the scan, in the inventory's sort order
            std::map<LLUUID, Snapshot> mSnap;   // what the scan knew of the marked items and folders and the folders above them
            std::set<LLUUID> mShownIds;         // the rows of the folders view (what is in an open folder too)
            std::vector<Entry> mIndex;          // the content of the marked folders (a filter in the folders view)
            std::map<LLUUID, std::vector<size_t>> mIndexChildren;   // ... by the folder they are in (into mIndex)
            std::map<LLUUID, size_t> mIndexAt;  // ... and where each is in mIndex (a filter climbs by Entry::parent)
            std::set<LLUUID> mIndexIds;         // ... and the marked folders themselves
            bool mIndexValid = false;
            std::set<LLUUID> mOpen;             // the open folders of the folders view (PlusFavoritesOpenFolders) ...
            std::vector<LLUUID> mOpenOrder;     // ... in the order they were opened
            std::set<LLUUID> mFetchAsked;       // the open folders whose content was asked for
            std::vector<std::string> mKeepSelection;
            std::vector<std::function<void()>> mQueue;     // what opens windows or moves the focus: draw() runs it
            bool mWatching = false;
            bool mTreeMode = false;             // the folders view is wanted (PlusFavoritesShowFolders)
            bool mTreeApplied = false;          // the list's columns and tree flag are those of the folders view
            bool mFiltering = false;            // the rows shown are those of a filter
            bool mFoldersButtonShown = false;   // the "Folders" button shows mTreeMode
            bool mScanDirty = false;            // the next beforeUpdate walks the inventory
            bool mRowsDirty = false;            // ... and makes the rows
            bool mPending = false;              // the inventory changed in a way that wants a scan (waits MIN_SCAN_SECONDS)
            bool mPendingRows = false;          // ... or only the rows
            bool mDragRequested = false;
            bool mButtonsDirty = true;
            unsigned mButtonVersion = 0;
            S32 mCofVersion = -1;
            LLTimer mSinceWork;
        };
    }

    void addRmlFloater(const char* floater_name)
    {
        LLFloaterReg::add(floater_name, "floater_plus_favorites_rml.xml",
                          (LLFloaterBuildFunc)&LLFloaterReg::build<FavoritesRmlFloater>);
    }
}
