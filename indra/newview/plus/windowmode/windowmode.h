/**
 * @file windowmode.h
 * @brief Borderless fullscreen (plus/windowmode)
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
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

#ifndef PLUS_WINDOWMODE_H
#define PLUS_WINDOWMODE_H

#include "llkeyboard.h" // EKeystate

namespace plus::windowmode
{
    // The old exclusive FullScreen setting (display mode change, start only) becomes PlusBorderless.
    // Called before the window is made.
    void migrateExclusiveFullscreen();

    // The window has no frame now (the saved size and position are then not the window's own).
    bool isBorderless();

    // Alt+Enter (the default): the global key "window_borderless_toggle" (llviewerinput.cpp registers it;
    // key_bindings.xml binds it, and plus::photomode::addDefaultKeys puts it into an older key_bindings.xml once).
    // A global key is called before the UI sees the key, so it works from a text field and from a detached
    // window too (their keys are sent on to the main window). It switches only when exactly the modifiers of
    // its binding are held, once per press (the repeats of a held key do not), and not while the viewer quits.
    // Returns false (a global key's result is not used).
    bool keyToggleBorderless(EKeystate state);

    // LLViewerWindow::handleKey: true once for the press that keyToggleBorderless took (same key, same frame).
    // That press goes no further: not to the near-by chat (the official ENTER binding of start_chat matches
    // any modifiers), nor to the conversation windows' own Alt+Enter (open / close the conversation).
    bool takeBorderlessKeyPress();
}

#endif // PLUS_WINDOWMODE_H
