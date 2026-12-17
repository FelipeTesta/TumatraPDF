/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

#include <cmath>

#include "base/Base.h"
#include "base/Pixmap.h"
#include "base/BitManip.h"
#include "base/WinDynCalls.h"
#include "base/Dpi.h"
#include "base/File.h"
#include "base/Timer.h"
#include "base/UITask.h"
#include "base/Win.h"
#include "base/ScopedWin.h"
#include "base/Http.h"
#include "base/GdiPlusUtil.h"
#include "base/GuessFileType.h"

#include <mmsystem.h>
#include <shlobj.h>
#pragma comment(lib, "winmm.lib")

#include "wingui/UIModels.h"
#include "wingui/Layout.h"
#include "wingui/WinGui.h"

#include "wingui/FrameRateWnd.h"

#include "Settings.h"
#include "DisplayMode.h"
#include "Annotation.h"
#include "FormFields.h"
#include "DocController.h"
#include "EngineBase.h"
#include "EngineAll.h"

#include "DisplayModel.h"
#include "Theme.h"
#include "GlobalPrefs.h"
#include "RenderCache.h"
#include "ProgressUpdateUI.h"
#include "TextSelection.h"
#include "TextSearch.h"
#include "SumatraConfig.h"
#include "WindowTab.h"
#include "SumatraPDF.h"
#include "EditAnnotations.h"
#include "Notifications.h"
#include "MainWindow.h"
#include "Canvas.h"
#include "TrimConfigDialog.h"
#include "Menu.h"
#include "Commands.h"
#include "uia/Provider.h"
#include "SearchAndDDE.h"
#include "Selection.h"
#include "LinkFollow.h"
#include "SelectTextKeyboard.h"
#include "SelectionToolbar.h"
#include "ReadAloudHighlight.h"
#include "ReadAloudPlaybackBar.h"
#include "TextToSpeech.h"
#include "HomePage.h"
#include "Toolbar.h"
#include "FileHistory.h"
#include "AutoScroll.h"
#include "ReadingStats.h"
#include "Translations.h"

#include "RefHover.h"
#include "MarkdownModel.h"
#include "wingui/WebView.h"
#include "SumatraLog.h"

static constexpr float kBaseIntervalMs = 20.0f;

// Speed multiplier range and step, exposed directly (no px/min conversion).
static constexpr float kMinSpeedMultiplier = 0.03f;
static constexpr float kMaxSpeedMultiplier = 0.4f;
static constexpr float kSpeedStepSize = 0.01f;

// Snap a multiplier to the allowed range and the fixed 0.01 step.
static float SnapSpeedMultiplier(float mlt) {
    mlt = std::max(mlt, kMinSpeedMultiplier);
    mlt = std::min(mlt, kMaxSpeedMultiplier);
    return (float)lround(mlt * 100.0f) / 100.0f;
}

extern int gPageLayoutEpoch; // DisplayModel.cpp — bumped by every Relayout (#2 skip condition)

// Calculate effective scroll speed in pixels per second
float AutoScrollPxPerSec(MainWindow* win) {
    float speed = win->autoScroll.speed * win->autoScroll.speedMultiplier;
    return speed * 100.0f; // speed is pixels per tick, timer fires ~100x/sec
}

// Estimate the remaining reading time as (remaining pixels) / (declared
// pixels per second). Purely mathematical: the speed is never measured from
// scroll throughput, so manual drags and pauses can't contaminate the ETA
// (dragging forward honestly lowers remainingPx; dragging back raises it).
// The scroll step itself is time-based (AutoScrollContinuousTick), so the
// declared speed is the real speed regardless of WM_TIMER granularity.
//
// Two fully independent logics, one per document kind: fixed-page (PDF) and
// webview (markdown). They never touch each other's domain so a change on
// one side can't regress the other.
static void RecalcAutoScrollEtaPdf(MainWindow* win);
static void RecalcAutoScrollEtaWebview(MainWindow* win);

void RecalcAutoScrollEta(MainWindow* win) {
    if (!win->autoScroll.active) {
        return;
    }
    if (win->AsFixed()) {
        RecalcAutoScrollEtaPdf(win);
    } else {
        RecalcAutoScrollEtaWebview(win);
    }
}

// Fixed-page (PDF) ETA: canvas coordinates are the layout truth; remaining
// distance is canvas height minus the viewport's bottom edge.
static void RecalcAutoScrollEtaPdf(MainWindow* win) {
    auto dm = win->AsFixed();
    float pxPerSec = AutoScrollPxPerSec(win);
    Size cs = dm->GetCanvasSize();
    float remainingPx = (float)cs.dy - (float)(dm->viewPort.y + dm->viewPort.dy);
    if (remainingPx <= 0 || pxPerSec <= 0) {
        win->autoScroll.etaMinutes = 0;
    } else {
        float etaSec = remainingPx / pxPerSec;
        win->autoScroll.etaMinutes = (int)(etaSec / 60.0f) + 1; // round up, reader-friendly
    }
}

// WebView (markdown) ETA: the document has no pages and scrolls in the
// renderer, so trigger a one-shot JS eval that reports the remaining height.
// The result arrives async via __sumatra__.notify('autoscrollProgress') ->
// OnAutoScrollProgress, which updates the ETA label (the rAF autoscroll loop
// also throttles the same notify every ~10s).
static void RecalcAutoScrollEtaWebview(MainWindow* win) {
    auto mm = win->AsMarkdown();
    if (!mm) {
        return;
    }
    struct WebviewWnd* wv = mm->GetWebviewWnd();
    if (wv && wv->webview) {
        TempStr js =
            fmt("(function(){var y=window.scrollY||window.pageYOffset||0;"
                "var h=window.innerHeight;"
                "var sh=document.documentElement.scrollHeight;"
                "var rem=sh-(y+h);"
                "if(rem<0) rem=0;"
                "window.__sumatra__.notify('autoscrollProgress',rem);}())");
        wv->Eval(js);
    }
}

// Install a requestAnimationFrame-driven autoscroll loop in the markdown page and
// start/update it at the given speed in px/sec (0 stops it). The JS loop scrolls
// smoothly in the renderer at ~60fps without a cross-process Eval per WM_TIMER tick.
// It notifies __sumatra__ 'autoscrollBottom' when it reaches the end and throttles
// an 'autoscrollProgress' notify every ~10s so the ETA keeps updating while a
// markdown document auto-scrolls (the WM_TIMER tick has no page-change signal
// for webview documents, so the rAF loop is the only reliable progress source).
static void SetWebviewAutoScroll(MainWindow* win, float pxPerSec) {
    auto mm = win->AsMarkdown();
    struct WebviewWnd* wv = mm ? mm->GetWebviewWnd() : nullptr;
    if (!wv) {
        return;
    }
    if (pxPerSec <= 0) {
        wv->Eval("if(window.__tumatraAS)window.__tumatraAS.stop();");
        return;
    }
    TempStr js =
        fmt("if(!window.__tumatraAS){window.__tumatraAS={raf:0,pxPerSec:0,last:0,accum:0,lastProg:0,dpr:1,"
            "start:function(p){this.stop();this.pxPerSec=p;this.accum=0;this.last=performance.now();"
            "this.lastProg=this.last-9500;this.dpr=window.devicePixelRatio||1;"
            "this.raf=requestAnimationFrame(this.tick.bind(this));},"
            "stop:function(){if(this.raf){cancelAnimationFrame(this.raf);this.raf=0;}this.pxPerSec=0;this.accum=0;},"
            // accumulate fractional CSS px, but step in WHOLE DEVICE pixels: at
            // 125%%/150%% scaling a 1 CSS px step lands on fractional device
            // pixels, so glyphs re-rasterize with a different subpixel phase on
            // every step and the text visibly shimmers. Stepping by exactly
            // k*devicePixelRatio CSS px keeps the raster phase stable.
            "tick:function(t){var dt=(t-this.last)/1000;this.last=t;if(this.pxPerSec<=0)return;"
            "this.accum+=this.pxPerSec*dt;"
            "var dy=Math.floor(this.accum*this.dpr)/this.dpr;"
            "if(dy>0){this.accum-=dy;window.scrollBy(0,dy);}"
            "var y=window.scrollY||window.pageYOffset,h=window.innerHeight,"
            "sh=document.documentElement.scrollHeight;"
            "if(t-this.lastProg>=10000){this.lastProg=t;var rem=sh-(y+h);if(rem<0)rem=0;"
            "window.__sumatra__.notify('autoscrollProgress',rem);}"
            "if((y+h)>=sh-2){this.stop();window.__sumatra__.notify('autoscrollBottom',1);return;}"
            "this.raf=requestAnimationFrame(this.tick.bind(this));}};}"
            "window.__tumatraAS.start(%f);",
            (double)pxPerSec);
    wv->Eval(js);
}

// Toggle continuous auto-scroll on/off
void AutoScrollToggle(MainWindow* win) {
    if (!win) {
        return;
    }
    // Accept both fixed-page (PDF/ebook) and webview (markdown) documents
    auto dm = win->AsFixed();
    auto mm = win->AsMarkdown();
    if (!dm && !mm) {
        return;
    }
    win->autoScroll.active = !win->autoScroll.active;
    // a manual toggle overrides the focus-pause state (never auto-resume after
    // the user explicitly turned it off, never double-resume after a manual on)
    win->autoScroll.autoPausedByFocus = false;
    win->autoScroll.autoPausedByTrimConfig = false;
    if (win->autoScroll.active) {
        // Page Hold overrides the start request: refuse to start while Hold is
        // active; the user must end Page Hold first.
        if (win->autoScroll.autoPausedByHold) {
            win->autoScroll.active = false;
            LogInfo("[autoscroll] start refused: Page Hold is active");
        } else {
            win->autoScroll.accum = 0;
            win->autoScroll.startTick = GetTickCount64();
            // time-based scroll: the first tick measures elapsed from "now"
            win->autoScroll.lastScrollTick = win->autoScroll.startTick;
            win->autoScroll.etaLastShown = -1;
            // Feed the timer stop-logic: use configured minutes if timer enabled, else 0 (no limit)
            win->autoScroll.timerMinutes = win->autoScroll.timerEnabled ? win->autoScroll.timerMinutesSetting : 0;
            // Snap to the multiplier range/step on start
            win->autoScroll.speedMultiplier = SnapSpeedMultiplier(win->autoScroll.speedMultiplier);
            // persist snapped speed to global prefs
            gGlobalPrefs->autoScrollSpeedMultiplier = win->autoScroll.speedMultiplier;
            RecalcAutoScrollEta(win);
            UpdateToolbarEtaText(win, win->autoScroll.etaMinutes);
            SetTimer(win->hwndCanvas, kContinuousAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
            const char* mode = dm ? "fixed" : "webview";
            LogInfo("[autoscroll] start mode=%s speed=%.2f mlt timerMinutes=%u", mode, win->autoScroll.speedMultiplier,
                    win->autoScroll.timerMinutes);
            if (mm) {
                win->autoScroll.webviewPxPerSec = AutoScrollPxPerSec(win);
                win->autoScroll.webviewCtrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                SetWebviewAutoScroll(win, win->autoScroll.webviewCtrlDown ? 0 : win->autoScroll.webviewPxPerSec);
            }
            ReadingStatsResetTick(win);
        } // close the "start normally" else branch
    } else {
        // a manual toggle off clears the hold suspension intent (the user
        // decided) but NOT autoPausedByHold: Hold is still active, so the
        // start guard at :219 must keep refusing to start.
        win->autoScroll.autoSuspendedByHold = false;
        KillTimer(win->hwndCanvas, kContinuousAutoScrollTimerID);
        if (mm) {
            SetWebviewAutoScroll(win, 0);
            win->autoScroll.webviewCtrlDown = false;
        }
        UpdateToolbarEtaText(win, -1);
        ReadingStatsFlush(true);
        LogInfo("[autoscroll] stop");
    }
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, win->autoScroll.active);
    UpdateToolbarSpeedLabel(win);
}

// Pause the auto-scroll when the frame loses activation (minimized or focus
// lost): nobody is reading then. Re-activation (AutoScrollResumeFromFocus)
// continues where it left off. No-op when not scrolling or already paused.
void AutoScrollPauseForFocus(MainWindow* win) {
    if (!win || !win->autoScroll.active || win->autoScroll.autoPausedByFocus) {
        return;
    }
    win->autoScroll.autoPausedByFocus = true;
    win->autoScroll.active = false;
    KillTimer(win->hwndCanvas, kContinuousAutoScrollTimerID);
    if (win->AsMarkdown()) {
        SetWebviewAutoScroll(win, 0);
        win->autoScroll.webviewCtrlDown = false;
    }
    UpdateToolbarEtaText(win, -1);
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
    LogInfo("[autoscroll] paused: frame deactivated (minimized / focus lost)");
}

// Resume an auto-scroll that AutoScrollPauseForFocus paused. No-op otherwise
// (manual-off stays off).
void AutoScrollResumeFromFocus(MainWindow* win) {
    if (!win || !win->autoScroll.autoPausedByFocus) {
        return;
    }
    win->autoScroll.autoPausedByFocus = false;
    win->autoScroll.active = true;
    win->autoScroll.accum = 0;
    win->autoScroll.startTick = GetTickCount64();
    // time-based scroll: measure elapsed from "now" so resuming doesn't jump
    win->autoScroll.lastScrollTick = win->autoScroll.startTick;
    RecalcAutoScrollEta(win);
    UpdateToolbarEtaText(win, win->autoScroll.etaMinutes);
    SetTimer(win->hwndCanvas, kContinuousAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
    if (win->AsMarkdown()) {
        win->autoScroll.webviewPxPerSec = AutoScrollPxPerSec(win);
        win->autoScroll.webviewCtrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        SetWebviewAutoScroll(win, win->autoScroll.webviewCtrlDown ? 0 : win->autoScroll.webviewPxPerSec);
    }
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, true);
    LogInfo("[autoscroll] resumed: frame reactivated");
}

// Pause while the trim-config dialog is open. Same mechanics as the focus
// pause, separate flag: closing the dialog resumes only what IT paused, even
// when the window is still unfocused/inactive afterwards.
void AutoScrollPauseForTrimConfig(MainWindow* win) {
    if (!win || !win->autoScroll.active || win->autoScroll.autoPausedByTrimConfig) {
        return;
    }
    win->autoScroll.autoPausedByTrimConfig = true;
    win->autoScroll.active = false;
    KillTimer(win->hwndCanvas, kContinuousAutoScrollTimerID);
    if (win->AsMarkdown()) {
        SetWebviewAutoScroll(win, 0);
        win->autoScroll.webviewCtrlDown = false;
    }
    UpdateToolbarEtaText(win, -1);
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
    LogInfo("[autoscroll] paused: trim config dialog open");
}

// Resume the auto-scroll paused by AutoScrollPauseForTrimConfig when the dialog
// closes (save or cancel). No-op when the user turned it off meanwhile or when
// the window lost activation while the dialog was open (the focus pause then
// owns the state and resumes on re-activation).
void AutoScrollResumeFromTrimConfig(MainWindow* win) {
    if (!win || !win->autoScroll.autoPausedByTrimConfig) {
        return;
    }
    win->autoScroll.autoPausedByTrimConfig = false;
    if (win->autoScroll.autoPausedByFocus) {
        return;
    }
    auto dm = win->AsFixed();
    auto mm = win->AsMarkdown();
    if (!dm && !mm) {
        return;
    }
    win->autoScroll.active = true;
    win->autoScroll.accum = 0;
    win->autoScroll.startTick = GetTickCount64();
    win->autoScroll.lastScrollTick = win->autoScroll.startTick;
    RecalcAutoScrollEta(win);
    UpdateToolbarEtaText(win, win->autoScroll.etaMinutes);
    SetTimer(win->hwndCanvas, kContinuousAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
    if (mm) {
        win->autoScroll.webviewPxPerSec = AutoScrollPxPerSec(win);
        win->autoScroll.webviewCtrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        SetWebviewAutoScroll(win, win->autoScroll.webviewCtrlDown ? 0 : win->autoScroll.webviewPxPerSec);
    }
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, true);
    LogInfo("[autoscroll] resumed: trim config dialog closed");
}

// Pause/resume auto-scroll while Page Hold is active.
// holdActive=true: if scrolling, stop it like the focus pause does and remember
//   it must resume when Hold ends. If not scrolling, just record Hold is active
//   so a later start attempt is refused.
// holdActive=false: resume only if Hold suspended this auto-scroll, the window
//   is foreground, and no other pause reason is active. If not foreground or
//   another pause is active, leave it stopped but hand off to the focus-resume
//   path (set autoPausedByFocus) so it comes back when the user returns to the
//   window — never scrolls in a background window. Safe to call repeatedly, in
//   any order, with a null or invalid window.
void AutoScrollSetHoldActive(MainWindow* win, bool holdActive) {
    if (!win) {
        return;
    }
    auto& as = win->autoScroll;
    if (holdActive) {
        // Hold ON: record it. If scrolling, stop it now.
        as.autoPausedByHold = true;
        if (!as.active) {
            LogInfo("[autoscroll] hold active, auto-scroll not running (start refused later)");
            return;
        }
        // stop motion exactly like the focus pause
        as.active = false;
        KillTimer(win->hwndCanvas, kContinuousAutoScrollTimerID);
        if (win->AsMarkdown()) {
            SetWebviewAutoScroll(win, 0);
            as.webviewCtrlDown = false;
        }
        UpdateToolbarEtaText(win, -1);
        SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
        as.autoSuspendedByHold = true;
        LogInfo("[autoscroll] paused: Page Hold active");
    } else {
        // Hold OFF: resume only if Hold suspended it, window is foreground,
        // and no other pause reason is active.
        if (!as.autoSuspendedByHold) {
            // Hold was never the thing that paused it; nothing to resume.
            as.autoPausedByHold = false;
            return;
        }
        as.autoSuspendedByHold = false;
        if (GetForegroundWindow() != win->hwndFrame || as.autoPausedByFocus || as.autoPausedByTrimConfig) {
            // Can't resume now: background window or another pause owns it.
            // Hand off to the focus-resume path so it comes back when the user
            // returns to the window.
            as.autoPausedByFocus = true;
            LogInfo("[autoscroll] hold off but can't resume yet (background / other pause); focus path owns resume");
            return;
        }
        as.autoPausedByHold = false;
        as.active = true;
        as.accum = 0;
        as.startTick = GetTickCount64();
        // time-based scroll: measure elapsed from "now" so resuming doesn't jump
        as.lastScrollTick = as.startTick;
        RecalcAutoScrollEta(win);
        UpdateToolbarEtaText(win, as.etaMinutes);
        SetTimer(win->hwndCanvas, kContinuousAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
        if (win->AsMarkdown()) {
            as.webviewPxPerSec = AutoScrollPxPerSec(win);
            as.webviewCtrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            SetWebviewAutoScroll(win, as.webviewCtrlDown ? 0 : as.webviewPxPerSec);
        }
        SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, true);
        LogInfo("[autoscroll] resumed: Page Hold ended");
    }
}

// Adjust continuous auto-scroll speed multiplier (step of 0.01)
void AutoScrollSpeedAdjust(MainWindow* win, int direction) {
    if (!win) {
        return;
    }
    float mlt = win->autoScroll.speedMultiplier + (direction > 0 ? kSpeedStepSize : -kSpeedStepSize);
    win->autoScroll.speedMultiplier = SnapSpeedMultiplier(mlt);
    // persist to in-memory FileState; written to disk on next settings save (app exit)
    WindowTab* tab = win->CurrentTab();
    if (tab && tab->filePath) {
        FileState* fs = gFileHistory.FindByPath(tab->filePath);
        if (fs) {
            fs->autoScrollSpeedMultiplier = win->autoScroll.speedMultiplier;
        }
    }
    // persist to global prefs as last-used speed for new documents
    gGlobalPrefs->autoScrollSpeedMultiplier = win->autoScroll.speedMultiplier;
    if (win->autoScroll.active) {
        // time-based scroll: restart the elapsed window at the new speed so
        // the next tick doesn't jump by the old-speed quantum
        win->autoScroll.lastScrollTick = GetTickCount64();
        RecalcAutoScrollEta(win);
        if (win->AsMarkdown() && !(GetKeyState(VK_CONTROL) & 0x8000)) {
            win->autoScroll.webviewPxPerSec = AutoScrollPxPerSec(win);
            SetWebviewAutoScroll(win, win->autoScroll.webviewPxPerSec);
        }
    }
    UpdateToolbarSpeedLabel(win);
}

// --- Timer-done overlay: shows "∴" at bottom of screen for 3 seconds ---
static HWND gTimerDoneHwnd = nullptr;
static constexpr UINT_PTR kTimerDoneOverlayTimerId = 99;
static constexpr wchar_t kTimerDoneOverlayClass[] = L"TumatraTimerDoneOverlay";

static LRESULT CALLBACK TimerDoneOverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: {
            // painted per-erase (not a class brush) so a live theme switch is honoured
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH br = CreateSolidBrush(ThemeWindowBackgroundColor());
            FillRect((HDC)wp, &rc, br);
            DeleteObject(br);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, ThemeWindowTextColor());
            HFONT hFont = CreateFontW(DpiScale(hwnd, 52), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                      DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            HFONT hOld = (HFONT)SelectObject(hdc, hFont);
            DrawTextW(hdc, L"\u2234", -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, hOld);
            DeleteObject(hFont);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == kTimerDoneOverlayTimerId) {
                KillTimer(hwnd, kTimerDoneOverlayTimerId);
                DestroyWindow(hwnd);
                gTimerDoneHwnd = nullptr;
            }
            return 0;
        case WM_LBUTTONDOWN:
            KillTimer(hwnd, kTimerDoneOverlayTimerId);
            DestroyWindow(hwnd);
            gTimerDoneHwnd = nullptr;
            return 0;
        case WM_DESTROY:
            gTimerDoneHwnd = nullptr;
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void RegisterTimerDoneOverlayClass() {
    static bool registered = false;
    if (registered) return;
    registered = true;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TimerDoneOverlayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kTimerDoneOverlayClass;
    wc.hbrBackground = nullptr; // WM_ERASEBKGND paints the theme surface
    RegisterClassExW(&wc);
}

void ShowTimerDoneOverlay(MainWindow* win) {
    if (gTimerDoneHwnd) {
        KillTimer(gTimerDoneHwnd, kTimerDoneOverlayTimerId);
        DestroyWindow(gTimerDoneHwnd);
        gTimerDoneHwnd = nullptr;
    }
    RegisterTimerDoneOverlayClass();
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int overlayW = DpiScale(win->hwndFrame, 200);
    int overlayH = DpiScale(win->hwndFrame, 80);
    int x = (screenW - overlayW) / 2;
    int y = screenH - overlayH - DpiScale(win->hwndFrame, 40);
    HWND hwndPopup = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kTimerDoneOverlayClass, L"",
                                     WS_POPUP | WS_VISIBLE, x, y, overlayW, overlayH, nullptr, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
    if (!hwndPopup) return;
    gTimerDoneHwnd = hwndPopup;
    ShowWindow(hwndPopup, SW_SHOW);
    UpdateWindow(hwndPopup);
    SetTimer(hwndPopup, kTimerDoneOverlayTimerId, 3000, nullptr);
}

// Start middle-click-style auto-scroll at current cursor position
void StartAutoScrollAtCursor(MainWindow* win) {
    if (!win || !win->AsFixed()) {
        return;
    }
    Point pt = HwndGetCursorPos(win->hwndCanvas);
    win->xScrollAccum = 0;
    win->yScrollAccum = 0;
    SetTimer(win->hwndCanvas, kAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
    // Reuse the middle-click down logic
    win->mouseAction = MouseAction::Scrolling;
    win->dragStartPending = true;
    win->dragStart = pt;
    SetCanvasCursor(win, IDC_SIZEALL);
}

// Reading time keeps accruing while auto-scroll is only PAUSED (Ctrl held, or
// quick-view shift-hold): the user is still studying, only the scrolling stops.
// Credit the wall-clock delta since the last tick and refresh the time base so
// that resuming does not scroll by the whole paused amount in one tick.
static void CreditPausedReadingTime(MainWindow* win) {
    u64 now = GetTickCount64();
    float dt = (float)(now - win->autoScroll.lastScrollTick) / 1000.0f;
    win->autoScroll.lastScrollTick = now;
    if (dt > 0.0f && dt <= 1.5f) {
        ReadingStatsAddSeconds(win, dt);
    }
}

// Timer tick handler for continuous auto-scroll
void AutoScrollContinuousTick(MainWindow* win, HWND hwnd) {
    if (!win->autoScroll.active) {
        KillTimer(hwnd, kContinuousAutoScrollTimerID);
        InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
        return;
    }
    auto dm = win->AsFixed();
    if (dm) {
        // Fixed-page path (PDF, ebook, etc.)
        // Ctrl held = pause auto-scroll temporarily. Keep the time base fresh
        // so resuming doesn't scroll by the whole paused amount in one tick.
        // Fixed-page ONLY: webview documents pause their JS rAF loop in the
        // else-branch below (webviewCtrlDown state machine) — an early return
        // here would starve it and Ctrl would never pause the .md scroll.
        // Time base is refreshed by CreditPausedReadingTime so reading time
        // continues to accrue while paused (Ctrl held or quick-view shift-hold).
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            CreditPausedReadingTime(win);
            return;
        }
        // v2 quick view (shift-hold): temporarily pause the auto-scroll so the
        // user can freely drag/pan the full page; releasing Shift resumes it.
        // While paused, reading time still accrues via CreditPausedReadingTime
        // so the time base stays fresh and resuming never jumps.
        if (dm->viewportCropV2QuickToggled) {
            win->autoScroll.accum = 0;
            CreditPausedReadingTime(win);
            return;
        }
        // Check end of document (quick view returns above, so this only sees
        // the column layout). GUARD: during layout rebuilds (zoom/TC2/trim
        // toggles mid-scroll) the canvas geometry is transient and
        // CanScrollDown()/row-wrap can falsely report "at the end" — which
        // would kill the autoscroll for good just because the user moved the
        // mouse while scrolling. Skip the tick when the canvas isn't valid.
        if (dm->GetCanvasSize().dy <= 0) {
            win->autoScroll.lastScrollTick = GetTickCount64();
            ReadingStatsResetTick(win);
            return;
        }
        if (dm->IsAtDocumentEnd()) {
            win->autoScroll.active = false;
            KillTimer(hwnd, kContinuousAutoScrollTimerID);
            InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
            UpdateToolbarEtaText(win, -1);
            SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
            ReadingStatsFlush(true);
            return;
        }
        // Timer check
        if (win->autoScroll.timerMinutes > 0 && win->autoScroll.startTick > 0) {
            u64 elapsedMs = GetTickCount64() - win->autoScroll.startTick;
            if (elapsedMs >= (DWORD)win->autoScroll.timerMinutes * 60 * 1000) {
                logf("[as-exp] FIRE timerMinutes=%u thresholdMs=%llu startTick=%llu elapsedMs=%llu now=%llu\n",
                     win->autoScroll.timerMinutes, (unsigned long long)win->autoScroll.timerMinutes * 60ULL * 1000ULL,
                     (unsigned long long)win->autoScroll.startTick, (unsigned long long)elapsedMs,
                     (unsigned long long)GetTickCount64());
                win->autoScroll.active = false;
                KillTimer(hwnd, kContinuousAutoScrollTimerID);
                InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
                UpdateToolbarEtaText(win, -1);
                SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
                MessageBeep(MB_OK);
                ShowTimerDoneOverlay(win);
                ReadingStatsFlush(true);
                return;
            }
        }
        // Scroll — time-based: declared pxPerSec * elapsed seconds. The real
        // scroll speed matches AutoScrollPxPerSec regardless of WM_TIMER
        // granularity (USER_TIMER_MINIMUM fires ~64Hz, not the 100Hz the old
        // per-tick quantum assumed — that mismatch was inflating the ETA
        // once the measured speed replaced the nominal one).
        u64 nowMs = GetTickCount64();
        static u64 asExpLastLogTick = 0;
        if (nowMs - asExpLastLogTick >= 10000) {
            asExpLastLogTick = nowMs;
            logf("[as-exp] tick timerMinutes=%u startTick=%llu elapsedMs=%llu\n", win->autoScroll.timerMinutes,
                 (unsigned long long)win->autoScroll.startTick,
                 (unsigned long long)(nowMs - win->autoScroll.startTick));
        }
        float elapsedSec = (float)(nowMs - win->autoScroll.lastScrollTick) / 1000.0f;
        win->autoScroll.lastScrollTick = nowMs;
        if (elapsedSec < 0.0f || elapsedSec > 1.0f) {
            elapsedSec = 0.0f; // clock wraparound or timer starvation: skip, don't jump
        }
        ReadingStatsAddSeconds(win, elapsedSec);
        win->autoScroll.accum += AutoScrollPxPerSec(win) * elapsedSec;
        int dy = (int)win->autoScroll.accum;
        if (dy != 0) {
            win->autoScroll.accum -= (float)dy;
            win->MoveDocBy(0, dy);
        }
        // ETA: recompute each tick from remaining pixels / declared speed and
        // dedupe label updates. Purely positional: pauses and manual drags
        // don't distort it (viewPort.y is frozen while paused, so remainingPx
        // is frozen too; a drag changes the remaining distance honestly).
        RecalcAutoScrollEta(win);
        int remaining = win->autoScroll.etaMinutes;
        if (remaining < 1) {
            remaining = 1; // never display "0min" mid-document
        }
        if (remaining != win->autoScroll.etaLastShown) {
            win->autoScroll.etaLastShown = remaining;
            UpdateToolbarEtaText(win, remaining);
        }
    } else {
        // WebView2 path (markdown). The actual scrolling is driven by a
        // requestAnimationFrame loop in the page (SetWebviewAutoScroll); this
        // WM_TIMER tick only guards it: Ctrl-pause and the timer expiry check.
        auto mm = win->AsMarkdown();
        if (!mm) {
            return;
        }
        // Ctrl held = pause the rAF loop (toggle only on state change)
        bool ctrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (ctrlDown != win->autoScroll.webviewCtrlDown) {
            win->autoScroll.webviewCtrlDown = ctrlDown;
            SetWebviewAutoScroll(win, ctrlDown ? 0 : win->autoScroll.webviewPxPerSec);
        }
        // Timer check (same as fixed-page)
        if (win->autoScroll.timerMinutes > 0 && win->autoScroll.startTick > 0) {
            u64 elapsedMs = GetTickCount64() - win->autoScroll.startTick;
            if (elapsedMs >= (DWORD)win->autoScroll.timerMinutes * 60 * 1000) {
                logf("[as-exp] FIRE timerMinutes=%u thresholdMs=%llu startTick=%llu elapsedMs=%llu now=%llu\n",
                     win->autoScroll.timerMinutes, (unsigned long long)win->autoScroll.timerMinutes * 60ULL * 1000ULL,
                     (unsigned long long)win->autoScroll.startTick, (unsigned long long)elapsedMs,
                     (unsigned long long)GetTickCount64());
                win->autoScroll.active = false;
                KillTimer(hwnd, kContinuousAutoScrollTimerID);
                InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
                SetWebviewAutoScroll(win, 0);
                win->autoScroll.webviewCtrlDown = false;
                UpdateToolbarEtaText(win, -1);
                SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
                MessageBeep(MB_OK);
                ShowTimerDoneOverlay(win);
                ReadingStatsFlush(true);
                return;
            }
        }
        // Reading time: credit the wall-clock delta since the last tick. This
        // runs even while Ctrl pauses the rAF loop — the user is still reading,
        // and keeping lastTick fresh means resuming never jumps.
        ReadingStatsTickWebview(win);
        // ETA: the rAF loop inside the page throttles an 'autoscrollProgress'
        // notify every ~10s (see SetWebviewAutoScroll); OnAutoScrollProgress
        // turns it into the ETA label. No page-change signal exists for
        // webview documents, so no per-tick work is needed here.
    }
}

// Timer tick handler for middle-click auto-scroll
void AutoScrollMiddleClickTick(MainWindow* win, HWND hwnd) {
    if (MouseAction::Scrolling == win->mouseAction) {
        float scale = (float)USER_TIMER_MINIMUM / kBaseIntervalMs;
        win->xScrollAccum += win->xScrollSpeed * scale;
        win->yScrollAccum += win->yScrollSpeed * scale;
        int dx = (int)win->xScrollAccum;
        int dy = (int)win->yScrollAccum;
        win->xScrollAccum -= (float)dx;
        win->yScrollAccum -= (float)dy;
        if (dx != 0 || dy != 0) {
            win->MoveDocBy(dx, dy);
        }
    } else {
        KillTimer(hwnd, kAutoScrollTimerID);
        win->xScrollSpeed = 0;
        win->yScrollSpeed = 0;
        win->xScrollAccum = 0;
        win->yScrollAccum = 0;
    }
}

// --- Autoroller feature ---

static void AutorollerFreePreviewBmps();

// Toggle Autoroller mode on/off
// The Autoroller's mode + run state.
//   flipMode = true  -> the right-click menu: STOP any running reading + switch the MODE
//                      + relabel the button ONLY - the menu never starts the new mode;
//                      the user left-clicks the button afterwards to start it.
//   flipMode = false -> the BUTTON click: start/stop the Autoroller IN PLACE (the mode
//                      never changes here - the click is NOT a mode switcher).
// The mode and the run state are two separate things: the mode says WHICH reading mode
// is selected, `active` says whether the reading runs. Mixing them is what broke the
// Auto-scroll (the click flipped the mode instead of starting the Auto-scroll).
void AutorollerToggle(MainWindow* win, bool flipMode) {
    if (!win) {
        return;
    }
    auto dm = win->AsFixed();
    auto mm = win->AsMarkdown();
    if (!dm && !mm) {
        return;
    }
    // Refuse markdown/webview: static continuation render not possible
    if (mm) {
        LogInfo("[autoroller] refused: markdown not supported");
        return;
    }
    // What will run after this call:
    //   - the menu (flipMode) NEVER starts: it stops the running reading, switches the
    //     mode and relabels; the user left-clicks to start the new mode in place;
    //   - the click toggles the current mode in place -> it runs iff it was stopped.
    const bool toAutoroller = flipMode ? !win->autoScroll.autorollerMode : win->autoScroll.autorollerMode;
    const bool willRun = flipMode ? false : !win->autoScroll.active;
    if (flipMode) {
        win->autoScroll.autorollerMode = toAutoroller;
    }
    // The preview needs the pages below laid out: switch to continuous (announced, restored
    // on stop). Only when the Autoroller is going to RUN - never when it is stopping
    // (that would switch the display mode and then restore it for nothing).
    if (willRun && toAutoroller) {
        if (win->ctrl && !IsContinuous(win->ctrl->GetDisplayMode())) {
            win->autoScroll.autorollerSavedMode = (int)win->ctrl->GetDisplayMode();
            win->autoScroll.autorollerHadModeSwitch = true;
            win->ctrl->SetDisplayMode(DisplayMode::Continuous);
            LogInfo("[autoroller] display mode -> continuous (the preview needs the pages below)");
        } else {
            win->autoScroll.autorollerHadModeSwitch = false;
        }
        if (dm) {
            dm->autorollerPreviewActive = true; // the render worker must keep the next viewport's tiles
        }
        // Mutually exclusive with autoscroll
        if (win->autoScroll.active && !win->autoScroll.autorollerMode) {
            // Autoscroll is running in autoscroll mode; stop it first
            AutoScrollToggle(win);
        }
    }
    win->autoScroll.active = willRun;
    // A manual toggle overrides the focus-pause state
    win->autoScroll.autoPausedByFocus = false;
    win->autoScroll.autoPausedByTrimConfig = false;
    if (win->autoScroll.active) {
        // Page Hold overrides the start request
        if (win->autoScroll.autoPausedByHold) {
            win->autoScroll.active = false;
            win->autoScroll.autorollerMode = false;
            // F3 (autoroller-f2f3): a refused start must leave NO pre-effects (AutoScrollToggle
            // parity): undo the display-mode switch and the preview flag applied above, same
            // mechanism as the stop path (saved-mode bookkeeping).
            if (win->autoScroll.autorollerHadModeSwitch && win->ctrl) {
                win->ctrl->SetDisplayMode((DisplayMode)win->autoScroll.autorollerSavedMode);
                win->autoScroll.autorollerHadModeSwitch = false;
            }
            if (dm) {
                dm->autorollerPreviewActive = false;
            }
            LogInfo("[autoroller] start refused: Page Hold is active");
        } else {
            win->autoScroll.accum = 0;
            win->autoScroll.startTick = GetTickCount64();
            win->autoScroll.lastScrollTick = win->autoScroll.startTick;
            win->autoScroll.etaLastShown = -1;
            win->autoScroll.timerMinutes = win->autoScroll.timerEnabled ? win->autoScroll.timerMinutesSetting : 0;
            win->autoScroll.speedMultiplier = SnapSpeedMultiplier(win->autoScroll.speedMultiplier);
            gGlobalPrefs->autoScrollSpeedMultiplier = win->autoScroll.speedMultiplier;
            // Initialize Autoroller state
            win->autoScroll.autorollerLineY = 0.0f;
            win->autoScroll.autorollerLineSpeed = AutoScrollPxPerSec(win);
            win->autoScroll.autorollerLastTick = win->autoScroll.startTick;
            win->autoScroll.autorollerCycleCount = 0;
            win->autoScroll.autorollerWheelAccum =
                0.0f;                                // followup 134 item 3: no stale sub-notch residual across sessions
            win->autoScroll.autorollerDirection = 1; // item 1b: every session starts FORWARD (wheel-up/down flips it)
            win->autoScroll.autorollerLastVpDy = dm->GetViewPort().dy;
            // Continuation = the document content ONE VIEWPORT AHEAD of the current reading
            // position (continuous layout, same as autoscroll). Its draw rect is computed from
            // the position in AutorollerContinuationGeom — never CvtToScreen on a non-displayed page.
            // Pre-warm the tiles of the page one viewport ahead.
            {
                Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space; viewPort.y = reading position
                // F2 (autoroller-f2f3): pageOnScreen is CLIENT (origin = viewport top,
                // RecalcVisibleParts); the next-viewport segment [vp.y+dy, vp.y+2*dy) (canvas) is
                // the CLIENT band [dy, 2*dy) — the SAME window AutorollerContinuationGeom uses.
                // MEASURED fail-before: the canvas-mixed comparison (vp.y + dy) warmed the pages
                // BELOW the segment instead (a deep page's client Bottom() exceeds the canvas
                // coord), saturating the cap-2 speculative queue while the segment stayed cold.
                Rect segment{0, viewPort.dy, viewPort.dx, viewPort.dy};
                int vPageCount = dm->VirtualPageCount();
                for (int p = 1; p <= vPageCount; p++) {
                    PageInfo* pi = dm->GetPageInfo(p);
                    if (pi && pi->isShown && !pi->pageOnScreen.Intersect(segment).IsEmpty()) {
                        USHORT tileRes = gRenderCache->GetTileRes(dm, p);
                        // speculative + valid renderFinishedCb (RenderCache.cpp:750) so the worker does NOT drop
                        // this off-screen page (RenderCache.cpp:1168); top tile only — cap is 2, tick re-asks
                        // F2 probe observable (autoroller-f2f3 §8): rcLogf is compiled off
                        // (gLogRenderCache=false, RenderCache.cpp:75) -> log the speculative request here.
                        LogInfo("[autoroller] prewarm page=%d posY=%d", p, viewPort.y);
                        gRenderCache->RequestRenderingSpeculative(dm, p, TilePosition(tileRes, 0, 0), false, nullptr);
                    }
                }
            }
            RecalcAutorollerEta(win);
            UpdateToolbarEtaText(win, win->autoScroll.etaMinutes);
            SetTimer(win->hwndCanvas, kContinuousAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
            LogInfo("[autoroller] start speed=%.2f posY=%d", win->autoScroll.speedMultiplier, dm->GetViewPort().y);
            ReadingStatsResetTick(win);
        }
    } else {
        // Manual toggle off clears hold suspension intent
        win->autoScroll.autoSuspendedByHold = false;
        if (win->autoScroll.autorollerHadModeSwitch && win->ctrl) {
            win->ctrl->SetDisplayMode((DisplayMode)win->autoScroll.autorollerSavedMode);
            LogInfo("[autoroller] display mode restored");
            win->autoScroll.autorollerHadModeSwitch = false;
        }
        if (dm) {
            dm->autorollerPreviewActive = false;
        }
        KillTimer(win->hwndCanvas, kContinuousAutoScrollTimerID);
        InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
        AutorollerFreePreviewBmps();
        UpdateToolbarEtaText(win, -1);
        ReadingStatsFlush(true);
        LogInfo("[autoroller] stop");
    }
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, win->autoScroll.active);
    UpdateToolbarSpeedLabel(win);
}

// The cycle-step expression (ITEM-4 seam): how far the reading position moves at a cycle
// boundary, and the client row of the blue lag line. Item 4 (blue lag line): the step is
// (vpDy - O) where O = gGlobalPrefs->autorollerContinuationOffset, the lag/overlap in
// canvas-client device pixels — the bottom O pixels of the viewport re-appear at the top
// next cycle. O is clamped to [0, vpDy-1] on EVERY read (stored values may exceed the
// current viewport after a shrink; the TrimConfigDialog writes raw too). Every cycle-step
// use (forward boundary, reverse boundary, wheel revert, preview anchor, prewarm band,
// blue-line row) routes through here; do not inline viewPort.dy at those sites.
int AutorollerCycleStep(MainWindow* win) {
    auto dm = win->AsFixed();
    if (!dm) {
        return 0;
    }
    int vpDy = dm->GetViewPort().dy;
    int lag = gGlobalPrefs->autorollerContinuationOffset;
    if (lag < 0) {
        lag = 0;
    }
    if (lag > vpDy - 1) {
        lag = vpDy - 1;
    }
    return vpDy - lag;
}

// followup-25 item 5: the client-row offset a selection hit-test applies so a point in the
// preview band resolves to the content the band PAINTS there, not the real viewport at that
// row. The band (rows [0, lineY)) paints the viewport shifted by +AutorollerCycleStep in
// BOTH directions (phase2-anchor: the anchor is always the FORWARD neighbor) — the SAME shift
// as the preview paint (Canvas.cpp OnPaintDocument). A point at band row y shows canvas
// content vp.y + offset + y, which in
// the real (unshifted) layout sits at client row y + offset: offsetting the hit-test by
// +offset records exactly the preview content, in the page-coord space everything downstream
// (copy, paint, flashcard) already speaks. Returns 0 when no band is painted (not autoroller
// mode, not active/paused-by-trim, lineY <= 0) or the row is at/below the line (real-viewport
// space). ANCHOR-FROZEN by construction: callers pass the drag's ANCHOR row for every point of
// a drag (Selection.cpp), so a drag crossing the line extends consistently in preview space —
// no stored flag, nothing to clear on the selection-stop branches.
int AutorollerBandOffsetY(MainWindow* win, int y) {
    if (!win || !win->autoScroll.autorollerMode) {
        return 0;
    }
    if (!win->autoScroll.active && !win->autoScroll.autoPausedByTrimConfig) {
        return 0; // the band is only painted while active or paused-by-trim (paint-gate parity)
    }
    int lineY = (int)win->autoScroll.autorollerLineY;
    if (lineY <= 0 || y >= lineY) {
        return 0; // no band above the line, or the row is in the real-viewport space
    }
    return AutorollerCycleStep(win); // phase2-anchor: always the FORWARD neighbor (both directions)
}

// Timer tick handler for Autoroller
void AutorollerContinuousTick(MainWindow* win, HWND hwnd) {
    if (!win->autoScroll.active || !win->autoScroll.autorollerMode) {
        KillTimer(hwnd, kContinuousAutoScrollTimerID);
        InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
        return;
    }
    auto dm = win->AsFixed();
    if (!dm) {
        return;
    }
    // Ctrl held = pause (credit reading time, refresh time base)
    if (GetKeyState(VK_CONTROL) & 0x8000) {
        u64 now = GetTickCount64();
        float dt = (float)(now - win->autoScroll.lastScrollTick) / 1000.0f;
        win->autoScroll.lastScrollTick = now;
        if (dt > 0.0f && dt <= 1.5f) {
            ReadingStatsAddSeconds(win, dt);
        }
        return;
    }
    // v2 quick view (shift-hold): pause
    if (dm->viewportCropV2QuickToggled) {
        win->autoScroll.accum = 0;
        u64 now = GetTickCount64();
        float dt = (float)(now - win->autoScroll.lastScrollTick) / 1000.0f;
        win->autoScroll.lastScrollTick = now;
        if (dt > 0.0f && dt <= 1.5f) {
            ReadingStatsAddSeconds(win, dt);
        }
        return;
    }
    // Check canvas geometry validity
    if (dm->GetCanvasSize().dy <= 0) {
        win->autoScroll.lastScrollTick = GetTickCount64();
        ReadingStatsResetTick(win);
        return;
    }
    // End of document: the reading position reached the end of the continuous stream -> stop
    if (dm->IsAtDocumentEnd()) {
        win->autoScroll.active = false;
        win->autoScroll.autorollerMode = false;
        KillTimer(hwnd, kContinuousAutoScrollTimerID);
        InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
        UpdateToolbarEtaText(win, -1);
        SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
        // A5/A7 (release-audit): the end-stop must restore what the start applied — the
        // display-mode switch (saved-mode bookkeeping, stop-path mechanism) + the preview flag,
        // and the button label must follow the mode (the end-stop flips it to autoscroll).
        if (win->autoScroll.autorollerHadModeSwitch && win->ctrl) {
            win->ctrl->SetDisplayMode((DisplayMode)win->autoScroll.autorollerSavedMode);
            win->autoScroll.autorollerHadModeSwitch = false;
        }
        dm->autorollerPreviewActive = false;
        SetAutoScrollButtonLabelForMode(win);
        ReadingStatsFlush(true);
        LogInfo("[autoroller] reached end of document, stopping");
        return;
    }
    // Timer check
    if (win->autoScroll.timerMinutes > 0 && win->autoScroll.startTick > 0) {
        u64 elapsedMs = GetTickCount64() - win->autoScroll.startTick;
        if (elapsedMs >= (DWORD)win->autoScroll.timerMinutes * 60 * 1000) {
            logf("[as-exp] FIRE timerMinutes=%u thresholdMs=%llu startTick=%llu elapsedMs=%llu now=%llu\n",
                 win->autoScroll.timerMinutes, (unsigned long long)win->autoScroll.timerMinutes * 60ULL * 1000ULL,
                 (unsigned long long)win->autoScroll.startTick, (unsigned long long)elapsedMs,
                 (unsigned long long)GetTickCount64());
            win->autoScroll.active = false;
            win->autoScroll.autorollerMode = false;
            KillTimer(hwnd, kContinuousAutoScrollTimerID);
            InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
            UpdateToolbarEtaText(win, -1);
            SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
            // A5/A7 (release-audit): end-stop restore (see the pre-check end-stop above).
            if (win->autoScroll.autorollerHadModeSwitch && win->ctrl) {
                win->ctrl->SetDisplayMode((DisplayMode)win->autoScroll.autorollerSavedMode);
                win->autoScroll.autorollerHadModeSwitch = false;
            }
            dm->autorollerPreviewActive = false;
            SetAutoScrollButtonLabelForMode(win);
            MessageBeep(MB_OK);
            ShowTimerDoneOverlay(win);
            ReadingStatsFlush(true);
            return;
        }
    }
    // Time-based line advance
    u64 nowMs = GetTickCount64();
    float elapsedSec = (float)(nowMs - win->autoScroll.autorollerLastTick) / 1000.0f;
    win->autoScroll.autorollerLastTick = nowMs;
    if (elapsedSec < 0.0f || elapsedSec > 1.0f) {
        elapsedSec = 0.0f; // clock wraparound or timer starvation: skip, don't jump
    }
    ReadingStatsAddSeconds(win, elapsedSec);
    float pxPerSec = AutoScrollPxPerSec(win);
    win->autoScroll.autorollerLineSpeed = pxPerSec;       // keep the reported speed live (F7/F8 change it)
    int prevLineY = (int)win->autoScroll.autorollerLineY; // previous line position, for the repaint region
    // item 1b: direction multiplies the advance — +1 the line descends (forward), -1 it
    // ascends (reverse). One expression, both directions.
    win->autoScroll.autorollerLineY += win->autoScroll.autorollerDirection * pxPerSec * elapsedSec;
    int viewPortDy = dm->GetViewPort().dy;
    if (viewPortDy <= 0) {
        win->autoScroll.autorollerLastTick = GetTickCount64();
        return;
    }
    int& lastVpDy = win->autoScroll.autorollerLastVpDy;
    if (lastVpDy <= 0) {
        lastVpDy = viewPortDy; // adopt (hook restart / focus resume never inited it)
    } else if (viewPortDy != lastVpDy) {
        // Resize changed the viewport height: preserve the line's fraction instead of
        // letting a shrink masquerade as a cycle bottom (F1). Runs before the cycle
        // check; at stable dy this branch never fires.
        win->autoScroll.autorollerLineY *= (float)viewPortDy / (float)lastVpDy;
        lastVpDy = viewPortDy;
    }
    // Line reached the bottom: the cycle ends and the reading POSITION advances by exactly ONE
    // VIEWPORT HEIGHT (the same jump the autoscroll would have scrolled smoothly over that time),
    // so the content that was revealed above the line becomes the viewport content (the illusion).
    // item 1b: the forward boundary only fires in FORWARD mode — a reverse state sitting at
    // lineY==vpDy (right after a reverse wrap) must NOT re-cycle forward.
    if (win->autoScroll.autorollerDirection > 0 && win->autoScroll.autorollerLineY >= (float)viewPortDy) {
        win->autoScroll.autorollerLineY = 0.0f;
        win->autoScroll.autorollerCycleCount++;
        if (dm->IsAtDocumentEnd()) {
            // End of document: stop, no wrap
            win->autoScroll.active = false;
            win->autoScroll.autorollerMode = false;
            KillTimer(hwnd, kContinuousAutoScrollTimerID);
            InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
            UpdateToolbarEtaText(win, -1);
            SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
            // A5/A7 (release-audit): end-stop restore (see the pre-check end-stop above).
            if (win->autoScroll.autorollerHadModeSwitch && win->ctrl) {
                win->ctrl->SetDisplayMode((DisplayMode)win->autoScroll.autorollerSavedMode);
                win->autoScroll.autorollerHadModeSwitch = false;
            }
            dm->autorollerPreviewActive = false;
            SetAutoScrollButtonLabelForMode(win);
            ReadingStatsFlush(true);
            LogInfo("[autoroller] reached end of document, stopping");
            return;
        }
        win->MoveDocBy(
            0,
            AutorollerCycleStep(
                win)); // continuous layout: page turn or in-page scroll, one step (seam: item 4 shrinks by the lag O)
        LogInfo("[autoroller] cycle=%d posY=%d", win->autoScroll.autorollerCycleCount, dm->GetViewPort().y);
    }
    // Reverse boundary (item 1b): the line ASCENDED to the cycle start while reversing. If a
    // cycle advance is on the books AND the view can move back (the before/after MoveDocBy
    // compare — the same proven guard the wheel revert uses), the sequence MIRRORS the forward
    // cycle: the position goes back one step, the line wraps to the bottom and keeps ascending
    // (stable reverse). Otherwise (doc top: MoveDocBy clamps) PARK: lineY stays 0, silent —
    // a stop would kill the session on a momentary upward scroll and block wheel-down resume;
    // park is self-healing (any wheel-down resumes forward descent). Park falls through to the
    // normal ETA + band invalidate below (no log; the invalidate erases any stale preview sliver).
    if (win->autoScroll.autorollerDirection < 0 && win->autoScroll.autorollerLineY <= 0.0f) {
        win->autoScroll.autorollerLineY = 0.0f;
        if (win->autoScroll.autorollerCycleCount > 0) {
            int yBefore = dm->GetViewPort().y;
            win->MoveDocBy(0, -AutorollerCycleStep(win));
            if (dm->GetViewPort().y != yBefore) {
                win->autoScroll.autorollerCycleCount--;
                win->autoScroll.autorollerLineY = (float)viewPortDy;
                LogInfo("[autoroller] reverse cycle=%d posY=%d lineY=%d", win->autoScroll.autorollerCycleCount,
                        dm->GetViewPort().y, (int)win->autoScroll.autorollerLineY);
                // the wrap moved the view a full step + jumped the line to the bottom: full
                // repaint (mirror the wheel revert), then done for this tick
                InvalidateRect(win->hwndCanvas, nullptr, FALSE);
                RecalcAutorollerEta(win);
                return;
            }
        }
    }
    // Recompute ETA
    RecalcAutorollerEta(win);
    int remaining = win->autoScroll.etaMinutes;
    if (remaining < 1) {
        remaining = 1;
    }
    if (remaining != win->autoScroll.etaLastShown) {
        win->autoScroll.etaLastShown = remaining;
        UpdateToolbarEtaText(win, remaining);
    }
    // Pre-warm the tiles of every page in the next-viewport segment (the preview blits them)
    {
        Rect viewPortP = dm->GetViewPort(); // CLIENT band, same window as AutorollerContinuationGeom (F2)
        // phase2-anchor: pre-warm ALWAYS the FORWARD segment (the preview anchor is the forward
        // neighbor in BOTH directions). item 4: the segment starts at the blue lag row (vpDy - O
        // == the cycle step), so the overlap strip [vpDy-O, vpDy) is pre-warmed too; the segment
        // LENGTH stays a full viewport.
        Rect segmentP{0, AutorollerCycleStep(win), viewPortP.dx, viewPortP.dy};
        int vPageCount2 = dm->VirtualPageCount();
        for (int p = 1; p <= vPageCount2; p++) {
            PageInfo* pi = dm->GetPageInfo(p);
            if (pi && !pi->pageOnScreen.IsEmpty() && !pi->pageOnScreen.Intersect(segmentP).IsEmpty()) {
                USHORT tileRes = gRenderCache->GetTileRes(dm, p);
                // speculative + valid renderFinishedCb (RenderCache.cpp:750) so the worker does NOT drop
                // this off-screen page (RenderCache.cpp:1168); top tile only — cap is 2, tick re-asks
                // F2 probe observable (autoroller-f2f3 §8): kept on purpose (see the toggle prewarm).
                LogInfo("[autoroller] prewarm page=%d posY=%d", p, dm->GetViewPort().y);
                gRenderCache->RequestRenderingSpeculative(dm, p, TilePosition(tileRes, 0, 0), false, nullptr);
            }
        }
    }
    // Repaint: the line only moved in memory — without this invalidate the canvas
    // never shows the line or the continuation. Cover BOTH the previous and the new
    // line position (the cycle reset to 0 must erase the stale continuation above
    // the line and repaint plain page content there).
    {
        Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space
        int lineNow = (int)win->autoScroll.autorollerLineY;
        // #2 skip-repaint (perf): the timer fires 64-100x/s but at low speed the line's
        // INTEGER row is unchanged most ticks — the band on screen is then already correct.
        // Skip the invalidate ONLY when every band input is provably unchanged: the line row,
        // the viewport (scroll/cycle/resize), the anchor step (lag pref), direction, cycle
        // count, and the layout epoch (any Relayout: zoom/rotation/mode/trim/document).
        // Tile completions repaint on their own (PageVisibleNearby -> RepaintDisplay), so
        // they never depend on this invalidate. When in doubt: repaint.
        auto& as = win->autoScroll;
        const bool bandUnchanged =
            as.autorollerSkipValid && lineNow == prevLineY && viewPort.x == as.autorollerSkipVpX &&
            viewPort.y == as.autorollerSkipVpY && viewPort.dx == as.autorollerSkipVpDx &&
            viewPort.dy == as.autorollerSkipVpDy && AutorollerCycleStep(win) == as.autorollerSkipStep &&
            as.autorollerDirection == as.autorollerSkipDir && as.autorollerCycleCount == as.autorollerSkipCycles &&
            gPageLayoutEpoch == as.autorollerSkipEpoch;
        if (bandUnchanged) {
            return; // the band is already correct — no invalidate, no repaint
        }
        // invalidate the WHOLE band (not just the strip at the line): the preview repaints the
        // band every tick and the buffer flush uses the paint rect - a strip-only invalidation
        // leaves the upper band showing the stale placeholder forever
        int top = 0;
        // item 4: the invalidation band must also cover the blue lag line's row (vpDy - O),
        // else the line stays stale until the peru line descends past it
        int bottom = std::max(std::max(prevLineY, lineNow), AutorollerCycleStep(win)) + 4; // 2px pen + offset gap
        // followup-25 (d): with a lag O>0 the cycle step < vpDy, so the strip [step+4, vpDy) —
        // the overlap strip the next cycle re-shows at the band top — stayed outside the
        // invalidate and could go stale; extend the bottom to the viewport bottom whenever O>0
        // (step < vpDy is exactly "O>0" through the seam — no raw pref read here).
        if (AutorollerCycleStep(win) < viewPort.dy) {
            bottom = std::max(bottom, viewPort.dy);
        }
        RECT rc{0, top, viewPort.dx, bottom};
        InvalidateRect(win->hwndCanvas, &rc, FALSE);
        // refresh the #2 snapshot: this tick repainted, so the screen now matches these inputs
        as.autorollerSkipValid = true;
        as.autorollerSkipVpX = viewPort.x;
        as.autorollerSkipVpY = viewPort.y;
        as.autorollerSkipVpDx = viewPort.dx;
        as.autorollerSkipVpDy = viewPort.dy;
        as.autorollerSkipStep = AutorollerCycleStep(win);
        as.autorollerSkipDir = as.autorollerDirection;
        as.autorollerSkipCycles = as.autorollerCycleCount;
        as.autorollerSkipEpoch = gPageLayoutEpoch;
    }
}

// Compute the continuation geometry for the Autoroller, in CLIENT space (the space
// pageOnScreen uses: client row 0 is the viewport's top; viewPort.y is canvas posY).
// The continuation = the continuous-stream content ONE VIEWPORT AHEAD of the current reading
// position (viewPort.y + viewPort.dy) — the rest of the current page if it is taller than the
// viewport, otherwise the next page/column. It is drawn ANCHORED AT CLIENT ROW 0
// and clipped to the area ABOVE the descending line (A2: overlap from row 0 — no gap).
// We never call CvtToScreen on a non-displayed page: the continuation page is found by scanning
// the displayed pages' valid pageOnScreen rects for the first one reaching past aheadY.
// SPEC (user 2026-12-12, corrected): the continuation = the content of the NEXT VIEWPORT
// POSITION — the stream segment [viewPort.y + viewPort.dy, viewPort.y + 2*viewPort.dy) — rendered
// as if the viewport had jumped forward exactly one viewport height (the same jump the cycle
// advance does via MoveDocBy). The segment's FIRST pixel lands at client row 0;
// the band is clipped to the area ABOVE the line (A2: overlap from row 0). The segment can SPAN
// SEVERAL PAGES, so every page whose pageOnScreen intersects the segment contributes a part,
// anchored at anchoredY = pageRect.y - aheadY + viewPort.y (= pageRect.y - viewPort.dy, client
// space). In continuous mode every page is laid
// out (isShown), so pageOnScreen is valid for all pages — never CvtToScreen on a non-displayed page.
// Fills clipRect (area above the line, canvas-client) and parts (one per segment page).
bool AutorollerContinuationGeom(MainWindow* win, Rect& clipRect, Vec<AutorollerContPart>& parts) {
    auto dm = win->AsFixed();
    if (!dm) {
        return false;
    }
    Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space; viewPort.y = current reading position
    int lineY = (int)win->autoScroll.autorollerLineY;
    // A2 (release-audit): overlap-by-A — the band covers rows [0, lineY): the next-viewport
    // content is drawn from client row 0, OVERLAPPING the current viewport's top strip (no gap,
    // no text cut at the seam). item 4: the offset setting is LIVE again — it is the lag O that
    // shifts the segment start (aheadY below); the band itself stays [0, lineY).
    int avail = lineY;
    if (avail <= 0) {
        return false; // line at the top: nothing above it
    }
    // phase2-anchor (seam): the segment is ALWAYS the FORWARD one (the preview anchor is the
    // forward neighbor in BOTH directions). The anchoredY formula + window test below are
    // direction-agnostic — they just consume aheadY.
    // item 4: the start is the cycle step (vpDy - O): the preview shows exactly the content
    // the next advance lands on (the overlap strip [vpDy-O, vpDy) included).
    int aheadY = viewPort.y + AutorollerCycleStep(win);
    // NOTE: no canvasSize end-check here — in single-page mode the canvas is only one page
    // tall, so aheadY is always past it; the parts loop below yields 0 parts at the document
    // end (no page intersects the segment), which is the correct "no preview" signal.
    // The clip is in CLIENT space (the space pageOnScreen/anchored use): its TOP is row 0
    // (A2 overlap — the band covers from the viewport top) and its BOTTOM is exactly lineY
    // = the line's own client row (one origin — posY must not enter here).
    clipRect = {0, 0, viewPort.dx, avail};
    int curPage = dm->CurrentPageNo();
    bool tc2 = dm->IsViewportCropV2Active();
    float curColX = 0.0f;
    if (tc2) {
        dm->ColumnOffsetXForPage(curPage, &curColX);
    }
    int vPageCount = dm->VirtualPageCount();
    // Pages after the current one may NOT be laid out (single-page mode has no pageOnScreen for
    // them) — derive their rects from the FLOW geometry: the current page's rect + the page
    // heights (PageMediaBox, PAGE coords, trimmed when Trim on) * zoom + dm->pageSpacing (the
    // DPI-scaled inter-page gap). Never CvtToScreen on a non-displayed page.
    PageInfo* curPi = dm->GetPageInfo(curPage);
    if (!curPi || curPi->pageOnScreen.IsEmpty()) {
        return false; // the current page must be laid out (it is displayed)
    }
    Rect curRect = curPi->pageOnScreen; // CANVAS-CLIENT, valid
    float curZoom = dm->GetZoomReal(curPage);
    int flowY = curRect.Bottom() + (int)dm->pageSpacing.dy; // screen-space flow position of the next page
    // phase2-anchor: the segment is always the FORWARD one, so the walk below (curPage..end,
    // laid-out rects + flow-geometry derivation for non-laid-out pages) covers it in BOTH
    // directions — the old reverse back-segment scan (displayed pages above the viewport,
    // client [-vp.dy, 0)) existed only for the mirrored anchor and is deleted with it.
    for (int p = curPage; p <= vPageCount; p++) {
        Rect r;
        PageInfo* pi = dm->GetPageInfo(p);
        if (pi && !pi->pageOnScreen.IsEmpty()) {
            r = pi->pageOnScreen; // laid out (continuous mode lays out every page)
        } else {
            RectF mb = dm->PageMediaBox(p); // PAGE coords (trimmed when Trim on)
            int h = (int)(mb.dy * curZoom);
            r = {curRect.x, flowY, curRect.dx, h};
        }
        flowY = r.Bottom() + (int)dm->pageSpacing.dy;
        // anchor (CLIENT space): r is pageOnScreen (client); the part of the page at aheadY
        // (canvas) lands at client row 0, so anchoredY = r.y - aheadY + viewPort.y (the
        // viewPort.y terms cancel: anchoredY == r.y - viewPort.dy).
        int anchoredY = r.y - aheadY + viewPort.y;
        if (anchoredY + r.dy <= 0 || anchoredY >= viewPort.dy) {
            continue; // page outside the next-viewport segment (anchored window [0, viewPort.dy])
        }
        float colX = 0.0f;
        if (tc2) {
            float contColX = 0.0f;
            dm->ColumnOffsetXForPage(p, &contColX);
            float zoom = dm->GetZoomReal(p);
            colX = (contColX - curColX) * zoom; // TC2 column offset, device px
        }
        Rect anchored = {r.x + (int)colX, anchoredY, r.dx, r.dy};
        Rect isect = anchored.Intersect(clipRect);
        if (isect.IsEmpty()) {
            continue;
        }
        AutorollerContPart part;
        part.pageNo = p;
        part.anchored = anchored;
        part.draw = isect;
        part.pageCanvas = r;
        parts.Append(part);
    }
    return len(parts) > 0;
}

// Report the geometry for the test hook (the same numbers the paint uses)
void AutorollerGetGeometry(MainWindow* win, int& lineY, int& posY, int& vpDy, int& contTop, int& contBottom) {
    lineY = win ? (int)win->autoScroll.autorollerLineY : 0;
    auto dm = win ? win->AsFixed() : nullptr;
    if (!dm) {
        posY = vpDy = contTop = contBottom = 0;
        return;
    }
    Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT; viewPort.y = reading position
    posY = viewPort.y;
    vpDy = viewPort.dy;
    Rect clipRect;
    Vec<AutorollerContPart> parts;
    if (AutorollerContinuationGeom(win, clipRect, parts)) {
        contTop = clipRect.y;           // == 0 (client; A2 overlap: the band covers from row 0)
        contBottom = clipRect.Bottom(); // == lineY (client) == the line's own row (the render's cut edge)
    } else {
        contTop = contBottom = -1; // empty: nothing above the line
    }
}

void AutorollerWheelDelta(MainWindow* win, int wheelDelta) {
    if (!win || !win->autoScroll.autorollerMode || !win->autoScroll.active) {
        return;
    }
    auto dm = win->AsFixed();
    if (!dm) {
        return;
    }
    Rect vp = dm->GetViewPort();
    const int kPxPerNotch = 48;
    // item 3 (followup 134): FRACTIONAL notch accumulation — normal-scroll parity. Sub-notch
    // touchpad events (delta 10-60) accrue instead of each consuming a full 48px step; a notch
    // fires only once |accum| >= WHEEL_DELTA. Full notches (mouse wheel, arrows) behave exactly
    // as before. The residual |accum| < WHEEL_DELTA holds by construction after every call;
    // reset at autoroller start (no stale residual across sessions).
    win->autoScroll.autorollerWheelAccum += (float)wheelDelta;
    int notches = (int)(win->autoScroll.autorollerWheelAccum / WHEEL_DELTA); // trunc toward 0
    win->autoScroll.autorollerWheelAccum -= (float)(notches * WHEEL_DELTA);
    int prev = (int)win->autoScroll.autorollerLineY;
    // DIRECTION INTENT (item 1b): wheel-DOWN / arrow-down = FORWARD (resume the descent).
    // A lone sub-notch event sets no intent (notches==0) — intent only once a real notch
    // accrues. Mid-cycle wheel-up stays a pure scrub unless the scrub REACHES the top (below).
    if (notches < 0) {
        win->autoScroll.autorollerDirection = 1;
    }
    float y = win->autoScroll.autorollerLineY - (float)(notches * kPxPerNotch); // up (positive delta) = revert
    if (y < 0.0f) {
        y = 0.0f; // bounded at the cycle's start
    }
    if (y > (float)vp.dy) {
        y = (float)vp.dy;
    }
    // item 1c (followup 134): scrub-result WRAP trigger — replaces the old revert fast-path
    // (item 1), which required prev==0 AT EVENT TIME and lost the race against the live
    // WM_TIMER: the tick re-raised lineY between wheel-up events, pinning the line at the top
    // with a live timer (the user report). Fires on the SCRUB RESULT reaching the cycle top —
    // timer-independent. Wheel-up AT or scrubbed TO the top reverts the last advance:
    // viewport back one step, line to the BOTTOM, reverse sequence continues. Top-of-document
    // guard: if the view cannot move back (MoveDocBy clamps at 0), PARK at the top
    // (self-healing; wheel-down resumes forward).
    if (notches > 0 && y <= 0.0f) {
        if (win->autoScroll.autorollerCycleCount > 0) {
            // the stable reverse engages HERE — same placement as the old fast-path: inside the
            // cycleCount>0 guard. A doc-top PARK at cycleCount==0 must leave the direction
            // UNTOUCHED (+1) so the forward tick still advances the first cycle (mode-semantics
            // §11 timed out with direction=-1 set at the park).
            win->autoScroll.autorollerDirection = -1;
            int yBefore = dm->GetViewPort().y;
            win->MoveDocBy(0, -AutorollerCycleStep(win)); // seam: item 4 shrinks the step by the lag O
            if (dm->GetViewPort().y != yBefore) {
                win->autoScroll.autorollerCycleCount--;
                win->autoScroll.autorollerLineY = (float)vp.dy;
                // log tag stays "revert": mode-semantics §11 parses '[autoroller] revert' (the
                // file is outside this batch's write set)
                LogInfo("[autoroller] revert cycle=%d posY=%d lineY=%d", win->autoScroll.autorollerCycleCount,
                        dm->GetViewPort().y, (int)win->autoScroll.autorollerLineY);
                // the wrap moved the view a full viewport + jumped the line to the bottom: a
                // band invalidate is not enough (mirror the tick's cycle repaint)
                InvalidateRect(win->hwndCanvas, nullptr, FALSE);
                RecalcAutorollerEta(win);
                return;
            }
        }
        win->autoScroll.autorollerLineY = 0.0f; // doc-top PARK (wheel-down resumes forward)
        // fall through to the band invalidate with y == 0
    } else {
        win->autoScroll.autorollerLineY = y;
    }
    RECT rcClient{};
    GetClientRect(win->hwndCanvas, &rcClient);
    RECT rc{0, std::min(prev, (int)y), rcClient.right, std::max(prev, (int)y) + 4};
    InvalidateRect(win->hwndCanvas, &rc, FALSE);
}

// Paint the continuation content above the descending line, anchored at the viewport's top
// Request the preview tiles that are still missing, with the ANCHORED rect as the request's
// pageRect — the SAME rect the paint passes to GetTileOnScreen, so the worker's bitmap and the
// blit agree (RenderCache.h:246 Render(...)). Only missing tiles (Exists check = the throttle),
// at most 2 per pass (the speculative cap, RenderCache.cpp:841-852); later paints re-ask. The
// speculative request carries a valid renderFinishedCb (DisplayModel::RenderFinishedAsync), so
// the worker renders the off-screen page instead of dropping it (RenderCache.cpp:1168).
// ---- direct preview bitmaps (owned by the Autoroller) ----
// Sidesteps the tile cache, whose visibility guards drop/evict off-screen pages
// (RenderCache.cpp:1168 worker drop, :443-450 FreeNotVisible eviction, speculative cap).
// The preview pixmap is rendered with the ANCHORED rect and blitted directly by the paint.
struct AutorollerPreviewBmp {
    int pageNo = 0;
    Rect anchored{};
    float zoom = 0.0f;
    int rotation = 0;
    Pixmap* bmp = nullptr; // owned
    bool inFlight = false;
};
static Vec<AutorollerPreviewBmp> sPreviewBmps;
static CRITICAL_SECTION sPreviewLock;
static bool sPreviewLockInit = false;

static void AutorollerPreviewLock() {
    if (!sPreviewLockInit) {
        InitializeCriticalSection(&sPreviewLock);
        sPreviewLockInit = true;
    }
    EnterCriticalSection(&sPreviewLock);
}

// (the preview bitmap is rendered synchronously via the engine, so no render-thread callback
// is needed anymore; the function was removed)
static void AutorollerPreviewRenderFinishedUnused(PageRenderRequest* req) {
    LogInfo("[autoroller] preview cb page=%d bmp=%d %dx%d err=%d abort=%d userRect=%.1f,%.1f %.1fx%.1f",
            req ? req->pageNo : -1, req && req->bmp ? 1 : 0, req && req->bmp ? req->bmp->width : 0,
            req && req->bmp ? req->bmp->height : 0, req ? req->errorCode : -1, req ? (int)req->abort : -1,
            req ? req->pageRect.x : 0, req ? req->pageRect.y : 0, req ? req->pageRect.dx : 0,
            req ? req->pageRect.dy : 0);
    if (!req || req->abort || req->errorCode != 0 || !req->bmp) {
        return;
    }
    Pixmap* copy = ClonePixmap(req->bmp);
    if (!copy) {
        return;
    }
    AutorollerPreviewLock();
    int i2 = 0;
    for (i2 = 0; i2 < len(sPreviewBmps); i2++) {
        if (sPreviewBmps[i2].pageNo == req->pageNo) {
            break;
        }
    }
    if (i2 == len(sPreviewBmps)) {
        AutorollerPreviewBmp e;
        e.pageNo = req->pageNo;
        sPreviewBmps.Append(e);
        i2 = len(sPreviewBmps) - 1;
    }
    AutorollerPreviewBmp& e = sPreviewBmps[i2];
    e.inFlight = false;
    e.anchored = {(int)req->pageRect.x, (int)req->pageRect.y, (int)req->pageRect.dx, (int)req->pageRect.dy};
    e.zoom = req->zoom;
    e.rotation = req->rotation;
    FreePixmap(e.bmp);
    e.bmp = copy;
    LeaveCriticalSection(&sPreviewLock);
}

static void AutorollerFreePreviewBmps() {
    AutorollerPreviewLock();
    for (int k = 0; k < len(sPreviewBmps); k++) {
        FreePixmap(sPreviewBmps[k].bmp);
        sPreviewBmps[k].bmp = nullptr;
        sPreviewBmps[k].inFlight = false;
    }
    (void)&AutorollerPreviewRenderFinishedUnused; // referenced: kept for the async path
    LeaveCriticalSection(&sPreviewLock);
}

// UI thread: queue a direct render for every part whose bitmap is missing or stale
// (rect/zoom/rotation changed); at most one in-flight request per part.
static void AutorollerRequestPreviewBitmaps(DisplayModel* dm, Vec<AutorollerContPart>& parts) {
    if (!gRenderCache || !dm) {
        return;
    }
    int rotation = dm->GetRotation();
    for (int i = 0; i < len(parts); i++) {
        AutorollerContPart& part = parts[i];
        float zoom = dm->GetZoomReal(part.pageNo);
        if (zoom <= 0.0f) {
            continue;
        }
        AutorollerPreviewLock();
        int idx = -1;
        for (int k = 0; k < len(sPreviewBmps); k++) {
            if (sPreviewBmps[k].pageNo == part.pageNo) {
                idx = k;
                break;
            }
        }
        bool inFlight = idx >= 0 && sPreviewBmps[idx].inFlight;
        bool stale = idx < 0 || sPreviewBmps[idx].bmp == nullptr || sPreviewBmps[idx].anchored.x != part.anchored.x ||
                     sPreviewBmps[idx].anchored.y != part.anchored.y ||
                     sPreviewBmps[idx].anchored.dx != part.anchored.dx ||
                     sPreviewBmps[idx].anchored.dy != part.anchored.dy || sPreviewBmps[idx].zoom != zoom ||
                     sPreviewBmps[idx].rotation != rotation;
        if (idx >= 0 && stale && !sPreviewBmps[idx].inFlight) {
            sPreviewBmps[idx].inFlight = true;
        }
        LeaveCriticalSection(&sPreviewLock);
        if (!stale || inFlight) {
            continue;
        }
        // the render's pageRect is in PAGE USER SPACE (it goes into RenderPageArgs,
        // RenderCache.cpp:1184), NOT canvas-client: map the band's canvas rect back through the
        // page's real canvas rect + zoom into the page's media box (PAGE coords, trimmed when
        // Trim on — the same box the tile path uses via GetTileRectUser)
        // render the WHOLE page once (user space = the page's media box, PAGE coords, trimmed
        // when Trim on); the paint blits only the band sub-region of the cached bitmap
        RectF mb = dm->PageMediaBox(part.pageNo);
        RectF anchoredF = mb;
        LogInfo("[autoroller] preview render page=%d userRect=%.1f,%.1f %.1fx%.1f draw=%d,%d %dx%d", part.pageNo,
                anchoredF.x, anchoredF.y, anchoredF.dx, anchoredF.dy, part.draw.x, part.draw.y, part.draw.dx,
                part.draw.dy);
        // OPTION 3: the preview OWNS its bitmap — render DIRECTLY via the engine (Selection.cpp
        // precedent) and never touch the shared render cache (its Add can trip ReportIf(!hasSpace),
        // RenderCache.cpp:282). The engine returns a Native palette pixmap (hbmp-backed DIB) for
        // few-colour pages; convert it to 32bpp ONCE here (PixmapCopyAs32bppDIB BitBlts the palette
        // DIB into a 32bpp DIB), because BlitPixmapRegion reads Native as 32bpp and paints garbage.
        RenderPageArgs args(part.pageNo, zoom, rotation, &anchoredF, RenderTarget::View, nullptr);
        Pixmap* bmp = dm->GetEngine()->RenderPage(args);
        if (bmp && bmp->format == PixmapFormat::Native) {
            Pixmap* conv = PixmapCopyAs32bppDIB(bmp);
            LogInfo("[autoroller] convert page=%d hbmp=%d conv=%d", part.pageNo, bmp->hbmp ? 1 : 0, conv ? 1 : 0);
            if (conv) {
                FreePixmap(bmp);
                bmp = conv;
            }
        }
        LogInfo("[autoroller] render result page=%d bmp=%d %dx%d fmt=%d", part.pageNo, bmp ? 1 : 0,
                bmp ? bmp->width : 0, bmp ? bmp->height : 0, bmp ? (int)bmp->format : -1);
        if (bmp && bmp->data) {
            // DECISIVE DUMP: read the bitmap's OWN pixels (BGRA order) at a few points
            auto pxAt = [&](int x, int y) {
                u8* p = bmp->data + (size_t)y * bmp->stride + (size_t)x * PixmapBytesPerPixel(bmp->format);
                return fmt("%d,%d,%d", p[2], p[1], p[0]);
            };
            LogInfo(
                "[autoroller] bmp pixels fmt=%d data=%d stride=%d hbmp=%d %dx%d p(10,10)=%s p(300,300)=%s "
                "p(600,700)=%s",
                (int)bmp->format, bmp->data ? 1 : 0, bmp->stride, bmp->hbmp ? 1 : 0, bmp->width, bmp->height,
                pxAt(10, 10), pxAt(300, 300), pxAt(600, 700));
        }
        if (bmp) {
            AutorollerPreviewLock();
            int idx2 = 0;
            for (idx2 = 0; idx2 < len(sPreviewBmps); idx2++) {
                if (sPreviewBmps[idx2].pageNo == part.pageNo) {
                    break;
                }
            }
            if (idx2 == len(sPreviewBmps)) {
                AutorollerPreviewBmp e;
                e.pageNo = part.pageNo;
                sPreviewBmps.Append(e);
                idx2 = len(sPreviewBmps) - 1;
            }
            AutorollerPreviewBmp& e = sPreviewBmps[idx2];
            e.inFlight = false;
            e.anchored = part.anchored;
            e.zoom = zoom;
            e.rotation = rotation;
            FreePixmap(e.bmp);
            e.bmp = bmp;
            LeaveCriticalSection(&sPreviewLock);
        }
    }
}

// UI thread: the owned 32bpp bitmap for a part (borrowed; valid until the next free)
static Pixmap* AutorollerGetPreviewBmp(int pageNo, const Rect& anchored, float zoom, int rotation) {
    AutorollerPreviewLock();
    Pixmap* bmp = nullptr;
    for (int k = 0; k < len(sPreviewBmps); k++) {
        AutorollerPreviewBmp& e = sPreviewBmps[k];
        if (e.pageNo == pageNo && e.bmp && e.anchored.x == anchored.x && e.anchored.y == anchored.y &&
            e.anchored.dx == anchored.dx && e.anchored.dy == anchored.dy && e.zoom == zoom && e.rotation == rotation) {
            bmp = e.bmp;
            break;
        }
    }
    LeaveCriticalSection(&sPreviewLock);
    return bmp;
}

void AutorollerPaintContinuation(MainWindow* win, HDC hdc) {
    // item 3 G2: the trim-config pause keeps the line + band visible in place — draw while
    // active OR paused-by-trim (the state is frozen then; resume keeps lineY exactly)
    if (!win->autoScroll.autorollerMode || !(win->autoScroll.active || win->autoScroll.autoPausedByTrimConfig)) {
        return;
    }
    auto dm = win->AsFixed();
    if (!dm) {
        return;
    }
    Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space
    Rect clipRect;
    Vec<AutorollerContPart> parts;
    // the band content is painted by the normal DrawDocument with the shifted viewport
    // (Canvas.cpp OnPaintDocument); the old bitmap preview is disabled
    if (false && AutorollerContinuationGeom(win, clipRect, parts)) {
        AutorollerRequestPreviewBitmaps(dm, parts); // queue direct renders for missing/stale preview bitmaps
        int rotation = dm->GetRotation();
        for (int i = 0; i < len(parts); i++) {
            AutorollerContPart& part = parts[i];
            // blit the OWN 32bpp preview bitmap (converted at render time); the bitmap covers
            // the whole page, the band's sub-region in bitmap pixels = draw - anchored
            Pixmap* previewBmp =
                AutorollerGetPreviewBmp(part.pageNo, part.anchored, dm->GetZoomReal(part.pageNo), rotation);
            if (previewBmp) {
                Rect src{part.draw.x - part.anchored.x, part.draw.y - part.anchored.y, part.draw.dx, part.draw.dy};
                // the engine pixmap may be a bottom-up DIB: take the source from the mirrored
                // end so the band's TOP shows the page region's TOP (not the bottom margin)
                src.y = previewBmp->height - src.y - src.dy;
                LogInfo("[autoroller] preview blit page=%d bmp=%dx%d fmt=%d draw=%d,%d %dx%d src=%d,%d %dx%d",
                        part.pageNo, previewBmp->width, previewBmp->height, (int)previewBmp->format, part.draw.x,
                        part.draw.y, part.draw.dx, part.draw.dy, src.x, src.y, src.dx, src.dy);
                BlitPixmapRegion(previewBmp, hdc, part.draw, src);
                continue;
            }
            int contPage = part.pageNo;
            float zoom = dm->GetZoomReal(contPage);
            USHORT targetRes = gRenderCache->GetTileRes(dm, contPage);
            // Blit the continuation page's tiles. GetTileOnScreen is fed the page rect SHIFTED UP by
            // one viewport (contPageOnScreen), so the tile rects come out in the anchored space and the
            // content one viewport ahead lands at the viewport's top. Clip to the area above the line.

            for (USHORT res = 0; res <= targetRes; res++) {
                int tilesX = 1 << res;
                int tilesY = 1 << res;
                for (int tileY = 0; tileY < tilesY; tileY++) {
                    for (int tileX = 0; tileX < tilesX; tileX++) {
                        TilePosition tile(res, (USHORT)tileY, (USHORT)tileX);
                        Rect tileOnScreen = RenderCache::GetTileOnScreen(dm, contPage, rotation, zoom, tile,
                                                                         part.anchored, dm->marginTrimEnabled);
                        Rect isect = part.draw.Intersect(tileOnScreen);
                        if (isect.IsEmpty()) {
                            continue;
                        }
                        bool renderOutOfDateCue = false;
                        bool renderedReplacement = false;
                        int renderDelay = gRenderCache->PaintTile(hdc, isect, dm, contPage, tile, tileOnScreen, true,
                                                                  &renderOutOfDateCue, &renderedReplacement);
                        if (renderDelay != 0) {
                            // Tile not ready, will be filled in on next paint
                        }
                    }
                }
            }
        }
    }
    // Draw the descending line (2px). Color = peru (#CD853F) in BOTH themes (the owner's accepted
    // answer; the theme-edge and invert attempts were reverted as less visible). One named
    // constant, same pattern as the Page Hold frame in DisplayModel.cpp.
    // Geometry: this hdc is the screen-client paint DC (caller Canvas.cpp:5474, no translation;
    // paintViewPortOffsetY already restored to 0 at Canvas.cpp:5091), so the line's client row
    // is lineY. The geometry/test surface (AutorollerGetGeometry) reports the same client-space
    // rows (contBottom == lineY). The band overlaps from row 0 (A2: no gap, no seam cut).
    static const COLORREF kAutorollerLineColor = RGB(205, 133, 63); // peru #CD853F
    int lineY = (int)win->autoScroll.autorollerLineY;
    COLORREF lineColor = kAutorollerLineColor;
    HPEN hPen = CreatePen(PS_SOLID, 2, lineColor);
    HPEN hOldPen = (HPEN)SelectObject(hdc, hPen);
    MoveToEx(hdc, 0, lineY, nullptr);
    LineTo(hdc, viewPort.dx, lineY);
    SelectObject(hdc, hOldPen);
    DeleteObject(hPen);
    // item 4 (followup 134): the BLUE lag line at row (vpDy - O) == AutorollerCycleStep — it
    // marks the repeating strip [vpDy-O, vpDy): the bottom O pixels of the viewport re-appear
    // at the top next cycle. Painted ONLY while the Trim Config dialog is open
    // (trimConfigMode != 0) — the blue line is the trim-time handle for O (visibility + drag
    // are gated; O itself keeps APPLYING to the advance when trim is off — persisted pref,
    // read through AutorollerCycleStep). Same named-constant + 2px pen pattern as the peru
    // line, accepted in both themes (owner's precedent). Drag: Canvas.cpp OnMouseLeftButtonDown.
    if (win->trimConfigMode != 0) {
        static const COLORREF kAutorollerLagLineColor = RGB(0, 80, 220); // blue, both themes
        int lagRow = AutorollerCycleStep(win);
        HPEN hPenLag = CreatePen(PS_SOLID, 2, kAutorollerLagLineColor);
        HPEN hOldPenLag = (HPEN)SelectObject(hdc, hPenLag);
        MoveToEx(hdc, 0, lagRow, nullptr);
        LineTo(hdc, viewPort.dx, lagRow);
        SelectObject(hdc, hOldPenLag);
        DeleteObject(hPenLag);
    }
}

// Recompute ETA for Autoroller mode
void RecalcAutorollerEta(MainWindow* win) {
    if (!win->autoScroll.autorollerMode) {
        return;
    }
    auto dm = win->AsFixed();
    if (!dm) {
        return;
    }
    float pxPerSec = AutoScrollPxPerSec(win);
    // Position model: the remaining distance is the continuous content from the current reading
    // position (viewPort.y) plus the line progress (lineY) to the end of the document, in canvas px.
    Rect viewPort = dm->GetViewPort();     // CANVAS-CLIENT space; viewPort.y = reading position
    int canvasDy = dm->GetCanvasSize().dy; // CANVAS space total height
    if (canvasDy <= 0 || viewPort.dy <= 0) {
        win->autoScroll.etaMinutes = 0;
        return;
    }
    float remainingPx = (float)canvasDy - ((float)viewPort.y + win->autoScroll.autorollerLineY);
    if (remainingPx < 0.0f) {
        remainingPx = 0.0f;
    }

    if (remainingPx <= 0 || pxPerSec <= 0) {
        win->autoScroll.etaMinutes = 0;
    } else {
        // item 4: a cycle takes vpDy/pxPerSec seconds but covers only (vpDy - O) NEW pixels —
        // scale the rate by the cycle step so the ETA accounts for the lag (O=0 -> step == vpDy
        // -> scale 1 -> identical to before). step >= 1 (vpDy > 0 checked above; O clamped).
        int step = AutorollerCycleStep(win);
        float effectivePxPerSec = pxPerSec * (float)step / (float)viewPort.dy;
        float etaSec = effectivePxPerSec > 0.0f ? remainingPx / effectivePxPerSec : 0.0f;
        win->autoScroll.etaMinutes = etaSec > 0.0f ? (int)(etaSec / 60.0f) + 1 : 0; // round up, floor 1 min
    }
}

// --- end Autoroller feature ---