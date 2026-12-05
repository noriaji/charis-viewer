# -*- cmake -*-
# LLRHI_SCENE_FULLBRIGHT_DIAG: log lines about the fullbright faces the scene's
# records draw and about the selected objects, to find why some fullbright faces
# come out black (research/419 in the sl-viewer repository). Included by
# plus/plus.cmake. Reached from llscenerecords.cpp (beginFrame, registerInfo).

list(APPEND plus_SOURCE_FILES
    plus/fullbrightdiag/fullbrightdiag.cpp
    plus/fullbrightdiag/fullbrightwatch.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/fullbrightdiag/fullbrightdiag.h
    plus/fullbrightdiag/fullbrightdiag_internal.h
    )
