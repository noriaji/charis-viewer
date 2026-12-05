# -*- cmake -*-
# Physical light units (research/415, 416): the sun and the moon in lux, the exposure that follows
# the light. Included by plus/plus.cmake. physmath_test.cpp is a stand-alone test, not built here.

list(APPEND plus_SOURCE_FILES
    plus/physlight/physlight.cpp
    plus/physlight/physlightsky.cpp
    plus/physlight/physlightui.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/physlight/physlight.h
    plus/physlight/physlightui.h
    plus/physlight/physmath.h
    )
