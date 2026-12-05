# -*- cmake -*-
# The favorites window (plus/favoriteswindow): what the inventory's Favorites tab lists, in a window of its own, opened
# from the toolbar button plus_favorites (commands_plus.xml) and the Charis menu (menu_plus.xml). The window is made
# with RmlUi (favoriteswindowrml.cpp); favoriteswindow.cpp registers it, or (safe mode, PlusRmlUiWindows off) the
# XUI version that holds a second official favorites_inventory_panel. Included by plus/plus.cmake.

list(APPEND plus_SOURCE_FILES
    plus/favoriteswindow/favoriteswindow.cpp
    plus/favoriteswindow/favoriteswindowrml.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/favoriteswindow/favoriteswindowrml.h
    )
