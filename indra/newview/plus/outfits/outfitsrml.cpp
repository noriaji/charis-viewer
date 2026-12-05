/**
 * @file outfitsrml.cpp
 * @brief Outfits window (My Outfits and Worn), the RmlUi version of the outfit list (research/398 5): the rows come from
 *        plus::outfits::OutfitListModel (the contents of an outfit are built from the inventory's data when it is opened),
 *        the document is app_settings/plus/rmlui/outfits.rml. The outfit edit panel and the gallery stay in the XUI
 *        "appearance" window (the old list there is frozen: safe mode and PlusRmlUiWindows off).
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

// What is not here yet (research/398 5, 7): dragging an item from the inventory onto an outfit and dragging an outfit into
// a folder (the host plus/rmlui/rmlhost has no drag and drop: a part of its own), the keyboard walk through the rows,
// and the items' icons. The XUI "appearance" window stays the way in to those until they are.

#include "llviewerprecompiledheaders.h"

#include "outfitactions.h"
#include "outfitlistmodel.h"

#include "plus/plus.h"
#include "plus/rmlui/rmlfloater.h"
#include "plus/rmlui/rmlhost.h"
#include "plus/rmlui/rmllist.h"
#include "plus/rmlui/rmlmenu.h"
#include "plus/rmlui/rmlsearch.h"
#include "plus/safemode/safemode.h"

#include "llappearancemgr.h"
#include "llfloaterreg.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "lltrans.h"
#include "llviewercontrol.h"
#include "llviewerinventory.h"
#include "llwearableitemslist.h"

namespace plus::outfits
{
    namespace
    {
        constexpr char FLOATER_NAME[] = "plus_outfits";
        constexpr int FILTER_MAX_BYTES = 256 * 4;   // outfits.rml's maxlength (256 characters, up to 4 bytes each)
        constexpr int INDENT_BASE_DP = 6;
        constexpr int INDENT_STEP_DP = 14;

        class OutfitsRmlFloater : public plus::rmlui::RmlFloater
        {
            friend class ::LLFloaterReg;

        public:
            ~OutfitsRmlFloater() override
            {
                closeDocument();    // before the model, the list and the menu go
                mMenu.hide();
            }

            void draw() override
            {
                mModel.setSelected(mSelOutfit);
                mModel.pump();
                if (mModel.takeSelectedFetched())
                {
                    mButtonsDirty = true;   // the selected outfit's data is all there now: "wear" and the others can be worked out
                }
                // A change that came by itself (a request came back, the data of a closed outfit arrived, a change of
                // clothes, a filter applied after the typing paused) is drawn without waiting for the mouse
                if (mTreeDirty || mButtonsDirty || mModel.version() != mShownVersion ||
                    LLAppearanceMgr::instance().getCOFVersion() != mCofVersion)
                {
                    markDirty();
                }
                RmlFloater::draw();
            }

        protected:
            void afterLoad(Rml::ElementDocument& document) override
            {
                LLRmlView* view = host();
                if (!view)
                {
                    return;
                }
                mSearch.attach(*view, document, "filter", FILTER_MAX_BYTES);
                mWorn.attach(document, "worn_list", true);
                for (const char* event : { "click", "keydown", "mousedown" })
                {
                    view->listen(document.GetElementById("worn_list"), event);
                }
                for (const char* event : { "click", "mousedown" })
                {
                    view->listen(document.GetElementById("tree"), event);
                }
                for (const char* id : { "tab_mine", "tab_worn", "opt_expand", "opt_collapse", "opt_fav", "opt_folders",
                                        "opt_whole", "act_wear", "act_add", "act_takeoff", "act_edit", "act_menu",
                                        "worn_takeoff", "worn_edit", "worn_save", "worn_saveas" })
                {
                    view->listen(document.GetElementById(id), "click");
                }
                mTreeDirty = true;
                mOptionsApplied = false;
                mButtonsDirty = true;
                mPageApplied = false;
                mTreeRows.clear();      // the document is new: nothing of the old rows is in it
                mTreeBuilt = false;
            }

            void beforeUpdate() override
            {
                syncModel();
                if (mPageApplied == false)
                {
                    applyPage();
                }
                if (mTreeDirty || mModel.version() != mShownVersion)
                {
                    renderTree();
                }
                if (mPage == Page::Worn)
                {
                    refreshWorn();
                }
                mWorn.apply();
                if (mButtonsDirty)
                {
                    updateButtons();
                }
            }

            void afterUpdate() override
            {
                mWorn.afterUpdate();
                if (mPendingScroll >= 0.f)
                {
                    LLRmlView* view = host();
                    Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                    if (Rml::Element* tree = document ? document->GetElementById("tree") : nullptr)
                    {
                        tree->SetScrollTop(mPendingScroll);
                    }
                    mPendingScroll = -1.f;
                }
            }

            // In RmlUi's event: no element is removed here (the tree and the list change in beforeUpdate).
            void onEvent(Rml::Event& event) override
            {
                const Rml::Element* element = event.GetCurrentElement();
                if (!element)
                {
                    return;
                }
                if (mSearch.handleEvent(event))
                {
                    return;     // the text is taken in syncModel()
                }
                const std::string id = element->GetId();
                const Rml::EventId type = event.GetId();
                if (type == Rml::EventId::Click && plus::rmlui::isElementDisabled(element))
                {
                    return;     // a disabled button takes no click (RmlUi 6.3 does not stop it)
                }
                if (id == "tree")
                {
                    onTreeEvent(event);
                }
                else if (id == "worn_list")
                {
                    if (mWorn.handleEvent(event) == plus::rmlui::RmlList::Result::Selection)
                    {
                        mButtonsDirty = true;
                    }
                }
                else if (type == Rml::EventId::Click)
                {
                    onButton(id);
                }
                markDirty();
            }

            void unbind() override
            {
                mSearch.detach();
                mWorn.detach();
            }

        private:
            enum class Page { Mine, Worn };

            explicit OutfitsRmlFloater(const LLSD& key)
            :   RmlFloater(key)
            {
            }

            void markDirty()
            {
                if (LLRmlView* view = host())
                {
                    view->markDirty();
                }
            }

            // The settings and the filter into the model; the worn outfit and the worn marks follow the current outfit
            void syncModel()
            {
                static LLCachedControl<bool> show_folders(gSavedSettings, "OutfitListShowFolders", true);
                static LLCachedControl<S32> sort_order(gSavedSettings, "OutfitListSortOrder", 0);
                static LLCachedControl<bool> show_whole(gSavedSettings, "OutfitListFilterFullList", true);
                if (!mOptionsApplied || show_folders != mFolders || (sort_order != 0) != mFavFirst || show_whole != mWhole)
                {
                    mFolders = show_folders;
                    mFavFirst = sort_order != 0;
                    mWhole = show_whole;
                    mOptionsApplied = true;
                    mModel.setOptions(mFolders, mFavFirst);
                    applyOptionButtons();
                    mTreeDirty = true;
                }
                if (mSearch.takeChanged() || mWhole != mModel.showWhole())
                {
                    std::string text = mSearch.text();
                    LLStringUtil::trim(text);
                    mModel.setFilter(text, mWhole);
                }
                const S32 cof_version = LLAppearanceMgr::instance().getCOFVersion();
                if (cof_version != mCofVersion)
                {
                    mCofVersion = cof_version;
                    mBase = LLAppearanceMgr::instance().getBaseOutfitUUID();
                    mTreeDirty = true;
                    mButtonsDirty = true;
                    mWornDirty = true;
                }
            }

            void applyOptionButtons()
            {
                LLRmlView* view = host();
                Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                if (!document)
                {
                    return;
                }
                const std::pair<const char*, bool> toggles[] = { { "opt_fav", mFavFirst }, { "opt_folders", mFolders },
                                                                 { "opt_whole", mWhole } };
                for (const std::pair<const char*, bool>& toggle : toggles)
                {
                    if (Rml::Element* button = document->GetElementById(toggle.first))
                    {
                        button->SetClass("on", toggle.second);
                    }
                }
            }

            void applyPage()
            {
                LLRmlView* view = host();
                Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                if (!document)
                {
                    return;
                }
                mPageApplied = true;
                const bool mine = mPage == Page::Mine;
                if (Rml::Element* e = document->GetElementById("panel_mine")) e->SetClass("hidden", !mine);
                if (Rml::Element* e = document->GetElementById("panel_worn")) e->SetClass("hidden", mine);
                if (Rml::Element* e = document->GetElementById("tab_mine")) e->SetClass("active", mine);
                if (Rml::Element* e = document->GetElementById("tab_worn")) e->SetClass("active", !mine);
                mWornDirty = true;
                mButtonsDirty = true;
            }

            // The kind and id of the row an event hit (the nearest element with rid)
            static Rml::Element* rowOf(Rml::Event& event)
            {
                Rml::Element* row = event.GetTargetElement();
                while (row && !row->HasAttribute("rid"))
                {
                    row = row->GetParentNode();
                }
                return row;
            }

            void onTreeEvent(Rml::Event& event)
            {
                Rml::Element* row = rowOf(event);
                if (!row)
                {
                    return;
                }
                const LLUUID id(row->GetAttribute<Rml::String>("rid", ""));
                const std::string kind = row->GetAttribute<Rml::String>("rkind", "");
                if (id.isNull())
                {
                    return;
                }
                const bool right = event.GetId() == Rml::EventId::Mousedown;
                if (right && event.GetParameter<int>("button", 0) != 1)
                {
                    return;     // the left press is taken at the click
                }
                const bool ctrl = event.GetParameter<bool>("ctrl_key", false);
                if (kind == "i")
                {
                    const LLUUID outfit(row->GetAttribute<Rml::String>("routfit", ""));
                    if (!ctrl || mSelOutfit != outfit)
                    {
                        mSelItems.clear();
                    }
                    if (ctrl && mSelItems.count(id) > 0 && !right)
                    {
                        mSelItems.erase(id);
                    }
                    else
                    {
                        mSelItems.insert(id);
                    }
                    mSelOutfit = outfit;
                }
                else
                {
                    mSelItems.clear();
                    mSelOutfit = (kind == "o") ? id : LLUUID::null;  // a folder row is not an outfit: nothing to act on
                    if (kind == "o")
                    {
                        mModel.touch(id);   // "wear", "add" and "take off" look at the data of the outfit
                    }
                    if (!right)
                    {
                        mModel.setOpen(id, !mModel.isOpen(id));     // a click on the header opens and closes it
                    }
                }
                mTreeDirty = true;
                mButtonsDirty = true;
                if (right)
                {
                    event.StopPropagation();    // else the host offers the field's edit menu
                    openContextMenu(event, kind, id);
                }
            }

            void openContextMenu(Rml::Event& event, const std::string& kind, const LLUUID& id)
            {
                LLRmlView* view = host();
                if (!view)
                {
                    return;
                }
                const Rml::Vector2f point(event.GetParameter<float>("mouse_x", 0), event.GetParameter<float>("mouse_y", 0));
                if (kind == "i")
                {
                    uuid_vec_t ids(mSelItems.begin(), mSelItems.end());
                    S32 x = 0;
                    S32 y = 0;
                    view->contextToLocal(point, x, y);
                    LLWearableItemsList::ContextMenu::instance().show(view, ids, x, y);
                }
                else if (kind == "o")
                {
                    showOutfitMenu(*view, point);
                }
            }

            // The outfit's menu of the XUI list (menu_outfit_tab.xml), for the selected outfit
            void showOutfitMenu(LLRmlView& view, Rml::Vector2f point)
            {
                const LLUUID outfit = mSelOutfit;
                if (outfit.isNull())
                {
                    return;
                }
                LLUICtrl::CommitCallbackRegistry::ScopedRegistrar registrar;
                LLUICtrl::EnableCallbackRegistry::ScopedRegistrar enable;
                registrar.add("Outfit.WearReplace", [outfit](LLUICtrl*, const LLSD&) { wearOutfit(outfit); });
                registrar.add("Outfit.WearAdd", [outfit](LLUICtrl*, const LLSD&) { addOutfit(outfit); });
                registrar.add("Outfit.TakeOff", [outfit](LLUICtrl*, const LLSD&) { takeOffOutfit(outfit); });
                registrar.add("Outfit.Edit", [](LLUICtrl*, const LLSD&) { editWornOutfit(); });
                registrar.add("Outfit.Rename", [outfit](LLUICtrl*, const LLSD&) { renameOutfit(outfit); });
                registrar.add("Outfit.Delete", [outfit](LLUICtrl*, const LLSD&) { deleteOutfit(outfit); });
                registrar.add("Outfit.Thumbnail", [outfit](LLUICtrl*, const LLSD&) { changeThumbnail(outfit); });
                registrar.add("Outfit.Favorite", [outfit](LLUICtrl*, const LLSD&) { toggleFavorite(outfit); });
                registrar.add("Outfit.Save", [outfit](LLUICtrl*, const LLSD&) { saveOverOutfit(outfit); });
                enable.add("Outfit.OnEnable", [outfit](LLUICtrl*, const LLSD& param) -> bool
                {
                    const std::string name = param.asString();
                    if (name == "rename") return canRenameOutfit(outfit);
                    if (name == "wear_replace") return canWearOutfit(outfit);
                    if (name == "wear_add") return canAddOutfit(outfit);
                    if (name == "take_off") return canTakeOffOutfit(outfit);
                    return true;
                });
                enable.add("Outfit.OnVisible", [outfit](LLUICtrl*, const LLSD& param) -> bool
                {
                    const std::string name = param.asString();
                    if (name == "edit") return isWornOutfit(outfit);
                    if (name == "delete") return canDeleteOutfit(outfit);
                    if (name == "favorites_add") return !isFavoriteOutfit(outfit) && gInventory.getCategory(outfit);
                    if (name == "favorites_remove") return isFavoriteOutfit(outfit);
                    return true;
                });
                mMenu.show(view, "menu_outfit_tab.xml", point);
            }

            void onButton(const std::string& id)
            {
                if (id == "tab_mine" || id == "tab_worn")
                {
                    mPage = (id == "tab_mine") ? Page::Mine : Page::Worn;
                    mPageApplied = false;
                    return;
                }
                if (id == "opt_expand" || id == "opt_collapse")
                {
                    mModel.setAllOpen(id == "opt_expand");
                }
                else if (id == "opt_fav")
                {
                    gSavedSettings.setS32("OutfitListSortOrder", gSavedSettings.getS32("OutfitListSortOrder") ? 0 : 1);
                }
                else if (id == "opt_folders")
                {
                    gSavedSettings.setBOOL("OutfitListShowFolders", !gSavedSettings.getBOOL("OutfitListShowFolders"));
                }
                else if (id == "opt_whole")
                {
                    gSavedSettings.setBOOL("OutfitListFilterFullList", !gSavedSettings.getBOOL("OutfitListFilterFullList"));
                }
                else if (id == "act_wear")
                {
                    if (!mSelItems.empty())
                    {
                        wear_multiple(uuid_vec_t(mSelItems.begin(), mSelItems.end()), false);
                    }
                    else
                    {
                        wearOutfit(mSelOutfit);
                    }
                }
                else if (id == "act_add")
                {
                    addOutfit(mSelOutfit);
                }
                else if (id == "act_takeoff")
                {
                    if (!mSelItems.empty())
                    {
                        takeOffItems(std::vector<LLUUID>(mSelItems.begin(), mSelItems.end()));
                    }
                    else
                    {
                        takeOffOutfit(mSelOutfit);
                    }
                }
                else if (id == "act_edit" || id == "worn_edit")
                {
                    editWornOutfit();
                }
                else if (id == "act_menu")
                {
                    LLRmlView* view = host();
                    Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                    Rml::Element* button = document ? document->GetElementById("act_menu") : nullptr;
                    if (button && view)
                    {
                        const Rml::Vector2f at = button->GetAbsoluteOffset(Rml::BoxArea::Border);
                        showOutfitMenu(*view, Rml::Vector2f(at.x, at.y + button->GetBox().GetSize(Rml::BoxArea::Border).y));
                    }
                }
                else if (id == "worn_takeoff")
                {
                    std::vector<LLUUID> ids;
                    for (const std::string& key : mWorn.selectedKeys())
                    {
                        ids.emplace_back(key);
                    }
                    takeOffItems(ids);
                }
                else if (id == "worn_save" || id == "worn_saveas")
                {
                    saveWornOutfit(id == "worn_saveas");
                }
                mButtonsDirty = true;
            }

            static std::string classes(const char* base, bool selected, bool worn, bool favorite)
            {
                std::string out = base;
                if (selected) out += " selected";
                if (worn) out += " of-worn";
                if (favorite) out += " of-fav";
                return out;
            }

            // One row of the tree as it is in the document; a change of the list patches the rows that differ, so an
            // arrival of data (many in a row while a search asks) does not rebuild the rows that stay as they were.
            struct TreeRow
            {
                std::string cls;        // class attribute
                std::string kind;       // rkind: f (folder), o (outfit), i (item), empty: a line of text
                std::string id;         // rid
                std::string outfit;     // routfit (items)
                int indent = 0;         // padding-left in dp
                std::string inner;      // inner RML

                bool operator==(const TreeRow& other) const
                {
                    return indent == other.indent && cls == other.cls && kind == other.kind && id == other.id &&
                           outfit == other.outfit && inner == other.inner;
                }
            };

            static Rml::ElementPtr makeRow(Rml::ElementDocument& document, const TreeRow& row)
            {
                Rml::ElementPtr element = document.CreateElement("div");
                element->SetAttribute("class", row.cls);
                if (!row.kind.empty())
                {
                    element->SetAttribute("rkind", row.kind);
                    element->SetAttribute("rid", row.id);
                    if (!row.outfit.empty())
                    {
                        element->SetAttribute("routfit", row.outfit);
                    }
                }
                element->SetProperty("padding-left", std::to_string(row.indent) + "dp");
                element->SetInnerRML(row.inner);
                return element;
            }

            // The rows of My Outfits: folder rows, outfit rows, and under an open outfit its items (or one line that says
            // it is loading, empty or could not be loaded). Made again when the model, the selection or what is worn
            // changed (it is made here, in beforeUpdate).
            void renderTree()
            {
                LLRmlView* view = host();
                Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                Rml::Element* tree = document ? document->GetElementById("tree") : nullptr;
                if (!tree)
                {
                    return;
                }
                mTreeDirty = false;
                mButtonsDirty = true;   // what the outfit holds decides what can be done with it
                mShownVersion = mModel.version();

                // The selection is only of what is on the list: an outfit that is gone, an item whose outfit was closed
                if (mSelOutfit.notNull() && !mModel.find(mSelOutfit))
                {
                    mSelOutfit.setNull();
                    mSelItems.clear();
                    mButtonsDirty = true;
                }
                std::set<LLUUID> shown_items;
                const bool filtering = !mModel.filter().empty();
                std::vector<TreeRow> rows;
                std::size_t shown = 0;
                for (const OutfitListModel::Entry& entry : mModel.entries())
                {
                    if (!mModel.isShown(entry))
                    {
                        continue;
                    }
                    ++shown;
                    const int depth = (filtering || entry.path.empty()) ? 0 : static_cast<int>(entry.path.size()) - 1;
                    const bool open = mModel.isOpen(entry.id);
                    const bool selected = entry.id == mSelOutfit && mSelItems.empty();
                    const bool worn = !entry.folder && entry.id == mBase;
                    TreeRow row;
                    row.cls = classes(entry.folder ? "ps-list-row of-folder" : "ps-list-row of-outfit", selected, worn,
                                      entry.favorite);
                    row.kind = entry.folder ? "f" : "o";
                    row.id = entry.id.asString();
                    row.indent = INDENT_BASE_DP + INDENT_STEP_DP * depth;
                    row.inner = std::string("<span class=\"of-arrow\">") + (open ? "-" : "+") + "</span> " +
                                plus::rmlui::escapeRml(entry.name);
                    rows.push_back(std::move(row));
                    if (!entry.folder && open)
                    {
                        appendContents(rows, entry, depth + 1, shown_items);
                    }
                }
                for (std::set<LLUUID>::iterator it = mSelItems.begin(); it != mSelItems.end();)
                {
                    if (shown_items.count(*it) == 0)
                    {
                        it = mSelItems.erase(it);
                        mButtonsDirty = true;
                    }
                    else
                    {
                        ++it;
                    }
                }
                if (shown == 0)
                {
                    TreeRow row;
                    row.cls = "ps-list-empty";
                    row.inner = plus::rmlui::escapeRml(LLTrans::getString(filtering ? "InventoryNoMatchingItems"
                                                                                    : "PlusOutfitsNone"));
                    rows.push_back(std::move(row));
                }
                if (filtering && mModel.searchMore() > 0)
                {
                    // the matches that are not built ("and N more")
                    LLStringUtil::format_map_t args;
                    args["[COUNT]"] = std::to_string(mModel.searchMore());
                    TreeRow row;
                    row.cls = "ps-list-empty";
                    row.inner = plus::rmlui::escapeRml(LLTrans::getString("PlusOutfitsSearchMore", args));
                    rows.push_back(std::move(row));
                }
                patchTree(*tree, *document, rows);
            }

            // Brings the tree element to `rows`: the rows that are the same at the top and at the bottom stay, what is
            // between is replaced. The scroll position stays with the rows that stay.
            void patchTree(Rml::Element& tree, Rml::ElementDocument& document, std::vector<TreeRow>& rows)
            {
                if (!mTreeBuilt || static_cast<std::size_t>(tree.GetNumChildren()) != mTreeRows.size())
                {
                    // not known what is inside (the first time, or the document changed it): all of it is made
                    const float scroll = tree.GetScrollTop();
                    while (tree.GetNumChildren() > 0)
                    {
                        tree.RemoveChild(tree.GetChild(tree.GetNumChildren() - 1));
                    }
                    mTreeRows.clear();
                    mTreeBuilt = true;
                    mPendingScroll = scroll;
                }
                std::size_t top = 0;
                while (top < mTreeRows.size() && top < rows.size() && mTreeRows[top] == rows[top])
                {
                    ++top;
                }
                std::size_t bottom = 0;
                while (bottom < mTreeRows.size() - top && bottom < rows.size() - top &&
                       mTreeRows[mTreeRows.size() - 1 - bottom] == rows[rows.size() - 1 - bottom])
                {
                    ++bottom;
                }
                if (top + bottom == mTreeRows.size() && top + bottom == rows.size())
                {
                    return;     // nothing differs
                }
                for (std::size_t i = mTreeRows.size() - bottom; i > top; --i)
                {
                    tree.RemoveChild(tree.GetChild(static_cast<int>(i) - 1));
                }
                for (std::size_t i = top; i < rows.size() - bottom; ++i)
                {
                    tree.InsertBefore(makeRow(document, rows[i]), tree.GetChild(static_cast<int>(i)));
                }
                mTreeRows = std::move(rows);
            }

            void appendContents(std::vector<TreeRow>& rows, const OutfitListModel::Entry& outfit, int depth,
                                std::set<LLUUID>& shown_items)
            {
                const LLInventoryModel::item_array_t* items = mModel.items(outfit.id);
                const int indent = INDENT_BASE_DP + INDENT_STEP_DP * depth;
                std::size_t count = 0;
                if (items)
                {
                    for (std::size_t index = 0; index < items->size(); ++index)
                    {
                        const LLViewerInventoryItem* item = (*items)[index].get();
                        if (!mModel.itemShown(outfit.id, index))
                        {
                            continue;
                        }
                        ++count;
                        shown_items.insert(item->getUUID());
                        TreeRow row;
                        row.cls = classes("ps-list-row of-item", mSelItems.count(item->getUUID()) > 0,
                                          get_is_item_worn(item->getUUID()), false);
                        row.kind = "i";
                        row.id = item->getUUID().asString();
                        row.outfit = outfit.id.asString();
                        row.indent = indent;
                        row.inner = plus::rmlui::escapeRml(item->getName());
                        rows.push_back(std::move(row));
                    }
                }
                if (count == 0)
                {
                    // "loading" only while a request is out (View::Loading); an outfit whose request has not gone out yet
                    // (queued) shows nothing but its header
                    const char* text = nullptr;
                    switch (mModel.view(outfit.id))
                    {
                    case View::Loading:
                        text = "LoadingData";
                        break;
                    case View::Empty:
                        text = "EmptyOutfitText";
                        break;
                    case View::Failed:
                        text = "PlusOutfitContentsFailed";
                        break;
                    default:
                        break;
                    }
                    if (text)
                    {
                        TreeRow row;
                        row.cls = "ps-list-empty";
                        row.indent = indent;
                        row.inner = plus::rmlui::escapeRml(LLTrans::getString(text));
                        rows.push_back(std::move(row));
                    }
                }
            }

            // The Worn page: what the current outfit holds
            void refreshWorn()
            {
                if (!mWornDirty)
                {
                    return;
                }
                mWornDirty = false;
                LLInventoryModel::cat_array_t cats;
                LLInventoryModel::item_array_t items;
                LLFindOutfitItems collector;
                gInventory.collectDescendentsIf(LLAppearanceMgr::instance().getCOF(), cats, items,
                                                LLInventoryModel::EXCLUDE_TRASH, collector);
                std::vector<plus::rmlui::RmlList::Row> rows;
                rows.reserve(items.size());
                for (const LLPointer<LLViewerInventoryItem>& item : items)
                {
                    plus::rmlui::RmlList::Row row;
                    row.key = item->getLinkedUUID().asString();
                    row.text = item->getName();
                    rows.push_back(std::move(row));
                }
                mWorn.setRows(std::move(rows));
            }

            // Buttons enabled from the selection and what is worn (the XUI list's rules)
            void updateButtons()
            {
                LLRmlView* view = host();
                Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                if (!document)
                {
                    return;
                }
                mButtonsDirty = false;
                auto set = [document](const char* id, bool enabled)
                {
                    plus::rmlui::setElementDisabled(document->GetElementById(id), !enabled);
                };
                const bool items = !mSelItems.empty();
                bool items_wearable = items;
                bool items_worn = false;
                for (const LLUUID& id : mSelItems)
                {
                    items_wearable = items_wearable && get_can_item_be_worn(id);
                    items_worn = items_worn || get_is_item_worn(id);
                }
                set("act_wear", items ? items_wearable : canWearOutfit(mSelOutfit));
                set("act_add", !items && canAddOutfit(mSelOutfit));
                set("act_takeoff", items ? items_worn : canTakeOffOutfit(mSelOutfit));
                set("act_edit", isWornOutfit(mSelOutfit));
                set("act_menu", mSelOutfit.notNull());
                set("worn_takeoff", mWorn.selectedCount() > 0);
                set("worn_save", !LLAppearanceMgr::getInstance()->isOutfitLocked() &&
                                     LLAppearanceMgr::getInstance()->isOutfitDirty());
            }

            OutfitListModel mModel;
            std::vector<TreeRow> mTreeRows;             // what is in the tree element now (a change patches only the rows that differ)
            bool mTreeBuilt = false;
            plus::rmlui::SearchBox mSearch;
            plus::rmlui::RmlList mWorn;
            plus::rmlui::ContextMenu mMenu;
            Page mPage = Page::Mine;
            LLUUID mSelOutfit;
            std::set<LLUUID> mSelItems;                 // selected items (all in mSelOutfit)
            LLUUID mBase;                               // the worn outfit (the base outfit)
            S32 mCofVersion = -2;
            unsigned mShownVersion = 0;
            float mPendingScroll = -1.f;
            bool mFolders = true;
            bool mFavFirst = false;
            bool mWhole = true;
            bool mOptionsApplied = false;
            bool mTreeDirty = true;
            bool mButtonsDirty = true;
            bool mPageApplied = false;
            bool mWornDirty = true;
        };

        // The window is the RmlUi one; it is not made in safe mode (RmlUi is not started there) nor with PlusRmlUiWindows
        // off (the choice is made once, here: it takes effect at the next start). The XUI list stays in the "appearance" window.
        bool sAvailable = false;

        void init()
        {
            // The menu item is shown only when the window exists (with RmlUi off it would do nothing)
            LLUICtrl::EnableCallbackRegistry::defaultRegistrar().add("Plus.Outfits.Available",
                                                                     [](LLUICtrl*, const LLSD&) { return sAvailable; });
            if (plus::safemode::active() || !gSavedSettings.getBOOL("PlusRmlUiWindows"))
            {
                return;
            }
            LLFloaterReg::add(FLOATER_NAME, "floater_plus_outfits_rml.xml",
                              (LLFloaterBuildFunc)&LLFloaterReg::build<OutfitsRmlFloater>);
            sAvailable = true;
        }

        plus::FeatureRegistration sRegistration({ "outfits", &init, {} });
    }
}
