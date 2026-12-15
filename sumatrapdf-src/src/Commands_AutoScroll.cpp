/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

#include "base/Base.h"
#include "Commands_AutoScroll.h"

#include "Settings.h"
#include "GlobalPrefs.h"
#include "AutoScroll.h"
#include "Commands.h"
#include "MainWindow.h"

// Start middle-click-style auto-scroll at current cursor position
void HandleCmdStartAutoScroll(MainWindow* win) {
    StartAutoScrollAtCursor(win);
}

// Toggle continuous auto-scroll on/off (branches on autorollerMode)
// The button is a MODE SWITCHER between AutoScroll and Autoroller:
//   - From AutoScroll mode (autorollerMode=false): activates Autoroller mode
//   - From Autoroller mode (autorollerMode=true): deactivates Autoroller, returns to AutoScroll mode
// This is exactly what AutorollerToggle() does, so call it unconditionally.
void HandleCmdAutoScrollToggle(MainWindow* win) {
    if (win) {
        AutorollerToggle(win);
    }
}

// Increase continuous auto-scroll speed
void HandleCmdAutoScrollSpeedUp(MainWindow* win) {
    AutoScrollSpeedAdjust(win, +1);
}

// Decrease continuous auto-scroll speed
void HandleCmdAutoScrollSpeedDown(MainWindow* win) {
    AutoScrollSpeedAdjust(win, -1);
}

// Toggle auto-scroll timer on/off. The state lives in MainWindow (not in the
// toolbar control), so a hidden/rebuilding toolbar can't leave it out of sync.
void HandleCmdAutoScrollTimerToggle(MainWindow* win) {
    bool on = !win->autoScroll.timerEnabled;
    win->autoScroll.timerEnabled = on;
    // Own the check state here (the checkbox is a plain BS_CHECKBOX) so a
    // keyboard/palette invocation stays in sync with the visual state.
    CheckDlgButton(win->hwndToolbar, CmdAutoScrollTimerToggle, on ? BST_CHECKED : BST_UNCHECKED);
    if (win->autoScroll.active) {
        win->autoScroll.timerMinutes = on ? win->autoScroll.timerMinutesSetting : 0;
        win->autoScroll.startTick = GetTickCount64();
    }
    gGlobalPrefs->autoScrollTimerEnabled = on;
}

// Edit auto-scroll timer minutes
void HandleCmdAutoScrollTimerEdit(MainWindow* win) {
    WCHAR buf[32] = {0};
    GetWindowTextW(win->autoScroll.hwndTimerEdit, buf, 32);
    int m = _wtoi(buf);
    if (m < 1) m = 1;
    if (m > 600) m = 600;
    win->autoScroll.timerMinutesSetting = (DWORD)m;
    if (win->autoScroll.active && win->autoScroll.timerEnabled) {
        win->autoScroll.timerMinutes = (DWORD)m;
        win->autoScroll.startTick = GetTickCount64();
    }
    gGlobalPrefs->autoScrollTimerMinutes = m;
}