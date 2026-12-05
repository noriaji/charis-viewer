# -*- cmake -*-
# Lightning while it rains (research/401-lightning-thunder-design.md in the sl-viewer repository, the flash:
# PlusLightning, PlusLightningFlash, PlusLightningVolume, PlusLightningInPhoto). Included by plus/plus.cmake.
# skyLightningF.glsl adds the flash to the sky and the clouds (llviewershadermgr.cpp links it in);
# lldrawpoolwlsky.cpp hands them the uniforms; llsettingsvo.cpp adds a little to the ambient light.
# lightningcore.h (the scheduler, no viewer types) is tested stand-alone by lightning_test.cpp.

list(APPEND plus_SOURCE_FILES
    plus/lightning/lightning.cpp
    )

list(APPEND plus_HEADER_FILES
    plus/lightning/lightning.h
    plus/lightning/lightningcore.h
    )
