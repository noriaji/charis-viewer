/**
 * @file llrhisnow.cpp
 * @brief Snow with a real height: the switch and the backend's entry points.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Charis Viewer Source Code
 * Copyright (C) 2026, Charis Viewer contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 * $/LicenseInfo$
 */

#include "linden_common.h"

#include "llrhisnow.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
    bool sRefused = false;

    // LLRHI_SNOW_HEIGHT: digits with at most one point ("0.3", "1", ".5"), all of it; the value is clamped
    // to 0..1. Anything else is not read (-1: as unset; sSnowHeightEnvRefused). Read by a static initializer:
    // nothing is logged here.
    F32 snowHeightFromEnv()
    {
        const char* env = std::getenv("LLRHI_SNOW_HEIGHT");
        if (!env || !*env)
        {
            return -1.f;
        }
        U32 digits = 0;
        U32 points = 0;
        for (const char* c = env; *c; ++c)
        {
            if (*c >= '0' && *c <= '9')
            {
                ++digits;
            }
            else if (*c == '.')
            {
                ++points;
            }
            else
            {
                digits = 0;
                points = 2;     // refused
                break;
            }
        }
        if (!digits || points > 1 || std::strlen(env) > 16)
        {
            sRefused = true;
            return -1.f;
        }
        const F64 value = std::strtod(env, nullptr);
        return std::isfinite(value) ? (F32)llclamp(value, 0.0, 1.0) : -1.f;
    }
}

F32 LLRHI::sSnowHeightEnv = snowHeightFromEnv();
bool LLRHI::sSnowHeightEnvRefused = sRefused;

bool (*LLRHI::sSnowCover)(const SnowCoverPass&) = nullptr;
bool (*LLRHI::sSnowBase)(const SnowBasePass&) = nullptr;
bool (*LLRHI::sSnowSeed)(const SnowSeedPass&) = nullptr;
bool (*LLRHI::sSnowFlood)(const SnowFloodPass&) = nullptr;
bool (*LLRHI::sSnowDistance)(const SnowDistancePass&) = nullptr;
bool (*LLRHI::sSnowBake)(const SnowBakePass&) = nullptr;
bool (*LLRHI::sSnowRing)(const SnowRingPass&) = nullptr;
bool (*LLRHI::sSnowView)(const SnowViewPass&) = nullptr;
bool (*LLRHI::sSnowMesh)(const SnowMeshPass&) = nullptr;
