/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

#include <cmath>

#include "base/Base.h"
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

static void ShowTimerDoneOverlay(MainWindow* win) {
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

// Toggle Autoroller mode on/off
void AutorollerToggle(MainWindow* win) {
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
    // Mutually exclusive with autoscroll
    if (win->autoScroll.active && !win->autoScroll.autorollerMode) {
        // Autoscroll is running in autoscroll mode; stop it first
        AutoScrollToggle(win);
    }
    win->autoScroll.autorollerMode = !win->autoScroll.autorollerMode;
    win->autoScroll.active = win->autoScroll.autorollerMode;
    // A manual toggle overrides the focus-pause state
    win->autoScroll.autoPausedByFocus = false;
    win->autoScroll.autoPausedByTrimConfig = false;
    if (win->autoScroll.active) {
        // Page Hold overrides the start request
        if (win->autoScroll.autoPausedByHold) {
            win->autoScroll.active = false;
            win->autoScroll.autorollerMode = false;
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
            // Continuation = the document content ONE VIEWPORT AHEAD of the current reading
            // position (continuous layout, same as autoscroll). Its draw rect is computed from
            // the position in AutorollerContinuationGeom — never CvtToScreen on a non-displayed page.
            // Pre-warm the tiles of the page one viewport ahead.
            {
                Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space; viewPort.y = reading position
                int aheadY = viewPort.y + viewPort.dy;
                int vPageCount = dm->VirtualPageCount();
                for (int p = 1; p <= vPageCount; p++) {
                    PageInfo* pi = dm->GetPageInfo(p);
                    if (pi && pi->isShown && pi->pageOnScreen.Bottom() > aheadY) {
                        gRenderCache->RequestRenderingSpeculativeTile(dm, p);
                        break;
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
        KillTimer(win->hwndCanvas, kContinuousAutoScrollTimerID);
        InvalidateRect(win->hwndCanvas, nullptr, FALSE); // stop: erase the line + continuation
        UpdateToolbarEtaText(win, -1);
        ReadingStatsFlush(true);
        LogInfo("[autoroller] stop");
    }
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, win->autoScroll.active);
    UpdateToolbarSpeedLabel(win);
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
    win->autoScroll.autorollerLineY += pxPerSec * elapsedSec;
    int viewPortDy = dm->GetViewPort().dy;
    // Line reached the bottom: the cycle ends and the reading POSITION advances by exactly ONE
    // VIEWPORT HEIGHT (the same jump the autoscroll would have scrolled smoothly over that time),
    // so the content that was revealed above the line becomes the viewport content (the illusion).
    if (win->autoScroll.autorollerLineY >= (float)viewPortDy) {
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
            ReadingStatsFlush(true);
            LogInfo("[autoroller] reached end of document, stopping");
            return;
        }
        win->MoveDocBy(0, viewPortDy); // continuous layout: page turn or in-page scroll, one viewport
        LogInfo("[autoroller] cycle=%d posY=%d", win->autoScroll.autorollerCycleCount, dm->GetViewPort().y);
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
    // Repaint: the line only moved in memory — without this invalidate the canvas
    // never shows the line or the continuation. Cover BOTH the previous and the new
    // line position (the cycle reset to 0 must erase the stale continuation above
    // the line and repaint plain page content there).
    {
        Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space
        int lineNow = (int)win->autoScroll.autorollerLineY;
        int top = std::min(prevLineY, lineNow);
        int bottom = std::max(prevLineY, lineNow) + 4; // 2px pen + offset gap
        RECT rc{viewPort.x, viewPort.y + top, viewPort.x + viewPort.dx, viewPort.y + bottom};
        InvalidateRect(win->hwndCanvas, &rc, FALSE);
    }
}

// Compute the continuation geometry for the Autoroller, in canvas-client space (the same space
// pageOnScreen uses: the visible viewport is the viewPort rect, its top = viewPort.y).
// The continuation = the continuous-stream content ONE VIEWPORT AHEAD of the current reading
// position (viewPort.y + viewPort.dy) — the rest of the current page if it is taller than the
// viewport, otherwise the next page/column. It is drawn ANCHORED AT THE VIEWPORT'S TOP
// (viewPort.y) and clipped to the area ABOVE the descending line, minus the offset gap.
// We never call CvtToScreen on a non-displayed page: the continuation page is found by scanning
// the displayed pages' valid pageOnScreen rects for the first one reaching past aheadY.
static bool AutorollerContinuationGeom(MainWindow* win, Rect& drawRect, Rect& anchoredPageOnScreen, int& contPageNo) {
    auto dm = win->AsFixed();
    if (!dm) {
        return false;
    }
    Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space; viewPort.y = current reading position
    int lineY = (int)win->autoScroll.autorollerLineY;
    int offset = gGlobalPrefs->autorollerContinuationOffset;
    int avail = lineY - offset;
    if (avail <= 0) {
        return false; // line at the top: nothing above it
    }
    int aheadY = viewPort.y + viewPort.dy; // canvas-client y where the one-viewport-ahead content starts
    int vPageCount = dm->VirtualPageCount();
    PageInfo* contPi = nullptr;
    int foundPage = 0;
    for (int p = 1; p <= vPageCount; p++) {
        PageInfo* pi = dm->GetPageInfo(p);
        if (pi && pi->isShown && pi->pageOnScreen.Bottom() > aheadY) {
            contPi = pi;
            foundPage = p;
            break;
        }
    }
    if (!contPi) {
        return false; // no content one viewport ahead (end of document)
    }
    Rect pageRect = contPi->pageOnScreen; // CANVAS-CLIENT, valid rect of a displayed page
    float zoom = dm->GetZoomReal(foundPage);
    // TC2: column offset between the current page and the continuation page, in device px
    float colX = 0.0f;
    int curPage = dm->CurrentPageNo();
    if (dm->IsViewportCropV2Active()) {
        float curColX, contColX;
        dm->ColumnOffsetXForPage(curPage, &curColX);
        dm->ColumnOffsetXForPage(foundPage, &contColX);
        colX = (contColX - curColX) * zoom;
    }
    // Anchor at the viewport top: shift the page's rect UP by one viewport height, so the content
    // at aheadY lands exactly at viewPort.y (the viewport's top in canvas-client space). If the page
    // starts after aheadY (inter-page gap), clamp the anchor to the viewport top so the continuation's
    // first line sits at the very top (the user's step2/step3).
    int anchoredY = std::min(pageRect.y - viewPort.dy, viewPort.y);
    Rect anchored = {pageRect.x + (int)colX, anchoredY, pageRect.dx, pageRect.dy};
    // Clip to the area above the line (minus the offset gap)
    Rect above = {viewPort.x, viewPort.y, viewPort.dx, avail};
    Rect isect = anchored.Intersect(above);
    if (isect.IsEmpty()) {
        return false;
    }
    drawRect = isect;
    anchoredPageOnScreen = anchored;
    contPageNo = foundPage;
    return true;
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
    Rect drawRect, anchored;
    int contPage = 0;
    if (AutorollerContinuationGeom(win, drawRect, anchored, contPage)) {
        contTop = drawRect.y;
        contBottom = drawRect.Bottom();
    } else {
        contTop = contBottom = -1; // empty: nothing above the line
    }
}

// Paint the continuation content above the descending line, anchored at the viewport's top
void AutorollerPaintContinuation(MainWindow* win, HDC hdc) {
    if (!win->autoScroll.autorollerMode || !win->autoScroll.active) {
        return;
    }
    auto dm = win->AsFixed();
    if (!dm) {
        return;
    }
    Rect viewPort = dm->GetViewPort(); // CANVAS-CLIENT space
    Rect drawRect, contPageOnScreen;
    int contPage = 0;
    bool hasCont = AutorollerContinuationGeom(win, drawRect, contPageOnScreen, contPage);
    if (hasCont) {
        int rotation = dm->GetRotation();
        float zoom = dm->GetZoomReal(contPage);
        USHORT targetRes = gRenderCache->GetTileRes(dm, contPage);
        USHORT maxRes = gRenderCache->GetMaxTileRes(dm, contPage, rotation);
        maxRes = std::max(maxRes, targetRes);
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
                                                                     contPageOnScreen, dm->marginTrimEnabled);
                    Rect isect = drawRect.Intersect(tileOnScreen);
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
    // Draw the descending line (2px)
    int lineY = (int)win->autoScroll.autorollerLineY;
    COLORREF lineColor = ThemeWindowTextColor();
    HPEN hPen = CreatePen(PS_SOLID, 2, lineColor);
    HPEN hOldPen = (HPEN)SelectObject(hdc, hPen);
    MoveToEx(hdc, viewPort.x, viewPort.y + lineY, nullptr);
    LineTo(hdc, viewPort.x + viewPort.dx, viewPort.y + lineY);
    SelectObject(hdc, hOldPen);
    DeleteObject(hPen);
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
        float etaSec = remainingPx / pxPerSec;
        win->autoScroll.etaMinutes = (int)(etaSec / 60.0f) + 1; // round up, floor 1 min
    }
}

// --- end Autoroller feature ---