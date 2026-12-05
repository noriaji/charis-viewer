/**
 * @file lloutfitslist.cpp
 * @brief List of agent's outfits for My Appearance side panel.
 *
 * $LicenseInfo:firstyear=2010&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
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
 *
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "lloutfitslist.h"

// llcommon
#include "llcommonutils.h"

#include "llaccordionctrl.h"
#include "llaccordionctrltab.h"
#include "llagentwearables.h"
#include "llaisapi.h"
#include "llappearancemgr.h"
#include "llappviewer.h"
#include "llfloaterreg.h"
#include "llfloatersidepanelcontainer.h"
#include "llinspecttexture.h"
#include "llinventorymodelbackgroundfetch.h"
#include "llinventoryfunctions.h"
#include "llinventorymodel.h"
#include "llmenubutton.h"
#include "llnotificationsutil.h"
#include "lloutfitobserver.h"
#include "lltoggleablemenu.h"
#include "lltransutil.h"
#include "llviewercontrol.h"
#include "llstartup.h" // <plus> outfit-hierarchy </plus>
#include "llcallbacklist.h" // <plus> outfit-hierarchy </plus>
#include "plus/plus.h" // <plus> outfit-hierarchy </plus>
#include "plus/outfits/outfitactions.h" // <plus> outfit-lazy </plus>
#include "plus/outfits/outfitcontents.h" // <plus> outfit-lazy </plus>
#include "plus/outfits/outfitfolders.h" // <plus> outfit-hierarchy, outfit-lazy </plus>
#include "plus/outfits/outfitlistlogic.h" // <plus> outfit-hierarchy </plus>
#include "plus/invthumbtip/invthumbtip.h" // <plus> invthumbtip </plus>
#include "llviewermenu.h"
#include "llvoavatar.h"
#include "llvoavatarself.h"
#include "llwearableitemslist.h"

static bool is_tab_header_clicked(LLOutfitAccordionCtrlTab* tab, S32 y);
static bool show_folders_setting(); // <plus> outfit-hierarchy </plus>

static const LLOutfitTabNameComparator OUTFIT_TAB_NAME_COMPARATOR;
static const LLOutfitTabFavComparator OUTFIT_TAB_FAV_COMPARATOR;

// <plus> outfit-hierarchy: the order follows the folders
// Orders tabs by folder path (a folder row is followed by its contents) when the
// hierarchical view is on, by title otherwise. With fav_first, favorite outfits
// come first among the rows of the same folder.
// Every level of the path has the key (rank, name, id); the key of a level depends only on
// the row that level stands for, so the order is a strict weak ordering.
static bool compare_outfit_tabs(const LLAccordionCtrlTab* tab1, const LLAccordionCtrlTab* tab2, bool fav_first)
{
    const LLOutfitAccordionCtrlTab* taba = static_cast<const LLOutfitAccordionCtrlTab*>(tab1);
    const LLOutfitAccordionCtrlTab* tabb = static_cast<const LLOutfitAccordionCtrlTab*>(tab2);

    // The order itself is plus::outfits::rowLess (the RmlUi window orders its rows with it too)
    const std::string title_a = taba->getTitle();
    const std::string title_b = tabb->getTitle();
    const LLUUID id_a = taba->getFolderID();
    const LLUUID id_b = tabb->getFolderID();
    plus::outfits::RowView<LLUUID> a{ &taba->getSortPath(), &taba->getSortIds(), &title_a, &id_a,
                                      taba->getFavorite(), taba->isFolderRow() };
    plus::outfits::RowView<LLUUID> b{ &tabb->getSortPath(), &tabb->getSortIds(), &title_b, &id_b,
                                      tabb->getFavorite(), tabb->isFolderRow() };
    return plus::outfits::rowLess(a, b, fav_first, [](const std::string& x, const std::string& y)
    {
        return LLStringUtil::compareDict(x, y);
    });
}
// </plus>

/*virtual*/
bool LLOutfitTabNameComparator::compare(const LLAccordionCtrlTab* tab1, const LLAccordionCtrlTab* tab2) const
{
    return compare_outfit_tabs(tab1, tab2, false); // <plus> outfit-hierarchy </plus>
}

bool LLOutfitTabFavComparator::compare(const LLAccordionCtrlTab* tab1, const LLAccordionCtrlTab* tab2) const
{
    return compare_outfit_tabs(tab1, tab2, true); // <plus> outfit-hierarchy </plus>
}

struct outfit_accordion_tab_params : public LLInitParam::Block<outfit_accordion_tab_params, LLOutfitAccordionCtrlTab::Params>
{
    Mandatory<LLWearableItemsList::Params> wearable_list;

    outfit_accordion_tab_params()
    :   wearable_list("wearable_items_list")
    {}
};

const outfit_accordion_tab_params& get_accordion_tab_params()
{
    static outfit_accordion_tab_params tab_params;
    static bool initialized = false;
    if (!initialized)
    {
        initialized = true;

        LLOutfitAccordionCtrlTab::sFavoriteIcon = LLUI::getUIImage("Inv_Favorite_Star_Full");
        LLOutfitAccordionCtrlTab::sFgColor = LLUIColorTable::instance().getColor("MenuItemEnabledColor", LLColor4U(255, 255, 255));

        LLXMLNodePtr xmlNode;
        if (LLUICtrlFactory::getLayeredXMLNode("outfit_accordion_tab.xml", xmlNode))
        {
            LLXUIParser parser;
            parser.readXUI(xmlNode, tab_params, "outfit_accordion_tab.xml");
        }
        else
        {
            LL_WARNS() << "Failed to read xml of Outfit's Accordion Tab from outfit_accordion_tab.xml" << LL_ENDL;
        }
    }

    return tab_params;
}


static LLPanelInjector<LLOutfitsList> t_outfits_list("outfits_list");

LLOutfitsList::LLOutfitsList()
    :   LLOutfitListBase()
    ,   mAccordion(NULL)
    ,   mListCommands(NULL)
    ,   mItemSelected(false)
    ,   mSortMenu(nullptr)
{
    // <plus> outfit-lazy
    mFolders = std::make_unique<plus::outfits::OpenFolders>();
    plus::outfits::ContentLoader::Owner owner;
    owner.rebuild = [this](const LLUUID& id, const LLInventoryModel::item_array_t& items) { rebuildOutfit(id, items); };
    owner.release = [this](const LLUUID& id) { releaseOutfit(id); };
    owner.fetched = [this](const LLUUID& id) { fetchedOutfit(id); };
    mLoader = std::make_unique<plus::outfits::ContentLoader>(std::move(owner));
    // </plus>
    // <plus> outfit-hierarchy
    LLControlVariable* show_folders_ctrl = gSavedSettings.getControl("OutfitListShowFolders");
    if (show_folders_ctrl)
    {
        mShowFoldersConnection = show_folders_ctrl->getSignal()->connect(boost::bind(&LLOutfitsList::onShowFoldersChanged, this));
    }
    // </plus>

    LLControlVariable* ctrl = gSavedSettings.getControl("InventoryFavoritesColorText");
    if (ctrl)
    {
        mSavedSettingInvFavColor = ctrl->getSignal()->connect(boost::bind(&LLOutfitsList::handleInvFavColorChange, this));
    }
}

LLOutfitsList::~LLOutfitsList()
{
    delete mSortMenu;
    mSavedSettingInvFavColor.disconnect();
    mShowFoldersConnection.disconnect(); // <plus> outfit-hierarchy </plus>
    flushOpenFolders(); // <plus> outfit-hierarchy </plus>
    mLoader.reset(); // <plus> outfit-lazy: before the tabs it points at go </plus>
    mGearMenuConnection.disconnect();
}

// <plus> outfit-lazy
// Once a frame: the loader builds again the outfits the inventory changed and sends the requests that wait
void LLOutfitsList::draw()
{
    if (mLoader)
    {
        mLoader->pump();
    }
    // a typed filter is applied when the typing has stopped; the matches of the outfits that changed are worked out once a frame
    if (mFilterDebounce.due(LLTimer::getTotalSeconds()))
    {
        applyFilterNow();
    }
    if (!mFilterDebounce.pending())
    {
        updateMatches();
    }
    LLOutfitListBase::draw();
}

// The tab is opened or closed (by the user, "expand/collapse all" or restoring the tab's state after a filter)
void LLOutfitsList::onOutfitToggled(const LLUUID& cat_id, bool open)
{
    mLoader->setOpen(cat_id, open, mExpandingAll ? plus::outfits::OpenBy::Batch : plus::outfits::OpenBy::User);
}

// The outfit's items from the inventory's data (every time something changed in an open or searched outfit)
void LLOutfitsList::rebuildOutfit(const LLUUID& cat_id, const LLInventoryModel::item_array_t& items)
{
    outfits_map_t::iterator it = mOutfitsMap.find(cat_id);
    if (it == mOutfitsMap.end() || !it->second)
    {
        return;
    }
    LLOutfitAccordionCtrlTab* tab = it->second;
    LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(tab->getAccordionView());
    if (!list)
    {
        return;
    }
    if (mLoader->searching())
    {
        noteSearchKeys(cat_id, tab, items);     // the match is decided from the data alone
    }
    // widgets only for an outfit that is open or that the search shows
    if (!mLoader->isOpen(cat_id) && mShown.count(cat_id) == 0)
    {
        if (list->size() > 0)
        {
            releaseOutfit(cat_id);
        }
        return;
    }
    // "Loading" is shown only while a request is out; "empty" only when everything is there and nothing is in it; an
    // outfit whose request has not gone out yet (queued) shows nothing
    const char* text = "";
    switch (mLoader->contentView(cat_id))
    {
    case plus::outfits::View::Loading:
        text = "LoadingData";
        break;
    case plus::outfits::View::Empty:
        text = "EmptyOutfitText";
        break;
    case plus::outfits::View::Failed:
        text = "PlusOutfitContentsFailed";
        break;
    default:
        break;
    }
    list->setNoItemsCommentText(*text ? LLTrans::getString(text) : std::string());
    list->setForceRefresh(true); // a closed tab's list is not in the visible chain (the search shows those)
    list->refreshList(items);
}

// The folded names of the outfit and of what is inside it: the match is decided from these
void LLOutfitsList::noteSearchKeys(const LLUUID& cat_id, const LLOutfitAccordionCtrlTab* tab,
                                   const LLInventoryModel::item_array_t& items)
{
    plus::outfits::SearchKeys keys;
    keys.name = tab->getTitle();
    LLStringUtil::toUpper(keys.name);
    keys.items.reserve(items.size());
    for (const LLPointer<LLViewerInventoryItem>& item : items)
    {
        if (item.notNull())
        {
            keys.items.push_back(item->getName());
            LLStringUtil::toUpper(keys.items.back());
        }
    }
    mSearchKeys[cat_id] = std::move(keys);
    mMatchDirty.insert(cat_id);
}

// The tab of an outfit that matches is shown (the name highlighted), the others are hidden
void LLOutfitsList::applyShownToTab(const LLUUID& cat_id, LLOutfitAccordionCtrlTab* tab, bool shown, bool tell_selection)
{
    if (!tab)
    {
        return;
    }
    if (shown)
    {
        std::string name = tab->getTitle();
        LLStringUtil::toUpper(name);
        if (name.find(mFilterKey) != std::string::npos)
        {
            tab->setTitle(tab->getTitle(), mFilterKey);
        }
        else
        {
            tab->setTitle(tab->getTitle());
        }
        tab->setVisible(true);
        if (tell_selection)
        {
            restoreOutfitSelection(tab, cat_id);
        }
    }
    else
    {
        tab->setVisible(false);
        tab->setTitle(tab->getTitle());
        deselectOutfit(cat_id);
    }
}

// The matches of the outfits that changed, again; the first kMaxSearchResults matches are shown (their widgets built),
// the others are counted. Nothing is done when the set of matches stays what it was.
void LLOutfitsList::updateMatches(bool applied)
{
    if (mMatchDirty.empty())
    {
        return;
    }
    if (mFilterKey.empty())
    {
        mMatchDirty.clear();
        return;
    }
    const double started = LLTimer::getTotalSeconds();
    bool changed = false;
    for (const LLUUID& id : mMatchDirty)
    {
        outfits_map_t::const_iterator tab_it = mOutfitsMap.find(id);
        if (tab_it == mOutfitsMap.end() || !tab_it->second)
        {
            changed |= mMatched.erase(id) > 0;
            continue;
        }
        bool matches = false;
        std::map<LLUUID, plus::outfits::SearchKeys>::const_iterator keys = mSearchKeys.find(id);
        if (keys != mSearchKeys.end())
        {
            matches = keys->second.matches(mFilterKey);
        }
        else    // not built yet: the name alone
        {
            std::string name = tab_it->second->getTitle();
            LLStringUtil::toUpper(name);
            matches = name.find(mFilterKey) != std::string::npos;
        }
        changed |= matches ? mMatched.insert(id).second : mMatched.erase(id) > 0;
    }
    mMatchDirty.clear();
    if (!changed && !applied)
    {
        return;
    }

    std::vector<std::pair<std::string, LLUUID>> matched;
    matched.reserve(mMatched.size());
    for (const LLUUID& id : mMatched)
    {
        std::map<LLUUID, plus::outfits::SearchKeys>::const_iterator keys = mSearchKeys.find(id);
        if (keys != mSearchKeys.end())
        {
            matched.emplace_back(keys->second.name, id);
        }
        else    // no keys yet: the title, folded the same way (the RmlUi window orders by its entry key)
        {
            outfits_map_t::const_iterator tab_it = mOutfitsMap.find(id);
            std::string name = tab_it != mOutfitsMap.end() && tab_it->second ? tab_it->second->getTitle() : std::string();
            LLStringUtil::toUpper(name);
            matched.emplace_back(std::move(name), id);
        }
    }
    plus::outfits::SearchResult<LLUUID> result = plus::outfits::pickShown(std::move(matched), plus::outfits::kMaxSearchResults);
    const std::set<LLUUID> new_shown(result.shown.begin(), result.shown.end());
    const plus::outfits::ShownDiff<LLUUID> diff = plus::outfits::diffShown(mShown, new_shown);
    const std::vector<LLUUID>& to_hide = diff.hide;
    const std::vector<LLUUID>& to_show = diff.show;
    mShown = new_shown;
    mSearchMore = result.more;
    // an outfit shown by the last filter and by this one keeps its widgets (only its highlight is set again; an update
    // by arrivals does not change the text, so it leaves the tabs that stay as they are)
    const plus::outfits::UpdateWork work = plus::outfits::updateWork(applied);
    if (work.rehighlightKept)
    {
        for (const LLUUID& id : diff.keep)
        {
            outfits_map_t::const_iterator tab_it = mOutfitsMap.find(id);
            if (tab_it != mOutfitsMap.end() && tab_it->second)
            {
                applyShownToTab(id, tab_it->second, true);
            }
        }
    }
    // (changing the tab of an outfit builds or drops its widgets: the shown set must already be the new one)
    for (int pass = 0; pass < 2; ++pass)
    {
        const bool show = (pass == 1);
        for (const LLUUID& id : (show ? to_show : to_hide))
        {
            outfits_map_t::const_iterator tab_it = mOutfitsMap.find(id);
            if (tab_it == mOutfitsMap.end() || !tab_it->second)
            {
                continue;
            }
            applyShownToTab(id, tab_it->second, show);
            mLoader->rebuildNow(id);
        }
    }
    if (work.arrange)       // (applyFilterNow does it once after an apply)
    {
        applyFolderVisibility();
        mAccordion->arrange();
    }
    // "and N more": once while the filter text stays (also when the arrivals take the count past the limit)
    if (plus::outfits::tellSearchMore(mSearchMoreTold, mSearchMore))
    {
        mSearchMoreTold = true;
        LLStringUtil::format_map_t more;
        more["[COUNT]"] = std::to_string(mSearchMore);
        LLSD args;
        args["MESSAGE"] = LLTrans::getString("PlusOutfitsSearchMore", more);
        LLNotificationsUtil::add("SystemMessageTip", args);
    }
    // One line each time the filter is applied; the updates that arrivals make are only counted (and told every 20th)
    ++mSearchUpdates;
    if (applied || mSearchUpdates % 20 == 0)
    {
        LL_INFOS("PlusOutfits") << "outfit search (" << mAppliedFilter.size() << " chars): " << mMatched.size()
                                << " matches (" << mShown.size() << " shown, " << mSearchMore << " more), "
                                << to_show.size() << " built, " << mOutfitsMap.size() << " outfits, "
                                << mLoader->requestCount() << " requests so far, " << mSearchUpdates
                                << " updates, " << (LLTimer::getTotalSeconds() - started) * 1000.0 << " ms"
                                << (applied ? " (applied)" : " (arrivals)") << LL_ENDL;
    }
}

// An outfit's data became all there (open or not; typically a closed outfit asked by a selection): its buttons and menu
// can be worked out now
void LLOutfitsList::fetchedOutfit(const LLUUID& cat_id)
{
    outfits_map_t::iterator it = mOutfitsMap.find(cat_id);
    if (it != mOutfitsMap.end() && it->second)
    {
        restoreOutfitSelection(it->second, cat_id);     // tells the selection again when this is the selected tab
    }
}

// Nothing wants the outfit's contents any more (the tab was closed, the filter ended, the outfit is gone)
void LLOutfitsList::releaseOutfit(const LLUUID& cat_id)
{
    outfits_map_t::iterator it = mOutfitsMap.find(cat_id);
    if (it == mOutfitsMap.end() || !it->second)
    {
        return;
    }
    LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(it->second->getAccordionView());
    if (list)
    {
        list->setNoItemsCommentText(std::string());
        list->setForceRefresh(true);
        list->refreshList(LLInventoryModel::item_array_t());
    }
}
// </plus>

bool LLOutfitsList::postBuild()
{
    mAccordion = getChild<LLAccordionCtrl>("outfits_accordion");
    mAccordion->setComparator(&OUTFIT_TAB_NAME_COMPARATOR);

    initComparator();

    return LLOutfitListBase::postBuild();
}

void LLOutfitsList::initComparator()
{
    S32 mode = gSavedSettings.getS32("OutfitListSortOrder");
    if (mode == 0)
    {
        mAccordion->setComparator(&OUTFIT_TAB_NAME_COMPARATOR);
    }
    else
    {
        mAccordion->setComparator(&OUTFIT_TAB_FAV_COMPARATOR);
    }
    sortOutfits();
}

//virtual
void LLOutfitsList::onOpen(const LLSD& info)
{
    if (!mIsInitialized)
    {
        restoreOpenFolders(); // <plus> outfit-hierarchy </plus>
        // Start observing changes in Current Outfit category.
        LLOutfitObserver::instance().addCOFChangedCallback(boost::bind(&LLOutfitsList::onCOFChanged, this));
    }

    LLOutfitListBase::onOpen(info);

    LLAccordionCtrlTab* selected_tab = mAccordion->getSelectedTab();
    if (!selected_tab || !selected_tab->getVisible()) return; // <plus> outfit-hierarchy: not a tab hidden in a closed folder </plus>

    // Pass focus to the selected outfit tab.
    selected_tab->showAndFocusHeader();
}


void LLOutfitsList::updateAddedCategory(LLUUID cat_id)
{
    LL_PROFILE_ZONE_SCOPED;
    LLViewerInventoryCategory *cat = gInventory.getCategory(cat_id);
    if (!cat) return;

    if (!isOutfitFolder(cat))
    {
        // <plus> outfit-hierarchy
        if (useFolderRows() && updateAddedFolder(cat_id, cat))
        {
            return;
        }
        // </plus>

        // Assume a subfolder that contains or will contain outfits, track it
        observeSubfolder(cat_id); // <plus> outfit-hierarchy (was an inline lambda) </plus>
        return;
    }

    std::string name = cat->getName();

    outfit_accordion_tab_params tab_params(get_accordion_tab_params());
    tab_params.cat_id = cat_id;
    LLOutfitAccordionCtrlTab *tab = LLUICtrlFactory::create<LLOutfitAccordionCtrlTab>(tab_params);
    if (!tab) return;
    LLWearableItemsList* wearable_list = LLUICtrlFactory::create<LLWearableItemsList>(tab_params.wearable_list);
    wearable_list->setShape(tab->getLocalRect());
    tab->addChild(wearable_list);

    tab->setName(name);
    tab->setTitle(name);
    tab->setFavorite(cat->getIsFavorite());

    // *TODO: LLUICtrlFactory::defaultBuilder does not use "display_children" from xml. Should be investigated.
    tab->setDisplayChildren(false);
    mAccordion->addCollapsibleCtrl(tab);

    // <plus> outfit-lazy: no observer and no request for each outfit: the contents are built when the tab is opened
    LLWearableItemsList* list = tab->getChild<LLWearableItemsList>("wearable_items_list");
    mLoader->track(cat_id);
    // </plus>

    // Map the new tab with outfit category UUID.
    mOutfitsMap.insert(LLOutfitsList::outfits_map_value_t(cat_id, tab));

    // <plus> outfit-hierarchy
    if (useFolderRows())
    {
        updateRowHierarchy(tab, cat_id);
        if (getFilterSubString().empty())
        {
            tab->setVisible(isRowShown(cat_id)); // hidden from the start inside a closed folder
        }
    }
    // </plus>
    // <plus> outfit-lazy: while a filter is applied a new tab shows only when it matches (decided from its data)
    if (!mFilterKey.empty())
    {
        tab->setVisible(false);
    }
    // </plus>

    tab->setRightMouseDownCallback(boost::bind(&LLOutfitListBase::outfitRightClickCallBack, this,
        _1, _2, _3, cat_id));

    // Setting tab focus callback to monitor currently selected outfit.
    tab->setFocusReceivedCallback(boost::bind(&LLOutfitListBase::ChangeOutfitSelection, this, list, cat_id));

    // Setting callback to reset items selection inside outfit on accordion collapsing and expanding (EXT-7875)
    tab->setDropDownStateChangedCallback(boost::bind(&LLOutfitsList::resetItemSelection, this, list, cat_id));

    // <plus> outfit-lazy: opening builds the contents (and asks for them if they are not there), closing drops them
    tab->setDropDownStateChangedCallback([this, cat_id](LLUICtrl*, const LLSD& open)
    {
        onOutfitToggled(cat_id, open.asBoolean());
    });
    // </plus>

    // Depending on settings, force showing list items that don't match current filter(EXT-7158)
    static LLCachedControl<bool> list_filter(gSavedSettings, "OutfitListFilterFullList");
    list->setForceShowingUnmatchedItems(list_filter(), false);

    // Setting list commit callback to monitor currently selected wearable item.
    list->setCommitCallback(boost::bind(&LLOutfitsList::onListSelectionChange, this, _1));

    // Setting list refresh callback to apply filter on list change.
    list->setRefreshCompleteCallback([this, tab](LLUICtrl* ctrl, const LLSD& sd)
    {
        onRefreshComplete(ctrl, tab);
    });

    list->setRightMouseDownCallback(boost::bind(&LLOutfitsList::onWearableItemsListRightClick, this, _1, _2, _3));

    // <plus> outfit-lazy: the fetch of the new outfit's contents (two routes, one of them by a pointer to the list) is
    // gone: ContentLoader asks once, when the tab is opened or the filter looks into it
    // </plus>

    // If filter is currently applied we store the initial tab state.
    if (!getFilterSubString().empty())
    {
        tab->notifyChildren(LLSD().with("action", "store_state"));

        // Setting mForceRefresh flag will make the list refresh its contents
        // even if it is not currently visible. This is required to apply the
        // filter to the newly added list.
        list->setForceRefresh(true);

        list->setFilterSubString(getFilterSubString(), false);
    }
}

void LLOutfitsList::updateRemovedCategory(LLUUID cat_id)
{
    // <plus> outfit-hierarchy
    outfits_map_t::iterator folder_iter = mFolderTabs.find(cat_id);
    if (folder_iter != mFolderTabs.end())
    {
        LLOutfitAccordionCtrlTab* row = folder_iter->second;
        mCategoriesObserver->removeCategory(cat_id);
        mFolderTabs.erase(folder_iter);
        mFolders->forget(cat_id); // outfit-lazy: was mOpenFolders / mTempOpened (inside this outfit-hierarchy block)
        if (row)
        {
            mAccordion->removeCollapsibleCtrl(row);
            row->die();
        }
        return;
    }
    // </plus>

    outfits_map_t::iterator outfits_iter = mOutfitsMap.find(cat_id);
    if (outfits_iter != mOutfitsMap.end())
    {
        const LLUUID& outfit_id = outfits_iter->first;
        LLOutfitAccordionCtrlTab* tab = outfits_iter->second;

        // An outfit is removed from the list. Do the following:
        // 1. Remove outfit category from observer to stop monitoring its changes.
        mLoader->forget(outfit_id); // <plus> outfit-lazy: the loader's stop monitoring (was mCategoriesObserver->removeCategory), it drops the contents too </plus>
        // <plus> outfit-lazy: the search's data of the outfit
        mSearchKeys.erase(outfit_id);
        mMatchDirty.erase(outfit_id);
        mMatched.erase(outfit_id);
        mShown.erase(outfit_id);
        // </plus>

        // 2. Remove the outfit from selection.
        deselectOutfit(outfit_id);

        // 3. Remove category UUID to accordion tab mapping.
        mOutfitsMap.erase(outfits_iter);

        // 4. Remove outfit tab from accordion.
        mAccordion->removeCollapsibleCtrl(tab);

        // kill removed tab
        if (tab != NULL)
        {
            tab->die();
        }
    }
}

//virtual
void LLOutfitsList::onHighlightBaseOutfit(LLUUID base_id, LLUUID prev_id)
{
    if (mOutfitsMap[prev_id])
    {
        mOutfitsMap[prev_id]->setOutfitSelected(false);
    }
    if (mOutfitsMap[base_id])
    {
        mOutfitsMap[base_id]->setOutfitSelected(true);
    }
}

void LLOutfitsList::onListSelectionChange(LLUICtrl* ctrl)
{
    LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(ctrl);
    if (!list) return;

    LLViewerInventoryItem *item = gInventory.getItem(list->getSelectedUUID());
    if (!item) return;

    ChangeOutfitSelection(list, item->getParentUUID());
}

void LLOutfitListBase::performAction(std::string action)
{
    if (mSelectedOutfitUUID.isNull()) return;

    LLViewerInventoryCategory* cat = gInventory.getCategory(mSelectedOutfitUUID);
    if (!cat) return;

    if ("replaceoutfit" == action)
    {
        LLAppearanceMgr::instance().wearInventoryCategory( cat, false, false );
    }
    else if ("addtooutfit" == action)
    {
        LLAppearanceMgr::instance().wearInventoryCategory( cat, false, true );
    }
    else if ("rename_outfit" == action)
    {
        LLAppearanceMgr::instance().renameOutfit(mSelectedOutfitUUID);
    }
}

void LLOutfitsList::onSetSelectedOutfitByUUID(const LLUUID& outfit_uuid)
{
    openAncestorFolders(outfit_uuid); // <plus> outfit-hierarchy </plus>
    for (outfits_map_t::iterator iter = mOutfitsMap.begin();
            iter != mOutfitsMap.end();
            ++iter)
    {
        if (outfit_uuid == iter->first)
        {
            LLOutfitAccordionCtrlTab* tab = iter->second;
            if (!tab) continue;

            LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(tab->getAccordionView());
            if (!list) continue;

            tab->setFocus(true);
            ChangeOutfitSelection(list, outfit_uuid);

            tab->changeOpenClose(false);
        }
    }
}

void LLOutfitListBase::onAction(const LLSD& userdata)
{
    performAction(userdata.asString());
}

// virtual
bool LLOutfitListBase::isActionEnabled(const LLSD& userdata)
{
    if (mSelectedOutfitUUID.isNull()) return false;

    const std::string command_name = userdata.asString();
    if (command_name == "delete")
    {
        return !hasItemSelected() && LLAppearanceMgr::instance().getCanRemoveOutfit(mSelectedOutfitUUID);
    }
    if (command_name == "rename")
    {
        return get_is_category_renameable(&gInventory, mSelectedOutfitUUID);
    }
    if (command_name == "save_outfit")
    {
        bool outfit_locked = LLAppearanceMgr::getInstance()->isOutfitLocked();
        bool outfit_dirty = LLAppearanceMgr::getInstance()->isOutfitDirty();
        // allow save only if outfit isn't locked and is dirty
        return !outfit_locked && outfit_dirty;
    }
    if (command_name == "wear")
    {
        if (gAgentWearables.isCOFChangeInProgress())
        {
            return false;
        }

        if (hasItemSelected())
        {
            return canWearSelected();
        }

        // outfit selected
        return LLAppearanceMgr::instance().getCanReplaceCOF(mSelectedOutfitUUID);
    }
    if (command_name == "take_off")
    {
        // Enable "Take Off" if any of selected items can be taken off
        // or the selected outfit contains items that can be taken off.
        return ( hasItemSelected() && canTakeOffSelected() )
                || ( !hasItemSelected() && LLAppearanceMgr::getCanRemoveFromCOF(mSelectedOutfitUUID) );
    }

    if (command_name == "wear_add")
    {
        // *TODO: do we ever get here?
        return LLAppearanceMgr::getCanAddToCOF(mSelectedOutfitUUID);
    }

    return false;
}

void LLOutfitsList::getSelectedItemsUUIDs(uuid_vec_t& selected_uuids) const
{
    // Collect selected items from all selected lists.
    for (wearables_lists_map_t::const_iterator iter = mSelectedListsMap.begin();
            iter != mSelectedListsMap.end();
            ++iter)
    {
        uuid_vec_t uuids;
        (*iter).second->getSelectedUUIDs(uuids);

        auto prev_size = selected_uuids.size();
        selected_uuids.resize(prev_size + uuids.size());
        std::copy(uuids.begin(), uuids.end(), selected_uuids.begin() + prev_size);
    }
}

void LLOutfitsList::onCollapseAllFolders()
{
    setAllFolders(false); // <plus> outfit-hierarchy </plus>
    for (outfits_map_t::iterator iter = mOutfitsMap.begin();
            iter != mOutfitsMap.end();
            ++iter)
    {
        LLOutfitAccordionCtrlTab* tab = iter->second;
        if(tab && tab->isExpanded())
        {
            tab->changeOpenClose(true);
        }
    }
}

void LLOutfitsList::onExpandAllFolders()
{
    setAllFolders(true); // <plus> outfit-hierarchy </plus>
    mExpandingAll = true; // <plus> outfit-lazy: the requests of all these outfits wait their turn in the pool </plus>
    for (outfits_map_t::iterator iter = mOutfitsMap.begin();
            iter != mOutfitsMap.end();
            ++iter)
    {
        LLOutfitAccordionCtrlTab* tab = iter->second;
        if(tab && !tab->isExpanded())
        {
            tab->changeOpenClose(false);
        }
    }
    mExpandingAll = false; // <plus> outfit-lazy </plus>
}

bool LLOutfitsList::hasItemSelected()
{
    return mItemSelected;
}

//////////////////////////////////////////////////////////////////////////
// Private methods
//////////////////////////////////////////////////////////////////////////

void LLOutfitsList::updateChangedCategoryName(LLViewerInventoryCategory *cat, std::string name)
{
    // <plus> outfit-hierarchy
    outfits_map_t::iterator folder_iter = mFolderTabs.find(cat->getUUID());
    if (folder_iter != mFolderTabs.end())
    {
        LLOutfitAccordionCtrlTab* row = folder_iter->second;
        if (row && row->getTitle() != name)
        {
            row->setName(name);
            row->setTitle(name);
        }
        return;
    }
    // </plus>

    outfits_map_t::iterator outfits_iter = mOutfitsMap.find(cat->getUUID());
    if (outfits_iter != mOutfitsMap.end())
    {
        // Update tab name with the new category name.
        LLOutfitAccordionCtrlTab* tab = outfits_iter->second;
        if (tab)
        {
            const bool renamed = tab->getTitle() != name; // <plus> outfit-lazy </plus>
            tab->setName(name);
            tab->setTitle(name);
            tab->setFavorite(cat->getIsFavorite());
            // <plus> outfit-lazy: while a filter is applied the search's name of the outfit follows its title, and the
            // highlight that setTitle() dropped is set again (the selection is told only when the name changed: this is
            // called for every change of the folder)
            if (!mFilterKey.empty())
            {
                if (renamed)
                {
                    std::map<LLUUID, plus::outfits::SearchKeys>::iterator keys = mSearchKeys.find(cat->getUUID());
                    if (keys != mSearchKeys.end())
                    {
                        keys->second.name = name;
                        LLStringUtil::toUpper(keys->second.name);
                    }
                    mMatchDirty.insert(cat->getUUID());
                }
                if (mShown.count(cat->getUUID()) > 0)
                {
                    applyShownToTab(cat->getUUID(), tab, true, renamed);
                }
            }
            // </plus>
        }
    }
}

void LLOutfitsList::resetItemSelection(LLWearableItemsList* list, const LLUUID& category_id)
{
    list->resetSelection();
    mItemSelected = false;
    signalSelectionOutfitUUID(category_id);

    // If filtering was applied while tab was collapsed, item visibility is updated but the parent tab height might not be updated.
    // Force rearrange to recompute the height, when tab is expanded.
    static LLCachedControl<bool> show_all_items(gSavedSettings, "OutfitListFilterFullList", 1);
    if (!show_all_items)
    {
        outfits_map_t::const_iterator tab_iter = mOutfitsMap.find(category_id);
        if (tab_iter != mOutfitsMap.end())
        {
            LLOutfitAccordionCtrlTab* tab = tab_iter->second;
            if (tab && tab->getDisplayChildren())
            {
                list->notify(LLSD().with("rearrange", true));
            }
        }
    }
}

void LLOutfitsList::onChangeOutfitSelection(LLWearableItemsList* list, const LLUUID& category_id)
{
    mLoader->fetchOnly(category_id); // <plus> outfit-lazy: "wear" and the menu look at the data of a selected outfit that is not open </plus>
    MASK mask = gKeyboard->currentMask(true);

    // Reset selection in all previously selected tabs except for the current
    // if new selection is started.
    if (list && !(mask & MASK_CONTROL))
    {
        for (wearables_lists_map_t::iterator iter = mSelectedListsMap.begin();
                iter != mSelectedListsMap.end();
                ++iter)
        {
            LLWearableItemsList* selected_list = (*iter).second;
            if (selected_list != list)
            {
                selected_list->resetSelection();
            }
        }

        // Clear current selection.
        mSelectedListsMap.clear();
    }

    mItemSelected = list && (list->getSelectedItem() != NULL);

    mSelectedListsMap.insert(wearables_lists_map_value_t(category_id, list));
}

void LLOutfitsList::deselectOutfit(const LLUUID& category_id)
{
    // Remove selected lists map entry.
    mSelectedListsMap.erase(category_id);

    LLOutfitListBase::deselectOutfit(category_id);
}

void LLOutfitsList::restoreOutfitSelection(LLOutfitAccordionCtrlTab* tab, const LLUUID& category_id)
{
    // Try restoring outfit selection after filtering.
    if (mAccordion->getSelectedTab() == tab)
    {
        signalSelectionOutfitUUID(category_id);
    }
}

void LLOutfitsList::onRefreshComplete(LLUICtrl* ctrl, LLOutfitAccordionCtrlTab* tab)
{
    // <plus> outfit-lazy: nothing to apply here any more: the match is decided from the inventory's data (updateMatches),
    // not from the rows of the list, so a list that is refreshed late cannot hide a tab that matches
    (void)ctrl;
    (void)tab;
    // </plus>
}

// virtual
void LLOutfitsList::onFilterSubStringChanged(const std::string& new_string, const std::string& old_string)
{
    (void)old_string; // <plus> outfit-lazy </plus>
    // <plus> outfit-lazy: a cleared filter is applied at once; a typed one when the typing has stopped (draw())
    if (new_string.empty())
    {
        applyFilterNow();
        return;
    }
    mFilterDebounce.touch(LLTimer::getTotalSeconds());
    // </plus>
}

// <plus> outfit-lazy: the body of the old onFilterSubStringChanged, run after the typing paused
void LLOutfitsList::applyFilterNow()
{
    mFilterDebounce.clear();
    const std::string new_string = getFilterSubString();
    const std::string old_string = mAppliedFilter;
    if (new_string == old_string)
    {
        return;
    }
    mAppliedFilter = new_string;
    mFilterKey = new_string;
    LLStringUtil::toUpper(mFilterKey);

    mAccordion->setFilterSubString(new_string);
    mMatched.clear();
    mMatchDirty.clear();
    mSearchMore = 0;
    mSearchMoreTold = false;    // a new filter text may tell "and N more" again
    if (new_string.empty())
    {
        mShown.clear();     // (otherwise the tabs shown by the last filter are kept: the new matches are compared with them)
    }
    // while a filter is applied every outfit's contents are looked into (names kept, rows only for the matches)
    mLoader->setSearch(!new_string.empty());
    if (new_string.empty())
    {
        mSearchKeys.clear();
    }

    for (outfits_map_t::value_type& outfit : mOutfitsMap)
    {
        const LLUUID& category_id = outfit.first;
        LLOutfitAccordionCtrlTab* tab = outfit.second;
        if (!tab) continue;

        LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(tab->getAccordionView());
        if (list)
        {
            list->setFilterSubString(new_string, tab->getDisplayChildren());
        }

        if (old_string.empty())
        {
            // Store accordion tab state when filter is not empty
            tab->notifyChildren(LLSD().with("action", "store_state"));
        }

        if (!new_string.empty())
        {
            if (old_string.empty())
            {
                tab->setVisible(false);     // the first filter: shown by updateMatches() when the outfit matches
                tab->setTitle(tab->getTitle());
            }
            mMatchDirty.insert(category_id);
        }
        else
        {
            tab->setVisible(true);

            // Restore tab title when filter is empty
            tab->setTitle(tab->getTitle());

            // Restore accordion state after all those accodrion tab manipulations
            tab->notifyChildren(LLSD().with("action", "restore_state"));

            // Try restoring the tab selection.
            restoreOutfitSelection(tab, category_id);
        }
    }
    updateMatches(true);

    // outfit-hierarchy: with a filter the list is flat (the filter decides what is shown);
    // without one the folders decide. The arrange below covers a change.
    applyFolderVisibility();

    mAccordion->arrange();
}
// </plus>

void LLOutfitsList::applyFilterToTab(
    const LLUUID&       category_id,
    LLOutfitAccordionCtrlTab* tab,
    const std::string&  filter_substring)
{
    // <plus> outfit-lazy: shown or hidden by the data's match (updateMatches), not by the list's rows
    (void)filter_substring;
    applyShownToTab(category_id, tab, mShown.count(category_id) > 0);
    // </plus>
}

bool LLOutfitsList::canWearSelected()
{
    if (!isAgentAvatarValid())
    {
        return false;
    }

    uuid_vec_t selected_items;
    getSelectedItemsUUIDs(selected_items);
    S32 nonreplacable_objects = 0;

    for (uuid_vec_t::const_iterator it = selected_items.begin(); it != selected_items.end(); ++it)
    {
        const LLUUID& id = *it;

        // Check whether the item is worn.
        if (!get_can_item_be_worn(id))
        {
            return false;
        }

        const LLViewerInventoryItem* item = gInventory.getItem(id);
        if (!item)
        {
            return false;
        }

        if (item->getType() == LLAssetType::AT_OBJECT)
        {
            nonreplacable_objects++;
        }
    }

    // All selected items can be worn. But do we have enough space for them?
    return nonreplacable_objects == 0 || gAgentAvatarp->canAttachMoreObjects(nonreplacable_objects);
}

void LLOutfitsList::wearSelectedItems()
{
    uuid_vec_t selected_uuids;
    getSelectedItemsUUIDs(selected_uuids);

    if(selected_uuids.empty())
    {
        return;
    }

    wear_multiple(selected_uuids, false);
}

void LLOutfitsList::onWearableItemsListRightClick(LLUICtrl* ctrl, S32 x, S32 y)
{
    LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(ctrl);
    if (!list) return;

    uuid_vec_t selected_uuids;

    getSelectedItemsUUIDs(selected_uuids);

    LLWearableItemsList::ContextMenu::instance().show(list, selected_uuids, x, y);
}

void LLOutfitsList::onCOFChanged()
{
    LLInventoryModel::cat_array_t cat_array;
    LLInventoryModel::item_array_t item_array;

    // Collect current COF items
    gInventory.collectDescendents(
        LLAppearanceMgr::instance().getCOF(),
        cat_array,
        item_array,
        LLInventoryModel::EXCLUDE_TRASH);

    uuid_vec_t vnew;
    uuid_vec_t vadded;
    uuid_vec_t vremoved;

    // From gInventory we get the UUIDs of links that are currently in COF.
    // These links UUIDs are not the same UUIDs that we have in each wearable items list.
    // So we collect base items' UUIDs to find them or links that point to them in wearable
    // items lists and update their worn state there.
    LLInventoryModel::item_array_t::const_iterator array_iter = item_array.begin(), array_end = item_array.end();
    while (array_iter < array_end)
    {
        vnew.push_back((*(array_iter++))->getLinkedUUID());
    }

    // We need to update only items that were added or removed from COF.
    LLCommonUtils::computeDifference(vnew, mCOFLinkedItems, vadded, vremoved);

    // Store the ids of items currently linked from COF.
    mCOFLinkedItems = vnew;

    // Append removed ids to added ids because we should update all of them.
    vadded.reserve(vadded.size() + vremoved.size());
    vadded.insert(vadded.end(), vremoved.begin(), vremoved.end());
    vremoved.clear();

    outfits_map_t::iterator map_iter = mOutfitsMap.begin(), map_end = mOutfitsMap.end();
    while (map_iter != map_end)
    {
        LLOutfitAccordionCtrlTab* tab = (map_iter++)->second;
        if (!tab) continue;

        LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(tab->getAccordionView());
        if (!list) continue;

        // Every list updates the labels of changed items  or
        // the links that point to these items.
        list->updateChangedItems(vadded);
    }
}

void LLOutfitsList::getCurrentCategories(uuid_vec_t& vcur)
{
    // Creating a vector of currently displayed sub-categories UUIDs.
    // <plus> outfit-hierarchy
    for (outfits_map_t::const_iterator iter = mFolderTabs.begin();
        iter != mFolderTabs.end();
        iter++)
    {
        vcur.push_back((*iter).first);
    }
    // </plus>
    for (outfits_map_t::const_iterator iter = mOutfitsMap.begin();
        iter != mOutfitsMap.end();
        iter++)
    {
        vcur.push_back((*iter).first);
    }
}


void LLOutfitsList::sortOutfits()
{
    // <plus> outfit-hierarchy: rows first, sort() arranges once
    convertOutfitLikeFolders();
    refreshHierarchy();
    applyFolderVisibility();
    // </plus>
    mAccordion->sort();
}

void LLOutfitsList::onOutfitRightClick(LLUICtrl* ctrl, S32 x, S32 y, const LLUUID& cat_id)
{
    LLOutfitAccordionCtrlTab* tab = dynamic_cast<LLOutfitAccordionCtrlTab*>(ctrl);
    if (mOutfitMenu && is_tab_header_clicked(tab, y) && cat_id.notNull())
    {
        // Focus tab header to trigger tab selection change.
        LLUICtrl* header = tab->findChild<LLUICtrl>("dd_header");
        if (header)
        {
            header->setFocus(true);
        }

        uuid_vec_t selected_uuids;
        selected_uuids.push_back(cat_id);
        mOutfitMenu->show(ctrl, selected_uuids, x, y);
    }
}

void LLOutfitsList::handleInvFavColorChange()
{
    for (outfits_map_t::iterator iter = mOutfitsMap.begin();
        iter != mOutfitsMap.end();
        ++iter)
    {
        if (!iter->second) continue;
        LLOutfitAccordionCtrlTab* tab = iter->second;

        // refresh font color
        tab->setFavorite(tab->getFavorite());
    }
}

void LLOutfitsList::onChangeSortOrder(const LLSD& userdata)
{
    std::string sort_data = userdata.asString();
    if (sort_data == "favorites_to_top")
    {
        // at the moment this is a toggle
        S32 val = gSavedSettings.getS32("OutfitListSortOrder");
        gSavedSettings.setS32("OutfitListSortOrder", (val ? 0 : 1));

        initComparator();
    }
    else if (sort_data == "show_entire_outfit")
    {
        bool new_val = !gSavedSettings.getBOOL("OutfitListFilterFullList");
        gSavedSettings.setBOOL("OutfitListFilterFullList", new_val);

        if (!getFilterSubString().empty())
        {
            for (outfits_map_t::value_type& outfit : mOutfitsMap)
            {
                LLOutfitAccordionCtrlTab* tab = outfit.second;
                const LLUUID& category_id = outfit.first;
                if (!tab) continue;

                LLWearableItemsList* list = dynamic_cast<LLWearableItemsList*>(tab->getAccordionView());
                if (list)
                {
                    list->setForceRefresh(true);
                    list->setForceShowingUnmatchedItems(new_val, tab->getDisplayChildren());
                }
                applyFilterToTab(category_id, tab, getFilterSubString());
            }
            mAccordion->arrange();
        }
    }
}

LLToggleableMenu* LLOutfitsList::getSortMenu()
{
    if (!mSortMenu)
    {
        mSortMenu = new LLOutfitListSortMenu(this);
    }
    return mSortMenu->getMenu();
}

void LLOutfitsList::updateMenuItemsVisibility()
{
    if (mSortMenu)
    {
        mSortMenu->updateItemsVisibility();
    }
    LLOutfitListBase::updateMenuItemsVisibility();
}

LLOutfitListGearMenuBase* LLOutfitsList::createGearMenu()
{
    return new LLOutfitListGearMenu(this);
}


bool is_tab_header_clicked(LLOutfitAccordionCtrlTab* tab, S32 y)
{
    if(!tab || !tab->getHeaderVisible()) return false;

    S32 header_bottom = tab->getLocalRect().getHeight() - tab->getHeaderHeight();
    return y >= header_bottom;
}

LLOutfitListBase::LLOutfitListBase()
    :   LLPanelAppearanceTab()
    ,   mIsInitialized(false)
    ,   mGearMenu(nullptr)
{
    mCategoriesObserver = new LLInventoryCategoriesObserver();
    mOutfitMenu = new LLOutfitContextMenu(this);
}

LLOutfitListBase::~LLOutfitListBase()
{
    delete mOutfitMenu;
    delete mGearMenu;

    if (gInventory.containsObserver(mCategoriesObserver))
    {
        gInventory.removeObserver(mCategoriesObserver);
    }
    delete mCategoriesObserver;
}

void LLOutfitListBase::onOpen(const LLSD& info)
{
    if (!mIsInitialized)
    {
        // *TODO: I'm not sure is this check necessary but it never match while developing.
        if (!gInventory.isInventoryUsable())
            return;

        const LLUUID outfits = gInventory.findCategoryUUIDForType(LLFolderType::FT_MY_OUTFITS);

        // *TODO: I'm not sure is this check necessary but it never match while developing.
        LLViewerInventoryCategory* category = gInventory.getCategory(outfits);
        if (!category)
            return;

        gInventory.addObserver(mCategoriesObserver);

        // Start observing changes in "My Outfits" category.
        mCategoriesObserver->addCategory(outfits,
            boost::bind(&LLOutfitListBase::observerCallback, this, outfits));

        //const LLUUID cof = gInventory.findCategoryUUIDForType(LLFolderType::FT_CURRENT_OUTFIT);
        // Start observing changes in Current Outfit category.
        //mCategoriesObserver->addCategory(cof, boost::bind(&LLOutfitsList::onCOFChanged, this));

        LLOutfitObserver::instance().addBOFChangedCallback(boost::bind(&LLOutfitListBase::highlightBaseOutfit, this));
        LLOutfitObserver::instance().addBOFReplacedCallback(boost::bind(&LLOutfitListBase::highlightBaseOutfit, this));

        // Fetch "My Outfits" contents and refresh the list to display
        // initially fetched items. If not all items are fetched now
        // the observer will refresh the list as soon as the new items
        // arrive.
        category->fetch();
        refreshList(outfits);

        mIsInitialized = true;
    }
}

void LLOutfitListBase::observerCallback(const LLUUID& category_id)
{
    const LLInventoryModel::changed_items_t& changed_items = gInventory.getChangedIDs();
    mChangedItems.insert(changed_items.begin(), changed_items.end());
    refreshList(category_id);
}

bool LLOutfitListBase::isOutfitFolder(LLViewerInventoryCategory* cat) const
{
    return plus::outfits::isOutfitFolder(cat); // <plus> outfit-lazy: one definition, shared with the RmlUi window </plus>
}

void LLOutfitListBase::refreshList(const LLUUID& category_id)
{
    if (LLAppViewer::instance()->quitRequested())
    {
        return;
    }
    bool wasNull = mRefreshListState.CategoryUUID.isNull();
    mRefreshListState.CategoryUUID.setNull();

    LLInventoryModel::cat_array_t cat_array;
    LLInventoryModel::item_array_t item_array;

    // Collect all sub-categories of a given category.
    LLIsType is_category(LLAssetType::AT_CATEGORY);
    gInventory.collectDescendentsIf(
        category_id,
        cat_array,
        item_array,
        LLInventoryModel::EXCLUDE_TRASH,
        is_category);

    // Memorize item names for each UUID
    std::map<LLUUID, std::string> names;
    for (const LLPointer<LLViewerInventoryCategory>& cat : cat_array)
    {
        names.emplace(std::make_pair(cat->getUUID(), cat->getName()));
    }

    // Fill added and removed items vectors.
    mRefreshListState.Added.clear();
    mRefreshListState.Removed.clear();
    computeDifference(cat_array, mRefreshListState.Added, mRefreshListState.Removed);
    // Sort added items vector by item name.
    std::sort(mRefreshListState.Added.begin(), mRefreshListState.Added.end(),
        [names](const LLUUID& a, const LLUUID& b)
        {
            return LLStringUtil::compareDict(names.at(a), names.at(b)) < 0;
        });
    // Initialize iterators for added and removed items vectors.
    mRefreshListState.AddedIterator = mRefreshListState.Added.begin();
    mRefreshListState.RemovedIterator = mRefreshListState.Removed.begin();

    LL_INFOS() << "added: " << mRefreshListState.Added.size() <<
        ", removed: " << mRefreshListState.Removed.size() <<
        ", changed: " << gInventory.getChangedIDs().size() <<
        LL_ENDL;

    mRefreshListState.CategoryUUID = category_id;
    if (wasNull)
    {
        gIdleCallbacks.addFunction(onIdle, this);
    }
}

void LLOutfitListBase::startIdleLoop(const LLUUID cat_id)
{
    if (mRefreshListState.CategoryUUID.isNull())
    {
        mRefreshListState.CategoryUUID = cat_id;
        gIdleCallbacks.addFunction(onIdle, this);
    }
}

// static
void LLOutfitListBase::onIdle(void* userdata)
{
    LLOutfitListBase* self = (LLOutfitListBase*)userdata;

    self->onIdleRefreshList();
}

void LLOutfitListBase::onIdleRefreshList()
{
    LL_PROFILE_ZONE_SCOPED;
    if (LLAppViewer::instance()->quitRequested())
    {
        mRefreshListState.CategoryUUID.setNull();
        gIdleCallbacks.deleteFunction(onIdle, this);
        return;
    }
    if (mRefreshListState.CategoryUUID.isNull())
    {
        LL_WARNS() << "Called onIdleRefreshList without id" << LL_ENDL;
        gIdleCallbacks.deleteFunction(onIdle, this);
        return;
    }

    const F64 MAX_TIME = 0.005f;
    const F64 end_time = gIdleCallbacks.getStartTime() + MAX_TIME;

    // Handle added tabs.
    while (mRefreshListState.AddedIterator < mRefreshListState.Added.end())
    {
        const LLUUID cat_id = (*mRefreshListState.AddedIterator++);
        updateAddedCategory(cat_id);

        if (LLTimer::getTotalSeconds() >= end_time)
            return;
    }
    mRefreshListState.Added.clear();
    mRefreshListState.AddedIterator = mRefreshListState.Added.end();

    // Handle removed tabs.
    while (mRefreshListState.RemovedIterator < mRefreshListState.Removed.end())
    {
        const LLUUID cat_id = (*mRefreshListState.RemovedIterator++);
        updateRemovedCategory(cat_id);

        if (LLTimer::getTotalSeconds() >= end_time)
            return;
    }
    mRefreshListState.Removed.clear();
    mRefreshListState.RemovedIterator = mRefreshListState.Removed.end();

    // Get changed items from inventory model and update outfit tabs
    // which might have been renamed.
    while (!mChangedItems.empty())
    {
        std::set<LLUUID>::const_iterator items_iter = mChangedItems.begin();
        LLViewerInventoryCategory *cat = gInventory.getCategory(*items_iter);
        mChangedItems.erase(items_iter);

        // Links aren't supposed to be allowed here, check only cats
        if (cat)
        {
            std::string name = cat->getName();
            updateChangedCategoryName(cat, name);
        }

        if (LLTimer::getTotalSeconds() >= end_time)
            return;
    }

    // Let derived classes process their own updates.
    while (updateOneOutfit())
    {
        if (LLTimer::getTotalSeconds() >= end_time)
            return;
    }

    sortOutfits();
    highlightBaseOutfit();

    gIdleCallbacks.deleteFunction(onIdle, this);
    mRefreshListState.CategoryUUID.setNull();

    LL_INFOS() << "done" << LL_ENDL;
}

void LLOutfitListBase::computeDifference(
    const LLInventoryModel::cat_array_t& vcats,
    uuid_vec_t& vadded,
    uuid_vec_t& vremoved)
{
    uuid_vec_t vnew;
    // Creating a vector of newly collected sub-categories UUIDs.
    for (LLInventoryModel::cat_array_t::const_iterator iter = vcats.begin();
        iter != vcats.end();
        iter++)
    {
        vnew.push_back((*iter)->getUUID());
    }

    uuid_vec_t vcur;
    getCurrentCategories(vcur);

    LLCommonUtils::computeDifference(vnew, vcur, vadded, vremoved);
}

void LLOutfitListBase::sortOutfits()
{
}

void LLOutfitListBase::highlightBaseOutfit()
{
    // id of base outfit
    LLUUID base_id = LLAppearanceMgr::getInstance()->getBaseOutfitUUID();
    if (base_id != mHighlightedOutfitUUID)
    {
        LLUUID prev_id = mHighlightedOutfitUUID;
        mHighlightedOutfitUUID = base_id;
        onHighlightBaseOutfit(base_id, prev_id);
    }
}

void LLOutfitListBase::removeSelected()
{
    LLNotificationsUtil::add("DeleteOutfits", LLSD(), LLSD(), boost::bind(&LLOutfitListBase::onOutfitsRemovalConfirmation, this, _1, _2));
}

void LLOutfitListBase::onOutfitsRemovalConfirmation(const LLSD& notification, const LLSD& response)
{
    S32 option = LLNotificationsUtil::getSelectedOption(notification, response);
    if (option != 0) return; // canceled

    if (mSelectedOutfitUUID.notNull())
    {
        gInventory.removeCategory(mSelectedOutfitUUID);
    }
}

void LLOutfitListBase::setSelectedOutfitByUUID(const LLUUID& outfit_uuid)
{
    onSetSelectedOutfitByUUID(outfit_uuid);
}

boost::signals2::connection LLOutfitListBase::setSelectionChangeCallback(selection_change_callback_t cb)
{
    return mSelectionChangeSignal.connect(cb);
}

void LLOutfitListBase::signalSelectionOutfitUUID(const LLUUID& category_id)
{
    mSelectionChangeSignal(category_id);
}

void LLOutfitListBase::outfitRightClickCallBack(LLUICtrl* ctrl, S32 x, S32 y, const LLUUID& cat_id)
{
    onOutfitRightClick(ctrl, x, y, cat_id);
}

void LLOutfitListBase::ChangeOutfitSelection(LLWearableItemsList* list, const LLUUID& category_id)
{
    onChangeOutfitSelection(list, category_id);
    mSelectedOutfitUUID = category_id;
    signalSelectionOutfitUUID(category_id);
}

bool LLOutfitListBase::postBuild()
{
    return true;
}

void LLOutfitListBase::collapseAllFolders()
{
    onCollapseAllFolders();
}

void LLOutfitListBase::expandAllFolders()
{
    onExpandAllFolders();
}

void LLOutfitListBase::updateMenuItemsVisibility()
{
    mGearMenu->updateItemsVisibility();
}

LLToggleableMenu* LLOutfitListBase::getGearMenu()
{
    if (!mGearMenu)
    {
        mGearMenu = createGearMenu();
    }
    return mGearMenu->getMenu();
};

void LLOutfitListBase::deselectOutfit(const LLUUID& category_id)
{
    // Reset selection if the outfit is selected.
    if (category_id == mSelectedOutfitUUID)
    {
        mSelectedOutfitUUID = LLUUID::null;
        signalSelectionOutfitUUID(mSelectedOutfitUUID);
    }
}

LLContextMenu* LLOutfitContextMenu::createMenu()
{
    LLUICtrl::CommitCallbackRegistry::ScopedRegistrar registrar;
    LLUICtrl::EnableCallbackRegistry::ScopedRegistrar enable_registrar;
    LLUUID selected_id = mUUIDs.front();

    registrar.add("Outfit.WearReplace",
        boost::bind(&LLAppearanceMgr::replaceCurrentOutfit, &LLAppearanceMgr::instance(), selected_id));
    registrar.add("Outfit.WearAdd",
        boost::bind(&LLAppearanceMgr::addCategoryToCurrentOutfit, &LLAppearanceMgr::instance(), selected_id));
    registrar.add("Outfit.TakeOff",
        boost::bind(&LLAppearanceMgr::takeOffOutfit, &LLAppearanceMgr::instance(), selected_id));
    registrar.add("Outfit.Edit", boost::bind(editOutfit));
    registrar.add("Outfit.Rename", boost::bind(renameOutfit, selected_id));
    registrar.add("Outfit.Delete", boost::bind(&LLOutfitListBase::removeSelected, mOutfitList));
    registrar.add("Outfit.Thumbnail", boost::bind(&LLOutfitContextMenu::onThumbnail, this, selected_id));
    registrar.add("Outfit.Favorite", boost::bind(&LLOutfitContextMenu::onFavorite, this, selected_id));
    registrar.add("Outfit.Save", boost::bind(&LLOutfitContextMenu::onSave, this, selected_id));

    enable_registrar.add("Outfit.OnEnable", boost::bind(&LLOutfitContextMenu::onEnable, this, _2));
    enable_registrar.add("Outfit.OnVisible", boost::bind(&LLOutfitContextMenu::onVisible, this, _2));

    return createFromFile("menu_outfit_tab.xml");

}

bool LLOutfitContextMenu::onEnable(LLSD::String param)
{
    LLUUID outfit_cat_id = mUUIDs.back();

    if ("rename" == param)
    {
        return get_is_category_renameable(&gInventory, outfit_cat_id);
    }
    else if ("wear_replace" == param)
    {
        return LLAppearanceMgr::instance().getCanReplaceCOF(outfit_cat_id);
    }
    else if ("wear_add" == param)
    {
        return LLAppearanceMgr::getCanAddToCOF(outfit_cat_id);
    }
    else if ("take_off" == param)
    {
        return LLAppearanceMgr::getCanRemoveFromCOF(outfit_cat_id);
    }

    return true;
}

bool LLOutfitContextMenu::onVisible(LLSD::String param)
{
    LLUUID outfit_cat_id = mUUIDs.back();

    if ("edit" == param)
    {
        bool is_worn = LLAppearanceMgr::instance().getBaseOutfitUUID() == outfit_cat_id;
        return is_worn;
    }
    else if ("wear_replace" == param)
    {
        return true;
    }
    else if ("delete" == param)
    {
        return LLAppearanceMgr::instance().getCanRemoveOutfit(outfit_cat_id);
    }
    else if ("favorites_add" == param)
    {
        LLViewerInventoryCategory* cat = gInventory.getCategory(outfit_cat_id);
        return cat && !cat->getIsFavorite();
    }
    else if ("favorites_remove" == param)
    {
        LLViewerInventoryCategory* cat = gInventory.getCategory(outfit_cat_id);
        return cat && cat->getIsFavorite();
    }

    return true;
}

//static
void LLOutfitContextMenu::editOutfit()
{
    LLFloaterSidePanelContainer::showPanel("appearance", LLSD().with("type", "edit_outfit"));
}

void LLOutfitContextMenu::renameOutfit(const LLUUID& outfit_cat_id)
{
    LLAppearanceMgr::instance().renameOutfit(outfit_cat_id);
}

// <plus> outfit-lazy: the three actions are plus::outfits's (the RmlUi window's menu does the same)
void LLOutfitContextMenu::onThumbnail(const LLUUID &outfit_cat_id)
{
    plus::outfits::changeThumbnail(outfit_cat_id);
}

void LLOutfitContextMenu::onFavorite(const LLUUID& outfit_cat_id)
{
    plus::outfits::toggleFavorite(outfit_cat_id);
}

void LLOutfitContextMenu::onSave(const LLUUID &outfit_cat_id)
{
    plus::outfits::saveOverOutfit(outfit_cat_id);
}
// </plus>

LLOutfitListGearMenuBase::LLOutfitListGearMenuBase(LLOutfitListBase* olist)
    :   mOutfitList(olist),
        mMenu(NULL)
{
    llassert_always(mOutfitList);

    LLUICtrl::CommitCallbackRegistry::ScopedRegistrar registrar;
    LLUICtrl::EnableCallbackRegistry::ScopedRegistrar enable_registrar;

    registrar.add("Gear.Wear", boost::bind(&LLOutfitListGearMenuBase::onWear, this));
    registrar.add("Gear.TakeOff", boost::bind(&LLOutfitListGearMenuBase::onTakeOff, this));
    registrar.add("Gear.Rename", boost::bind(&LLOutfitListGearMenuBase::onRename, this));
    registrar.add("Gear.Delete", boost::bind(&LLOutfitListBase::removeSelected, mOutfitList));
    registrar.add("Gear.Create", boost::bind(&LLOutfitListGearMenuBase::onCreate, this, _2));

    registrar.add("Gear.WearAdd", boost::bind(&LLOutfitListGearMenuBase::onAdd, this));
    registrar.add("Gear.Save", boost::bind(&LLOutfitListGearMenuBase::onSave, this));

    registrar.add("Gear.Thumbnail", boost::bind(&LLOutfitListGearMenuBase::onThumbnail, this));
    registrar.add("Gear.Favorite", boost::bind(&LLOutfitListGearMenuBase::onFavorite, this));
    registrar.add("Gear.SortByImage", boost::bind(&LLOutfitListGearMenuBase::onChangeSortOrder, this));

    enable_registrar.add("Gear.OnEnable", boost::bind(&LLOutfitListGearMenuBase::onEnable, this, _2));
    enable_registrar.add("Gear.OnVisible", boost::bind(&LLOutfitListGearMenuBase::onVisible, this, _2));

    mMenu = LLUICtrlFactory::getInstance()->createFromFile<LLToggleableMenu>(
        "menu_outfit_gear.xml", gMenuHolder, LLViewerMenuHolderGL::child_registry_t::instance());
    llassert(mMenu);
}

LLOutfitListGearMenuBase::~LLOutfitListGearMenuBase()
{}

void LLOutfitListGearMenuBase::updateItemsVisibility()
{
    onUpdateItemsVisibility();
}

void LLOutfitListGearMenuBase::onUpdateItemsVisibility()
{
    if (!mMenu) return;

    bool have_selection = getSelectedOutfitID().notNull();
    mMenu->setItemVisible("wear_separator", have_selection);
    mMenu->arrangeAndClear(); // update menu height
}

LLToggleableMenu* LLOutfitListGearMenuBase::getMenu()
{
    return mMenu;
}
const LLUUID& LLOutfitListGearMenuBase::getSelectedOutfitID()
{
    return mOutfitList->getSelectedOutfitUUID();
}

LLViewerInventoryCategory* LLOutfitListGearMenuBase::getSelectedOutfit()
{
    const LLUUID& selected_outfit_id = getSelectedOutfitID();
    if (selected_outfit_id.isNull())
    {
        return NULL;
    }

    LLViewerInventoryCategory* cat = gInventory.getCategory(selected_outfit_id);
    return cat;
}

void LLOutfitListGearMenuBase::onWear()
{
    LLViewerInventoryCategory* selected_outfit = getSelectedOutfit();
    if (selected_outfit)
    {
        LLAppearanceMgr::instance().wearInventoryCategory(
            selected_outfit, /*copy=*/ false, /*append=*/ false);
    }
}

void LLOutfitListGearMenuBase::onAdd()
{
    const LLUUID& selected_id = getSelectedOutfitID();

    if (selected_id.notNull())
    {
        LLAppearanceMgr::getInstance()->addCategoryToCurrentOutfit(selected_id);
    }
}

void LLOutfitListGearMenuBase::onSave()
{
    plus::outfits::saveOverOutfit(getSelectedOutfitID()); // <plus> outfit-lazy: shared with the RmlUi window </plus>
}

void LLOutfitListGearMenuBase::onTakeOff()
{
    // Take off selected outfit.
    const LLUUID& selected_outfit_id = getSelectedOutfitID();
    if (selected_outfit_id.notNull())
    {
        LLAppearanceMgr::instance().takeOffOutfit(selected_outfit_id);
    }
}

void LLOutfitListGearMenuBase::onRename()
{
    const LLUUID& selected_outfit_id = getSelectedOutfitID();
    if (selected_outfit_id.notNull())
    {
        LLAppearanceMgr::instance().renameOutfit(selected_outfit_id);
    }
}

void LLOutfitListGearMenuBase::onCreate(const LLSD& data)
{
    LLWearableType::EType type = LLWearableType::getInstance()->typeNameToType(data.asString());
    if (type == LLWearableType::WT_NONE)
    {
        LL_WARNS() << "Invalid wearable type" << LL_ENDL;
        return;
    }

    LLAgentWearables::createWearable(type, true);
}

bool LLOutfitListGearMenuBase::onEnable(LLSD::String param)
{
    // Handle the "Wear - Replace Current Outfit" menu option specially
    // because LLOutfitList::isActionEnabled() checks whether it's allowed
    // to wear selected outfit OR selected items, while we're only
    // interested in the outfit (STORM-183).
    if ("wear" == param)
    {
        return LLAppearanceMgr::instance().getCanReplaceCOF(mOutfitList->getSelectedOutfitUUID());
    }

    return mOutfitList->isActionEnabled(param);
}

bool LLOutfitListGearMenuBase::onVisible(LLSD::String param)
{
    const LLUUID& selected_outfit_id = getSelectedOutfitID();
    if (selected_outfit_id.isNull()) // no selection or invalid outfit selected
    {
        return false;
    }
    else if ("favorites_add" == param)
    {
        LLViewerInventoryCategory* cat = gInventory.getCategory(selected_outfit_id);
        return cat && !cat->getIsFavorite();
    }
    else if ("favorites_remove" == param)
    {
        LLViewerInventoryCategory* cat = gInventory.getCategory(selected_outfit_id);
        return cat && cat->getIsFavorite();
    }

    return true;
}

void LLOutfitListGearMenuBase::onThumbnail()
{
    plus::outfits::changeThumbnail(getSelectedOutfitID()); // <plus> outfit-lazy: shared with the RmlUi window </plus>
}

void LLOutfitListGearMenuBase::onFavorite()
{
    plus::outfits::toggleFavorite(getSelectedOutfitID()); // <plus> outfit-lazy: shared with the RmlUi window </plus>
}

void LLOutfitListGearMenuBase::onChangeSortOrder()
{

}

LLOutfitListGearMenu::LLOutfitListGearMenu(LLOutfitListBase* olist)
    : LLOutfitListGearMenuBase(olist)
{}

LLOutfitListGearMenu::~LLOutfitListGearMenu()
{}

void LLOutfitListGearMenu::onUpdateItemsVisibility()
{
    if (!mMenu) return;
    mMenu->setItemVisible("thumbnail", getSelectedOutfitID().notNull());
    mMenu->setItemVisible("favorite", getSelectedOutfitID().notNull());
    mMenu->setItemVisible("sepatator3", false);
    mMenu->setItemVisible("sort_folders_by_name", false);
    LLOutfitListGearMenuBase::onUpdateItemsVisibility();
}

//////////////////// LLOutfitListSortMenu ////////////////////

LLOutfitListSortMenu::LLOutfitListSortMenu(LLOutfitListBase* parent_panel)
    : mPanelHandle(parent_panel->getHandle())
{
    LLUICtrl::CommitCallbackRegistry::ScopedRegistrar registrar;
    LLUICtrl::EnableCallbackRegistry::ScopedRegistrar enable_registrar;

    registrar.add("Sort.Collapse", boost::bind(&LLOutfitListBase::onCollapseAllFolders, parent_panel));
    registrar.add("Sort.Expand", boost::bind(&LLOutfitListBase::onExpandAllFolders, parent_panel));
    registrar.add("Sort.OnSort", boost::bind(&LLOutfitListBase::onChangeSortOrder, parent_panel, _2));
    enable_registrar.add("Sort.OnEnable", boost::bind(&LLOutfitListSortMenu::onEnable, this, _2));

    mMenu = LLUICtrlFactory::getInstance()->createFromFile<LLToggleableMenu>(
        "menu_outfit_list_sort.xml", gMenuHolder, LLViewerMenuHolderGL::child_registry_t::instance());
    llassert(mMenu);
}


LLToggleableMenu* LLOutfitListSortMenu::getMenu()
{
    return mMenu;
}

void LLOutfitListSortMenu::updateItemsVisibility()
{
    onUpdateItemsVisibility();
}

void LLOutfitListSortMenu::onUpdateItemsVisibility()
{
    if (!mMenu) return;
    mMenu->setItemVisible("expand", true);
    mMenu->setItemVisible("collapse", true);
    mMenu->setItemVisible("sort_favorites_to_top", true);
    mMenu->setItemVisible("show_entire_outfit_in_search", true);
}

bool LLOutfitListSortMenu::onEnable(LLSD::String param)
{
    if ("favorites_to_top" == param)
    {
        static LLCachedControl<S32> sort_order(gSavedSettings, "OutfitListSortOrder", 0);
        return sort_order == 1;
    }
    else if ("show_entire_outfit" == param)
    {
        static LLCachedControl<bool> filter_mode(gSavedSettings, "OutfitListFilterFullList", 1);
        return filter_mode;
    }

    return false;
}


// <plus> outfit-hierarchy: the folders of My Outfits as nested rows (setting OutfitListShowFolders)
//////////////////// Hierarchical view ////////////////////

static const S32 FOLDER_INDENT = 14; // pixels per nesting level

static bool show_folders_setting()
{
    static LLCachedControl<bool> show_folders(gSavedSettings, "OutfitListShowFolders", true);
    return show_folders;
}

bool LLOutfitsList::useFolderRows() const
{
    return show_folders_setting();
}

// Fills the names (and ids) from the top folder under My Outfits down to cat_id, and the id
// of its parent folder (null at the top level). False if cat_id is not inside My Outfits or
// lies inside an outfit.
// Known limits (rare): a folder row moved into an outfit stays at the top level; an old style
// outfit (FT_NONE, 4+ items) that gets a subfolder turns into a folder row with indented rows.
bool LLOutfitsList::getFolderPath(const LLUUID& cat_id, LLUUID& parent_id, std::vector<std::string>& path, std::vector<LLUUID>& ids) const
{
    return plus::outfits::folderPath(cat_id, getMyOutfitsId(), parent_id, path, ids);
}

const LLUUID& LLOutfitsList::getMyOutfitsId() const
{
    if (mMyOutfitsId.isNull())
    {
        mMyOutfitsId = plus::outfits::myOutfitsId();
    }
    return mMyOutfitsId;
}

// The folder row above cat_id (null at the top level; plus::outfits::parentFolder)
LLUUID LLOutfitsList::getParentFolder(const LLUUID& cat_id) const
{
    return plus::outfits::parentFolder(cat_id, getMyOutfitsId());
}

// A row is shown when every folder above it is open (mFolders is the one place that remembers it, so a
// row added before its folder row does not flash)
bool LLOutfitsList::isRowShown(const LLUUID& cat_id) const
{
    return plus::outfits::rowShownIn(cat_id, getMyOutfitsId(), mFolders->open());
}

// Sets parent, sort path and indent of a row. Empty path (flat list) when the setting is off.
// Returns false if the row has no place in the folders (see getFolderPath); it then stands alone.
bool LLOutfitsList::updateRowHierarchy(LLOutfitAccordionCtrlTab* tab, const LLUUID& cat_id)
{
    LLUUID parent_id;
    std::vector<std::string> path;
    std::vector<LLUUID> ids;
    bool in_folders = false;
    if (useFolderRows())
    {
        in_folders = getFolderPath(cat_id, parent_id, path, ids);
        if (!in_folders)
        {
            path.assign(1, tab->getTitle());
            ids.assign(1, cat_id);
            parent_id.setNull();
        }
    }
    tab->setHierarchy(parent_id, path, ids);
    return in_folders;
}

// Changes inside a subfolder (new outfits, moves) refresh the whole list
void LLOutfitsList::observeSubfolder(const LLUUID& cat_id)
{
    const LLUUID outfits = getMyOutfitsId();
    mCategoriesObserver->addCategory(cat_id, [this, outfits]()
    {
        observerCallback(outfits);
    });
}

bool LLOutfitsList::updateAddedFolder(const LLUUID& cat_id, LLViewerInventoryCategory* cat)
{
    outfit_accordion_tab_params tab_params(get_accordion_tab_params());
    tab_params.cat_id = cat_id;
    LLOutfitAccordionCtrlTab* row = LLUICtrlFactory::create<LLOutfitAccordionCtrlTab>(tab_params);
    if (!row)
    {
        return false;
    }
    row->makeFolderRow();
    row->setName(cat->getName());
    row->setTitle(cat->getName());
    row->setDisplayChildren(false);
    if (!updateRowHierarchy(row, cat_id))
    {
        row->die();
        return false;
    }
    row->setHeaderOnlyOpen(mFolders->isOpen(cat_id));
    // A folder row is not an outfit: focusing it clears the outfit selection
    row->setFocusReceivedCallback([this](LLFocusableElement*)
    {
        dropAllListSelections();
    });
    row->setDropDownStateChangedCallback([this, cat_id, row](LLUICtrl*, const LLSD&)
    {
        onFolderToggled(cat_id, row->getHeaderOnlyOpen());
    });
    // hidden from the start when a folder above is closed (or a filter is typed)
    row->setVisible(getFilterSubString().empty() && isRowShown(cat_id));
    mAccordion->addCollapsibleCtrl(row);

    observeSubfolder(cat_id);

    mFolderTabs.insert(outfits_map_value_t(cat_id, row));
    return true;
}

// Recomputes parent and sort path of every row (renames and moves change them)
void LLOutfitsList::refreshHierarchy()
{
    for (outfits_map_t* rows : { &mOutfitsMap, &mFolderTabs })
    {
        for (outfits_map_value_t& entry : *rows)
        {
            if (entry.second)
            {
                updateRowHierarchy(entry.second, entry.first);
            }
        }
    }
}

// Shows the rows whose folders are all open. While a filter is typed the folder rows are
// hidden and the filter alone decides about the outfit rows. Returns true if a row changed
// (the caller arranges the accordion).
bool LLOutfitsList::applyFolderVisibility()
{
    const bool folders = useFolderRows();
    const bool filtering = !getFilterSubString().empty();
    bool changed = false;

    for (outfits_map_t* rows : { &mOutfitsMap, &mFolderTabs })
    {
        const bool folder_rows = (rows == &mFolderTabs);
        for (outfits_map_value_t& entry : *rows)
        {
            LLOutfitAccordionCtrlTab* tab = entry.second;
            if (!tab) continue;

            if (filtering && !folder_rows) continue; // the filter owns the outfit rows
            const bool visible = !filtering && (!folders || isRowShown(entry.first));
            if (tab->getVisible() != visible)
            {
                tab->setVisible(visible);
                changed = true;
                if (!visible && !folder_rows)
                {
                    // a hidden outfit is not selected (as with the filter)
                    dropListSelection(entry.first);
                }
            }
        }
    }
    return changed;
}

// Clears what "Wear" and the gear menu would act on for this outfit: the selection in its
// list, the outfit selection and the "item selected" flag
void LLOutfitsList::dropListSelection(const LLUUID& category_id)
{
    wearables_lists_map_t::iterator it = mSelectedListsMap.find(category_id);
    if (it != mSelectedListsMap.end() && it->second)
    {
        it->second->resetSelection();
    }
    deselectOutfit(category_id); // erases the map entry and clears mSelectedOutfitUUID if it is this outfit

    mItemSelected = false;
    for (const wearables_lists_map_value_t& entry : mSelectedListsMap)
    {
        if (entry.second && entry.second->getSelectedItem())
        {
            mItemSelected = true;
            break;
        }
    }
}

void LLOutfitsList::dropAllListSelections()
{
    uuid_vec_t ids;
    for (const wearables_lists_map_value_t& entry : mSelectedListsMap)
    {
        ids.push_back(entry.first);
    }
    for (const LLUUID& id : ids)
    {
        dropListSelection(id);
    }
    dropListSelection(mSelectedOutfitUUID);
}

void LLOutfitsList::onFolderToggled(const LLUUID& cat_id, bool open)
{
    mFolders->setByUser(cat_id, open); // the user decided this one
    storeOpenFolders();
    // The accordion arranges after this commit callback (LLAccordionCtrl::onCollapseCtrlCloseOpen)
    applyFolderVisibility();
}

// Open folders are kept per account (PlusOutfitOpenFolders, plus::outfits::OpenFolders), so the list looks the
// same after a restart. Restored once, when the list is first opened; stored after every click on a folder row
// and after "expand/collapse all"; not stored when the setting OutfitListShowFolders is turned off (the saved
// value stays for when it is turned on again).
void LLOutfitsList::restoreOpenFolders()
{
    mFolders->restore(getMyOutfitsId());
}

void LLOutfitsList::storeOpenFolders()
{
    mFolders->store(getMyOutfitsId());
}

void LLOutfitsList::flushOpenFolders()
{
    mFolders->flush();
}

// The setting changed (menu or Debug Settings)
void LLOutfitsList::onShowFoldersChanged()
{
    if (!mAccordion || !mIsInitialized) return;

    if (!useFolderRows())
    {
        removeFolderRows();
    }
    // Off: the flat list observes the subfolders again; on: the folder rows are added
    const LLUUID outfits = gInventory.findCategoryUUIDForType(LLFolderType::FT_MY_OUTFITS);
    refreshList(outfits);
}

// A folder that was shown as a row can turn out to be an old style outfit (items put into
// it later, or fetched later): replace its row by an outfit tab
void LLOutfitsList::convertOutfitLikeFolders()
{
    if (mFolderTabs.empty()) return;

    uuid_vec_t converted;
    for (outfits_map_value_t& entry : mFolderTabs)
    {
        if (isOutfitFolder(gInventory.getCategory(entry.first)))
        {
            converted.push_back(entry.first);
        }
    }
    for (const LLUUID& cat_id : converted)
    {
        updateRemovedCategory(cat_id); // the folder row, with its observer
        updateAddedCategory(cat_id);   // now an outfit tab
    }
}

// Turning the setting off: drop the folder rows and show the flat list again
void LLOutfitsList::removeFolderRows()
{
    for (outfits_map_value_t& entry : mFolderTabs)
    {
        LLOutfitAccordionCtrlTab* row = entry.second;
        mCategoriesObserver->removeCategory(entry.first);
        if (row)
        {
            mAccordion->removeCollapsibleCtrl(row);
            row->die();
        }
    }
    mFolderTabs.clear();

    // refreshHierarchy() gives the outfit rows empty paths (flat), applyFolderVisibility() shows them
    sortOutfits();
}

void LLOutfitsList::setAllFolders(bool open)
{
    if (!useFolderRows()) return;

    std::set<LLUUID> folders;
    for (outfits_map_value_t& entry : mFolderTabs)
    {
        if (entry.second)
        {
            entry.second->setHeaderOnlyOpen(open);
        }
        folders.insert(entry.first);
    }
    mFolders->setAll(folders, open);
    storeOpenFolders();
    if (applyFolderVisibility())
    {
        mAccordion->arrange();
    }
}

// Opens the folders above a row so it is shown
void LLOutfitsList::openAncestorFolders(const LLUUID& cat_id)
{
    if (!useFolderRows()) return;
    restoreOpenFolders(); // may be called before the list was ever opened: keep the saved folders as saved

    LLUUID parent = getParentFolder(cat_id);
    for (S32 guard = 0; parent.notNull() && guard < 32; ++guard)
    {
        outfits_map_t::const_iterator it = mFolderTabs.find(parent);
        if (it != mFolderTabs.end() && it->second)
        {
            it->second->setHeaderOnlyOpen(true);
        }
        mFolders->openByProgram(parent); // opened by the program: not saved
        parent = getParentFolder(parent);
    }
    if (applyFolderVisibility())
    {
        mAccordion->arrange();
    }
}

void LLOutfitAccordionCtrlTab::setHierarchy(const LLUUID& parent_id, const std::vector<std::string>& path, const std::vector<LLUUID>& ids)
{
    mParentFolderID = parent_id;
    mSortPath = path;
    mSortIds = ids;
    // nesting level = path length - 1 (empty path: flat view)
    setHeaderIndent(path.empty() ? 0 : (S32)(path.size() - 1) * FOLDER_INDENT);
    // outfit-folder-icons: folder icon on a folder row, outfit icon on an outfit row (hierarchical view only)
    mShowIcons = !path.empty();
    if (!mShowIcons)
    {
        setHeaderIcon(nullptr);
    }
}
// </plus>

//////////////////// LLOutfitAccordionCtrlTab ////////////////////

LLUIImage* LLOutfitAccordionCtrlTab::sFavoriteIcon;
LLUIColor LLOutfitAccordionCtrlTab::sFgColor;

void LLOutfitAccordionCtrlTab::draw()
{
    // <plus> outfit-folder-icons
    if (mShowIcons)
    {
        static LLUIImage* icons[4] = {}; // looked up once (the UI image registry keeps them alive): folder closed/open, outfit closed/open
        if (!icons[0])
        {
            icons[0] = LLUI::getUIImage("Inv_FolderClosed");
            icons[1] = LLUI::getUIImage("Inv_FolderOpen");
            icons[2] = LLUI::getUIImage("Inv_LookFolderClosed");
            icons[3] = LLUI::getUIImage("Inv_LookFolderOpen");
        }
        setHeaderIcon(icons[(mFolderRow ? 0 : 2) + (getArrowOpen() ? 1 : 0)]);
    }
    // </plus>
    LLAccordionCtrlTab::draw();
    drawFavoriteIcon();
}

bool LLOutfitAccordionCtrlTab::handleToolTip(S32 x, S32 y, MASK mask)
{
    // <plus> invthumbtip: FS FIRE-33356 (the picture tooltips can be turned off)
    if (!plus::invthumbtip::tipsOn())
    {
        return LLAccordionCtrlTab::handleToolTip(x, y, mask);
    }
    // </plus>
    if (y >= getLocalRect().getHeight() - getHeaderHeight())
    {
        LLSD params;
        params["inv_type"] = LLInventoryType::IT_CATEGORY;
        // <plus> invthumbtip: the registered picture, else the first texture in the outfit
        const plus::invthumbtip::FolderPicture picture = plus::invthumbtip::tipPicture(mFolderID);
        if (picture.id.isNull())
        {
            return LLAccordionCtrlTab::handleToolTip(x, y, mask);   // FS: no picture, no picture tooltip
        }
        params["thumbnail_id"] = picture.id;
        params["plus_stand_in"] = !picture.registered;

        // </plus>
        // else consider returning
        params["item_id"] = mFolderID;

        LLToolTipMgr::instance().show(LLToolTip::Params()
                                    .message(getToolTip())
                                    .sticky_rect(calcScreenRect())
                                    // <plus> invthumbtip: FS FIRE-33285
                                    //.delay_time(LLView::getTooltipTimeout())
                                    .delay_time(plus::invthumbtip::tipDelay())
                                    // </plus>
                                    .create_callback(boost::bind(&LLInspectTextureUtil::createInventoryToolTip, _1))
                                    .create_params(params));
        return true;
    }

    return LLAccordionCtrlTab::handleToolTip(x, y, mask);
}

void LLOutfitAccordionCtrlTab::setFavorite(bool is_favorite)
{
    mIsFavorite = is_favorite;
    updateTitleColor();
}

void LLOutfitAccordionCtrlTab::setOutfitSelected(bool val)
{
    mIsSelected = val;
    setTitleFontStyle(mIsSelected ? "BOLD" : "NORMAL");
    updateTitleColor();
    }

void LLOutfitAccordionCtrlTab::updateTitleColor()
    {
        static LLUICachedControl<bool> highlight_color("InventoryFavoritesColorText", true);
        if (mIsFavorite && highlight_color())
        {
            setTitleColor(LLUIColorTable::instance().getColor("InventoryFavoriteColor"));
        }
    else if (mIsSelected)
    {
        setTitleColor(LLUIColorTable::instance().getColor("SelectedOutfitTextColor"));
    }
        else
        {
            setTitleColor(LLUIColorTable::instance().getColor("AccordionHeaderTextColor"));
        }
    }

void LLOutfitAccordionCtrlTab::drawFavoriteIcon()
{
    if (!mIsFavorite)
    {
        return;
    }
    static LLUICachedControl<bool> draw_star("InventoryFavoritesUseStar", true);
    if (!draw_star)
    {
        return;
    }

    const S32 PAD = 2;
    const S32 image_size = 18;

    gl_draw_scaled_image(
        getRect().getWidth() - image_size - PAD, getRect().getHeight() - image_size - PAD,
        image_size, image_size, sFavoriteIcon->getImage(), sFgColor);
}
// EOF
