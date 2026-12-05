# -*- cmake -*-
# Media packs (plus/mediapack, research/415): the browser (CEF) and music/video (VLC) halves of llplugin/ are not shipped;
# the user agrees to fetch them as two packs (a zip each, address, size, SHA-256 and file list burnt into the viewer).
# Included by plus/plus.cmake. Hooks: llviewermedia.cpp (newSourceFromMediaType(): the plugin folder, the missing-pack
# path; handleMediaEvent(): a plugin of a pack that could not launch). The UI (mediapackui.cpp the band and the chip,
# mediapackguide.cpp the words over a browser view, mediapacksettings.cpp the settings window; RmlUi, research/415 3):
# llmediactrl.cpp (draw(): attachGuide), llfloatertos.cpp (the terms of service without a browser).
# mediapack_test.cpp (with run_test.bat) is not part of
# the viewer build.

list(APPEND plus_SOURCE_FILES
    plus/mediapack/mediapack.cpp
    plus/mediapack/mediapackguide.cpp
    plus/mediapack/mediapacksettings.cpp
    plus/mediapack/mediapackstrip.cpp
    plus/mediapack/mediapacktext.cpp
    plus/mediapack/mediapackui.cpp
    plus/mediapack/packtable.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/mediapack/mediapack.h
    plus/mediapack/mediapackparts.h
    plus/mediapack/mediapackplan.h
    plus/mediapack/mediapacksettings.h
    plus/mediapack/mediapackstrip.h
    plus/mediapack/mediapacktext.h
    plus/mediapack/mediapackui.h
    plus/mediapack/mediapackverbs.h
    plus/mediapack/packspec.h
    plus/mediapack/packstate.h
    plus/mediapack/packzip.h
    )
