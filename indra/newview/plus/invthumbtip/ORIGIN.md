# Inventory thumbnail tooltips: origin

| | |
|---|---|
| Source viewer | Firestorm (Phoenix Firestorm Project) |
| Repository | https://github.com/FirestormViewer/phoenix-firestorm |
| Commits | `1390119247` (FIRE-33356 the switch, FIRE-33285 the delay), `d7eaff4a32` (tooltips in inventory lists), `6749ed5b44` (appearance accordions), `f5e5e14315` (FIRE-36086, a crash with a null category: not applicable here, as the accordion's tooltip uses `getToolTip()` and reads the category through `tipPicture()`, which checks it) |
| License | GNU LGPL 2.1 only (`$LicenseInfo:...license=viewerlgpl$`) |
| Authors | Ansariel, TJ (Firestorm) |

## Files taken

| Here | Firestorm | Changes |
|---|---|---|
| invthumbtip.h/.cpp | - | Charis' own: `tipsOn()`/`tipDelay()` read `FSShowInventoryThumbnailTooltips` / `FSInventoryThumbnailTooltipsDelay` (names and values kept; the short `ToolTipFastDelay` while a tooltip shows); `tipPicture()` finds the picture (registered, else the first texture of the folder by name, else the one texture of an outfit) and keeps the search per folder; `folderPicture()` was in plus/invexplorer |
| llinventorypanel.cpp, lloutfitslist.cpp, llinventorylistitem.cpp | the same functions' `handleToolTip()` | marked `<plus>`; with the switch off Firestorm's tooltip code is skipped (`LLPanel::handleToolTip()`), as there |
| llinspecttexture.cpp | - | a stand-in picture (a folder's first texture) is fetched at 256, not at full size (`plus_stand_in` in the tooltip's params). Marked `<plus>` |
| app_settings/settings_plus.xml | settings.xml (the two settings) | `PlusInvFolderFirstImageTip` is Charis' own |

## Not taken

- FIRE-33423 (an inventory item with no picture gets no tooltip from the panel): here the official tooltip stays for items and folders with no picture.
- The RLVa check `RlvActions::canPreviewTextures()` in `createInventoryToolTip()` (this viewer has no such function).
- The accordion's tooltip text as the category name (`getToolTip()` is kept).
- The translations other than ja.
