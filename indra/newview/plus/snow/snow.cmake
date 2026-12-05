# -*- cmake -*-
# Snow with a real height (research/403 in the sl-viewer repository), stage 1:
# the height field and the snow's mesh drawn from it. Included by
# plus/plus.cmake. The snow's map is drawn by plus/rain/overhead.cpp; the
# passes are recorded by the Vulkan backend (llvulkan/llvksnow.cpp,
# llrhi/llrhisnow.h). Hooks in display() (llviewerdisplay.cpp) and in
# LLPipeline (pipeline.cpp: the mesh, the rebuilt groups).

list(APPEND plus_SOURCE_FILES
    plus/snow/snow.cpp
    plus/snow/snowdents.cpp
    plus/snow/snowfield.cpp
    plus/snow/snowterrain.cpp
    plus/snow/snowtrail.cpp
    plus/snow/trailmodel.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/snow/snow.h
    plus/snow/snowdents.h
    plus/snow/snowfield.h
    plus/snow/snowterrain.h
    plus/snow/snowtrail.h
    plus/snow/trailmodel.h
    )
