# -*- cmake -*-
# Shadows for the nearest point lights (PlusPointShadows, research/188 in the
# sl-viewer repository).
# Included by plus/plus.cmake. Called from the <plus> hooks in pipeline.cpp
# (generateSunShadow draws the faces, renderDeferredLighting draws the lights
# that have a slot) and llviewershadermgr.cpp (the two programs).

list(APPEND plus_SOURCE_FILES
    plus/pointshadow/pointshadow.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/pointshadow/pointshadow.h
    )
