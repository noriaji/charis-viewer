# Physical light units - origin

| | |
|---|---|
| Source | Written for this viewer (no code taken from another viewer) |
| License | GNU LGPL 2.1 only (`$LicenseInfo:...license=viewerlgpl$`), as the rest of the viewer |
| Design | research/415-idea-pbr-lights.md and research/416-pbr-lights-sun-moon.md (version 2.1) in the sl-viewer repository |

The numbers are simple ones:

- A light's factor is its illuminance over a reference (the one the classic look stands for); the picture is brought back by one exposure ratio 2^-EV, a stop being a doubling of the light.
- Illuminance in lux (lm/m2) for the sun, the moon and the ambient light, as the unit of a directional light in the Khronos glTF extension `KHR_lights_punctual` (specification text only, no code). Typical values (clear noon sun about 100000 lux, full moon about 0.3 lux) are common knowledge.
