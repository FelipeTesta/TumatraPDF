/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

#include "base/Base.h"
#include "base/Dpi.h"
#include "base/Win.h"
#include "base/BitManip.h"

#include "Commands.h"
#include "ToolbarLayout.h"
#include "Toolbar.h"
#include "MainWindow.h"
#include "AutoScroll.h"
#include "Translations.h"
#include "Theme.h"

// Global design tokens instance
ToolbarTokens gToolbarTokens;

// --- shared design tokens (colors + fonts) ---
// True when the current theme is dark: decided from the window background
// luminance so it follows any theme (incl. custom ones), not a fixed list.
bool DsIsDarkTheme() {
    COLORREF bg = ThemeWindowBackgroundColor();
    int lum = (GetRValue(bg) * 299 + GetGValue(bg) * 587 + GetBValue(bg) * 114) / 1000;
    return lum < 128;
}

DsAccents DsAccentsGet() {
    DsAccents a{};
    if (DsIsDarkTheme()) {
        // dark theme: "strong" must be BRIGHTER than plain text, not darker —
        // these used to be swapped (text 130 / strong 60), which made the
        // reading-time values nearly invisible on a dark background (user
        // 2026-10-21: "tempos muito escuros, pouco legíveis")
        a.text = RGB(170, 170, 170);
        a.textStrong = RGB(232, 232, 232);
        a.textHot = RGB(120, 130, 140);
        a.silver = RGB(120, 130, 140);
        a.silverHi = RGB(198, 209, 215);
        a.today = RGB(255, 152, 0);            // harmonized with accentOrange (mid-luminance)
        a.flashcardActive = RGB(205, 133, 63); // Peru: warm, readable on dark pages
        a.cellEmpty = RGB(20, 20, 20);
        a.cellOutline = RGB(90, 90, 90);
        a.separator = RGB(200, 200, 200);
        a.axis = RGB(120, 120, 120);
        a.cellGrade[0] = RGB(120, 120, 120);
        a.cellGrade[1] = RGB(150, 150, 150);
        a.cellGrade[2] = RGB(190, 190, 190);
        a.cellGrade[3] = RGB(225, 225, 225);
        // peru/orange family (warm tones for gray-border months)
        a.cellGradePeru[0] = RGB(80, 50, 30);
        a.cellGradePeru[1] = RGB(120, 75, 40);
        a.cellGradePeru[2] = RGB(170, 110, 55);
        a.cellGradePeru[3] = RGB(210, 145, 75);

        // Theme-paired tokens (dark branch)
        a.bgSelToolbar = RGB(27, 29, 33);
        a.accentErrorSoft = RGB(239, 154, 154); // soft red for dark (paired with accentRed)
    } else {
        a.text = RGB(90, 90, 90);
        a.textStrong = RGB(30, 30, 30);
        a.textHot = RGB(90, 100, 120);
        a.silver = RGB(140, 150, 165);
        a.silverHi = RGB(90, 110, 140);
        a.today = RGB(255, 152, 0);            // harmonized with accentOrange (mid-luminance)
        a.flashcardActive = RGB(184, 115, 51); // Peru, deepened for white pages
        a.cellEmpty = RGB(235, 235, 235);
        a.cellOutline = RGB(205, 205, 205);
        a.separator = RGB(210, 210, 210);
        a.axis = RGB(150, 150, 150);
        a.cellGrade[0] = RGB(200, 200, 200);
        a.cellGrade[1] = RGB(175, 175, 175);
        a.cellGrade[2] = RGB(150, 150, 150);
        a.cellGrade[3] = RGB(120, 120, 120);
        // peru/orange family (deeper tones for white background)
        a.cellGradePeru[0] = RGB(200, 160, 120);
        a.cellGradePeru[1] = RGB(180, 130, 85);
        a.cellGradePeru[2] = RGB(160, 105, 55);
        a.cellGradePeru[3] = RGB(140, 85, 35);

        // Theme-paired tokens (light branch)
        a.bgSelToolbar = RGB(92, 96, 104);
        a.accentErrorSoft = RGB(239, 154, 154); // soft red for light (paired with accentRed)
    }

    // Mid-luminance THEME-AGNOSTIC tokens (same in both branches)
    a.accentBlue = RGB(33, 150, 243);
    a.accentGreen = RGB(67, 160, 71);
    a.accentOrange = RGB(255, 152, 0);
    a.accentRed = RGB(229, 57, 53);
    a.accentPurple = RGB(156, 39, 176);
    a.textMuted = RGB(158, 158, 158);
    a.highlightYellow = RGB(255, 241, 0);
    a.textOnAccent = RGB(255, 255, 255);

    return a;
}

const WCHAR* DsFontFamily() {
    return L"MS Shell Dlg";
}

float DsFontSizeLabel() {
    return 9.5f;
}

float DsFontSizeTitle() {
    return 11.0f;
}

// Slot specifications - declarative definition of all toolbar child windows.
// The timer trio (checkbox | "Timer:" | minutes edit) has its OWN TimerInfoId
// slot right after the Autoscroll trio (user 2026-12-12: "slot próprio na
// toolbar"): the slot reserves the width via TbSetButtonDx and wraps WITH the
// autoscroll group, so the controls always have room and follow row wraps.
const ToolbarSlotSpec gToolbarSlots[] = {
    {PageInfoId,
     "page",
     {
         {0, "Static", WS_CHILD | WS_VISIBLE, "", 0, false, 0},                                        // pageBg
         {0, "Static", WS_CHILD | WS_VISIBLE, "Page:", 0, false, 6},                                   // pageLabel
         {0, "Edit", ES_NUMBER | ES_AUTOHSCROLL | ES_RIGHT | WS_CHILD | WS_VISIBLE, "0", 0, false, 0}, // pageEdit
         {0, "Static", WS_CHILD | WS_VISIBLE, " / 999", 0, true, 6},                                   // pageTotal
     },
     4,
     4,
     18},
    {TimerInfoId,
     "timer",
     {
         {CmdAutoScrollTimerToggle, "Button", BS_CHECKBOX | WS_CHILD | WS_VISIBLE, "", 0, false, 18}, // timerCheck
         {0, "Static", WS_CHILD | WS_VISIBLE, "Timer:", 0, false, 40},                                // timerLabel
         {CmdAutoScrollTimerEdit, "Edit", ES_NUMBER | ES_AUTOHSCROLL | ES_CENTER | WS_CHILD | WS_VISIBLE, "8888", 0,
          true, 36}, // timerEdit
     },
     3,
     4,
     18},
};
const int gToolbarSlotCount = (int)dimof(gToolbarSlots);

// Main layout engine - single pass for ALL toolbar child windows
void LayoutToolbarChildWindows(MainWindow* win) {
    if (!win || !win->hwndToolbar) return;

    UpdateToolbarSlotWidths(win);
    PositionToolbarChildWindows(win);
    PositionFloatingLabels(win);
    HandleToolbarOverflow(win);
}

// Ensure all slots have correct width based on their children
void UpdateToolbarSlotWidths(MainWindow* win) {
    HWND hwndToolbar = win->hwndToolbar;
    if (!hwndToolbar) return;

    for (int i = 0; i < gToolbarSlotCount; i++) {
        const ToolbarSlotSpec& slot = gToolbarSlots[i];
        int neededWidth = 0;

        for (int j = 0; j < slot.childCount; j++) {
            const ToolbarChildSpec& child = slot.children[j];
            int childWidth = DpiScale(win->hwndFrame, child.minWidth);

            if (child.measureText && child.initialText) {
                // Find the child HWND to measure actual text
                HWND hwndChild = nullptr;
                if (child.ctrlId > 0) {
                    int buttons[4];
                    int n = GetToolbarButtonsByID(child.ctrlId, buttons);
                    if (n > 0) {
                        // Child windows are created with the same ctrlId as menu ID
                        // We need to find them differently - they're child windows of toolbar
                    }
                }
                // For now use fallback + padding
                childWidth = std::max(childWidth, DpiScale(win->hwndFrame, child.minWidth));
            }

            if (j == 0) {
                neededWidth += DpiScale(win->hwndFrame, slot.gapX); // left gap
            } else {
                neededWidth += DpiScale(win->hwndFrame, slot.gapX); // gap between children
            }
            neededWidth += childWidth;
        }
        if (slot.childCount > 0) {
            neededWidth += DpiScale(win->hwndFrame, slot.gapX); // right gap
        }

        // Apply minimum fallback
        int fallbackWidth = 0;
        if (slot.placeholderId == PageInfoId) fallbackWidth = DpiScale(win->hwndFrame, 150); // page box wider

        TbSetButtonDx(hwndToolbar, slot.placeholderId, std::max(neededWidth, fallbackWidth));
    }
}

// Position all child windows within their slots
void PositionToolbarChildWindows(MainWindow* win) {
    HWND hwndToolbar = win->hwndToolbar;
    if (!hwndToolbar) return;

    // D5 (user 2026-10-16: timer controls kept showing with home=on): the
    // anchor button below is HIDDEN in focused mode and TB_GETRECT fails for
    // hidden buttons (debug report res==0), so check BEFORE asking for the
    // rect. Hide the trio for as long as the overlay is up; the regular
    // layout passes re-show it once the anchor is back.
    if (win->showHomeOverlay) {
        for (HWND h : {win->autoScroll.hwndTimerCheck, win->autoScroll.hwndTimerLabel, win->autoScroll.hwndTimerEdit}) {
            if (h && IsWindowVisible(h)) {
                ShowWindow(h, SW_HIDE);
            }
        }
        return;
    }

    // Timer trio (checkbox | "Timer:" | minutes edit) in its DEDICATED
    // TimerInfoId slot (user 2026-12-12: decouple the timer from the Autoscroll
    // button). The slot's width is reserved by UpdateToolbarSlotWidths, and it
    // wraps WITH the autoscroll group (groupId 1), so the controls follow the
    // slot on every row wrap — never over the Autoscroll button.
    HWND hwndCheck = win->autoScroll.hwndTimerCheck;
    HWND hwndLabel = win->autoScroll.hwndTimerLabel;
    HWND hwndEdit = win->autoScroll.hwndTimerEdit;
    if (!hwndCheck || !hwndLabel || !hwndEdit) return;

    Rect anchor = TbGetRectForCmd(hwndToolbar, TimerInfoId);
    int gap = DpiScale(win->hwndFrame, gToolbarTokens.ctrlGapX);
    int ctrlH = DpiScale(win->hwndFrame, gToolbarTokens.ctrlH);

    // measure the three pieces from their actual text
    Size editSz = HwndMeasureText(hwndEdit, "8888");
    int editW = std::max(editSz.dx, DpiScale(win->hwndFrame, 20));
    Size labelSz = HwndMeasureText(hwndLabel, "Timer:");
    int trioDx = gap + ctrlH + gap + labelSz.dx + gap + editW;

    // no anchor (slot hidden / not created yet) or a slot narrower than the
    // trio -> hide; lay the trio left-to-right from the slot's left edge
    // otherwise. The anchor must be looked up BY COMMAND: TB_GETRECT takes an
    // index, and passing the command id used to return a rect from no button
    // at all, which is why the trio once sat outside its place and bled into
    // the row above (user 2026-10-21).
    int margin = DpiScale(win->hwndFrame, 4);
    // The slot must be wide enough for the trio: reserve the width here if the
    // slot-width pass hasn't sized it yet (TbSetButtonDx on the placeholder).
    if (!anchor.IsEmpty() && anchor.dx < trioDx + 2 * margin) {
        // extra ctrlH of slack: comctl re-derives the placeholder width on its
        // own layout passes and can shave the reservation, which would push the
        // minutes edit past the slot's right edge
        TbSetButtonDx(hwndToolbar, TimerInfoId, trioDx + 2 * margin + ctrlH);
        anchor = TbGetRectForCmd(hwndToolbar, TimerInfoId);
    }
    // trioDx already counts the leading gap, so this also guarantees the edit
    // control ends at least `margin` inside the slot's right edge
    bool show = !anchor.IsEmpty() && anchor.dx >= trioDx + margin;
    if (show) {
        int y = anchor.y + (anchor.dy - ctrlH) / 2;
        int x = anchor.x + gap;
        MoveWindow(hwndCheck, x, y, ctrlH, ctrlH, TRUE);
        x += ctrlH + gap;
        MoveWindow(hwndLabel, x, y, labelSz.dx, ctrlH, TRUE);
        x += labelSz.dx + gap;
        MoveWindow(hwndEdit, x, y, editW, ctrlH, TRUE);
    }
    for (HWND h : {hwndCheck, hwndLabel, hwndEdit}) {
        bool visible = IsWindowVisible(h) != FALSE;
        if (visible != show) {
            ShowWindow(h, show ? SW_SHOW : SW_HIDE);
        }
    }
}

// Position floating toolbar child labels (speed, timer) that float over the
// toolbar. The ETA label is no longer positioned here — it lives as a
// bottom-right overlay on the canvas (see PositionEtaOverlay in Toolbar.cpp).
void PositionFloatingLabels(MainWindow* win) {
    // Speed/timer labels are positioned by their toolbar slots in
    // PositionToolbarChildWindows; the ETA label is a canvas overlay now.
    (void)win;
}

// Create child windows for a slot if not already created
void CreateToolbarSlotChildren(MainWindow* win, const ToolbarSlotSpec& slot) {
    // This is called from Toolbar.cpp during toolbar creation
    // Actual creation logic remains in Toolbar.cpp for now
    // This function provides the spec for future unification
    (void)win;
    (void)slot;
}

// Measure text width for a child window
int MeasureChildTextWidth(MainWindow* win, HWND hwndChild, const char* fallbackText) {
    if (!hwndChild || !fallbackText) return 0;
    TempStr txt = HwndGetTextTemp(hwndChild);
    if (!txt) txt = fallbackText;
    Size size = HwndMeasureText(hwndChild, txt);
    return size.dx;
}

// Clamp/hide overflow for narrow windows
void HandleToolbarOverflow(MainWindow* win) {
    // All-or-nothing timer-trio visibility is now decided in
    // PositionToolbarChildWindows (anchored to the CmdAutoScrollToggle button);
    // the old slot-width-based progressive hiding read the TimerInfoId
    // separator rect, which goes empty at wrap points. Keep the call site in
    // LayoutToolbarChildWindows for future overflow rules.
    (void)win;
}
