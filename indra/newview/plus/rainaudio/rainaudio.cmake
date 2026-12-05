# -*- cmake -*-
# The sound of rain and thunder (research/400, 401 in the sl-viewer repository): made by the
# viewer, placed in 3D, shut out by roofs and walls. Included by plus/plus.cmake.

list(APPEND plus_SOURCE_FILES
    plus/rainaudio/rainaudio.cpp
    plus/rainaudio/rainprobe.cpp
    plus/rainaudio/rainsynth.cpp
    plus/rainaudio/thunder.cpp
    plus/rainaudio/thundersynth.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/rainaudio/rainaudio.h
    plus/rainaudio/rainaudio_al.h
    plus/rainaudio/rainaudio_bank.h
    plus/rainaudio/rainaudio_impl.h
    plus/rainaudio/thunder.h
    )
