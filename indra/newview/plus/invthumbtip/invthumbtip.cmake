# -*- cmake -*-
# Inventory thumbnail tooltips (Firestorm FIRE-33356 / FIRE-33285): the picture a folder or item shows when the mouse rests
# on it, a switch and a delay for it, and Charis' own addition: a folder with no registered picture shows the first
# texture in it. Hooks: llinventorypanel.cpp, lloutfitslist.cpp, llinventorylistitem.cpp. Included by plus/plus.cmake.

list(APPEND plus_SOURCE_FILES
    plus/invthumbtip/invthumbtip.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/invthumbtip/invthumbtip.h
    )
