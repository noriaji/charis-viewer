# Favorites window: origin

| | |
|---|---|
| Source viewer | none: new in Charis |
| Repository | - (the XUI version places the official viewer's `favorites_inventory_panel`, the one of the inventory's Favorites tab, in a window of its own) |
| License | GNU LGPL 2.1 only (`$LicenseInfo:...license=viewerlgpl$`) |

Not a port. Firestorm has a similar idea (Favorite Wearables, fsfloaterwearablefavorites.cpp: a window that
lists links in its own folder), but nothing of it is used; the source of this one was not looked up beyond that.

The window is made with RmlUi (research/364: all windows end up in RmlUi). The XUI version is the fallback (safe mode,
`PlusRmlUiWindows` off), as in plus/protectedfolders and plus/grouptitles.

| Here | From | Notes |
|---|---|---|
| favoriteswindowrml.cpp/.h | - | new: the RmlUi window (a `plus::rmlui::RmlList`, `SearchBox`, `ContextMenu`, three buttons, the "Folders" switch); what a row does is the inventory's own (`LLInvFVBridgeAction::doAction`, `rez_attachment`, `show_item_original()`, `set_favorite()`, `LLAppearanceMgr`, the "RenameItem" / "DeleteItems" / "DeleteWornItems" / "CantDeleteRequiredClothing" questions; delete puts what goes in the trash, as the inventory tree does (not the gallery's remove_inventory_*, which erases on the server), takes worn things off first and deactivates a gesture, `LLToolDragAndDrop`). The menu's actions are those of `LLInventoryGalleryContextMenu::doToSelected` (llinventorygallerymenu.cpp), which also works without a folder view |
| plus/rmlui/rmllist.h/.cpp, charis.rcss (`.ps-fold`, `.ps-list.draggable`, `button.ps-toggle.on`) | - | the shared list got four opt-in parts: Enter activates (`setActivateOnEnter`), a tree (`setTree`: `Row::depth` / `Row::fold`, `Result::Fold`), a drag out of a row (`setDragEnabled`, `Result::Drag`) and a row that stays last (`Row::pinned_last`); nothing changes for a window that does not ask. The toggle button's "on" look is one class now (`ps-toggle`); the outfits window's `outfits.rml` uses it too (its own `.of-opts button.on` rule is gone: the same look) |
| app_settings/plus/rmlui/favorites.rml, charis.rcss `.favorites-window` | pose_consent.rml / protected_folders.rml (the layout pattern), outfits.rml (the "Folders" switch) | new |
| skins/default/xui/{en,ja}/menu_plus_favorites.xml | menu_plus_radar.xml (the form of a menu opened by an RmlUi window) | new |
| app_settings/settings_plus.xml `PlusFavoritesShowFolders`, `PlusFavoritesOpenFolders` (PerAccount: the folders are the account's) | settings.xml `OutfitListShowFolders` (the idea of the switch) | new |
| skins/default/xui/{en,ja}/floater_plus_favorites_rml.xml | floater_plus_pose_consent_rml.xml (the frame pattern) | the frame and the words |
| favoriteswindow.cpp | - | registers the RmlUi window, or the XUI one; the XUI one is a floater with a second `favorites_inventory_panel` |
| skins/default/xui/{en,ja}/floater_plus_favorites.xml | panel_main_inventory.xml (`Favorites` panel, attributes only) | the XUI version, the psui look (charis-ui-style) |
| app_settings/commands_plus.xml `plus_favorites` | - | the inventory's own star `Inv_Favorite_Star_Full` (textures.xml) as the icon |
| skins/default/xui/{en,ja}/menu_plus.xml `FavoritesWindow`, strings_plus.xml `Command_PlusFavorites_*` | - | new |

No settings and no inventory folder are made: the favorites are the inventory's marks (`set_favorite()`,
`get_is_favorite()`), kept on the server. Firestorm's `#Firestorm/#Wearable Favorites` and its sort setting are
not read or brought over.
