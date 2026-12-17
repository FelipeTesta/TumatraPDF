/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

struct MainWindow;

// AutoScroll module: logic extracted from Canvas.cpp, Toolbar.cpp, SumatraPDF.cpp
// State fields remain in MainWindow.h (documented there as "state consumed by AutoScroll module")

// Toggle continuous auto-scroll on/off
void AutoScrollToggle(MainWindow* win);

// Pause when the frame is deactivated (minimized / focus lost) and auto-resume
// on re-activation; a manual toggle clears the paused-by-focus state
void AutoScrollPauseForFocus(MainWindow* win);
void AutoScrollResumeFromFocus(MainWindow* win);

// Pause/resume auto-scroll while Page Hold is active. Safe to call repeatedly,
// in any order, with a null or invalid window.
void AutoScrollSetHoldActive(MainWindow* win, bool holdActive);

// Pause while the trim-config dialog is open (dragging the red margin lines
// while the page keeps scrolling under the pointer is unusable) and resume
// when it closes. Independent of the focus pause, so both can nest.
void AutoScrollPauseForTrimConfig(MainWindow* win);
void AutoScrollResumeFromTrimConfig(MainWindow* win);

// Adjust continuous auto-scroll speed multiplier (+1 = faster, -1 = slower)
void AutoScrollSpeedAdjust(MainWindow* win, int direction);

// Start middle-click-style auto-scroll at current cursor position
void StartAutoScrollAtCursor(MainWindow* win);

// Timer tick handler for continuous auto-scroll (called from Canvas.cpp WM_TIMER)
void AutoScrollContinuousTick(MainWindow* win, HWND hwnd);

// Timer tick handler for middle-click auto-scroll (called from Canvas.cpp WM_TIMER)
void AutoScrollMiddleClickTick(MainWindow* win, HWND hwnd);

// Recompute ETA from remaining pages and current speed
void RecalcAutoScrollEta(MainWindow* win);

// Calculate effective scroll speed in pixels per second
float AutoScrollPxPerSec(MainWindow* win);

// Show the "timer done" overlay (centered "∴" glyph for 3s) when the
// auto-scroll or study session timer expires.
void ShowTimerDoneOverlay(MainWindow* win);

// --- Autoroller feature ---
// Toggle Autoroller mode on/off (branches on win->autoScroll.autorollerMode)
// flipMode = true: switch the mode (the right-click menu). false: start/stop the
// current mode in place (the button click).
void AutorollerToggle(MainWindow* win, bool flipMode = true);

// Timer tick handler for Autoroller (called from Canvas.cpp WM_TIMER)
void AutorollerContinuousTick(MainWindow* win, HWND hwnd);

// Paint the continuation page content above the descending line
void AutorollerPaintContinuation(MainWindow* win, HDC hdc);

// Recompute ETA for Autoroller mode
void RecalcAutorollerEta(MainWindow* win);

// Report the Autoroller geometry (canvas-client space): lineY, posY (viewPort.y = the continuous
// reading position), vpDy, and the continuation's draw rect (contTop/contBottom; equal when empty).
void AutorollerGetGeometry(MainWindow* win, int& lineY, int& posY, int& vpDy, int& contTop, int& contBottom);
int AutorollerCycleStep(MainWindow* win);
// Band hit-test offset (followup-25 item 5): +cycle step forward / -vp.dy reverse for rows
// inside the preview band; 0 outside it or when no band is painted. Comment: AutoScroll.cpp.
int AutorollerBandOffsetY(MainWindow* win, int y);

// Wheel / arrow-key input during the Autoroller drives the CUT by direction (a speed/direction
// control, NOT a pause): scroll down (negative wheel delta) accelerates the cut, scroll up
// (positive) reverts it, bounded at the cycle's start. The view itself never moves, so the band's
// x-anchor stays valid.
void AutorollerWheelDelta(MainWindow* win, int wheelDelta);

// One page's contribution to the continuation band: the page's rect anchored into the preview
// space (feeds GetTileOnScreen / the render request) and the draw rect (clipped above the line).
struct AutorollerContPart {
    int pageNo;
    Rect anchored;   // the page's rect anchored into the preview space (blit space, canvas-client)
    Rect draw;       // clipped to the area above the line
    Rect pageCanvas; // the page's REAL canvas rect (for mapping the render's user-space rect)
};

// The continuation geometry: clipRect (area above the line) + one part per segment page.
// Non-static so the test hook can dump the parts (Step 1 diagnostics).
bool AutorollerContinuationGeom(MainWindow* win, Rect& clipRect, Vec<AutorollerContPart>& parts);
// --- end Autoroller feature ---