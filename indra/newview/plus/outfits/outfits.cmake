# -*- cmake -*-
# Outfit list (plus/outfits, research/398): the contents of outfits are built from the inventory's data when an
# outfit is opened (or the search looks into it) and asked for with one request, in place of a list, an observer and
# a request for every outfit. Included by plus/plus.cmake. outfitlistlogic_test.cpp is a stand-alone test of
# outfitlistlogic.h, not built here. The official hooks are marked <plus> in lloutfitslist.cpp/.h.

list(APPEND plus_SOURCE_FILES
    plus/outfits/outfitcontents.cpp
    plus/outfits/outfitactions.cpp
    plus/outfits/outfitfolders.cpp
    plus/outfits/outfitlistmodel.cpp
    plus/outfits/outfitsrml.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/outfits/outfitactions.h
    plus/outfits/outfitcontents.h
    plus/outfits/outfitfolders.h
    plus/outfits/outfitlistlogic.h
    plus/outfits/outfitlistmodel.h
    )
