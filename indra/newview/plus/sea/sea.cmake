# -*- cmake -*-
# The ocean swell (PlusSeaSwell): an FFT sea baked once into two looping tiles
# that the water shader adds to its normals, and a little foam on the crests
# (research/402-shore-waves.md in the sl-viewer repository). Included by
# plus/plus.cmake. Read by the <plus> hooks in lldrawpoolwater.cpp,
# llviewershadermgr.cpp (loadShadersWater) and the <plus> parts of
# class1/environment/waterV.glsl and class3/environment/waterF.glsl.
# seafft_test.cpp is a stand-alone test, not built here.

list(APPEND plus_SOURCE_FILES
    plus/sea/sea.cpp
    plus/sea/seafft.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/sea/sea.h
    plus/sea/seafft.h
    )
