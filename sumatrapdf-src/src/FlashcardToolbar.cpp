/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/Win.h"
#include "base/Dpi.h"
#include "base/File.h"
#include <shobjidl.h>
#include "Commands.h"
#include "Settings.h"
#include "GlobalPrefs.h"
#include "Translations.h"
#include "resource.h"
#include "DocController.h"
#include "TreeModel.h"
#include "Annotation.h"
#include "EngineBase.h"
extern "C" {
#include <mupdf/pdf.h>
}
#include "EngineMupdf.h"
#include "base/GuessFileType.h"
#include "EngineAll.h"
#include "DisplayModel.h"
#include "SumatraPDF.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "Toolbar.h"
#include "SvgIcons.h"
#include "ToolbarLayout.h"
#include "Theme.h"
#include "Darkmodelib.h"
#include "AppSettings.h"
#include "Flashcard.h"
#include "FlashcardToolbar.h"
#include "ProfileData.h"

// Forward declarations — these are defined in other translation units
bool SetToolbarBandToRowHeight(HWND hwndToolbar);
void ToolbarRewrapAfterSizing(MainWindow* win, HWND hwndToolbar, bool force);

// Flashcard secondary toolbar (study controls).
// Created when flashcard mode is toggled on.
// Pattern follows Arch Tools secondary toolbar (Toolbar2).

// ---- study timer trio (checkbox + "Timer:" + minutes edit) ----------------
// The trio lives INSIDE the Study button's rect, copying the autoscroll
// format (CreateTimerControls / PositionToolbarChildWindows, Toolbar.cpp):
// the button is widened by leading spaces in its label, the three controls
// are children of the toolbar positioned over the button's left part, and
// the custom-draw POSTPAINT (FlashcardReBarSubclassProc) draws the real
// label centered in the remaining right part (user sketch: "| [] timer -
// Study |"). BS_CHECKBOX (not BS_AUTOCHECKBOX): the command handler owns the
// state (R6-left lesson — keyboard/palette invocation stays in sync).

// subclass ids for the flashcard-specific rebar/toolbar layers (the generic
// ones use 0)
constexpr UINT_PTR kFcRebarSubclassId = 0x4652;   // 'FR'
constexpr UINT_PTR kFcToolbarSubclassId = 0x4653; // 'FS'

// Width the trio occupies inside the Study button
// (gap|checkbox|gap|"Timer:"|gap|edit), measured from the toolbar's font —
// control-independent, so it can run at button-build time.
static int FlashcardMeasureTimerTrioDx(MainWindow* /*win*/, HWND hwndToolbar) {
    const int gap = DpiScale(hwndToolbar, gToolbarTokens.ctrlGapX);
    const int ctrlH = DpiScale(hwndToolbar, gToolbarTokens.ctrlH);
    Size lbl = HwndMeasureText(hwndToolbar, "Timer:");
    Size edit = HwndMeasureText(hwndToolbar, "8888");
    int editW = std::max(edit.dx, DpiScale(hwndToolbar, 20));
    return gap + ctrlH + gap + lbl.dx + gap + editW;
}

// Lay the trio out inside the Study button (copy of the autoscroll trio
// layout): measure the pieces, hide the group when the anchor is missing or
// too narrow, else place checkbox | label | edit left-to-right from the
// button's left edge.
static void FlashcardPositionTimerTrio(MainWindow* win) {
    HWND hwndToolbar = win->flashcard.hwndToolbarFlashcard;
    HWND hwndCheck = win->flashcard.hwndStudyTimerCheck;
    HWND hwndLabel = win->flashcard.hwndStudyTimerLabel;
    HWND hwndEdit = win->flashcard.hwndStudyTimerEdit;
    if (!hwndToolbar || !hwndCheck || !hwndLabel || !hwndEdit) {
        return;
    }
    Rect anchor = TbGetRectForCmd(hwndToolbar, CmdFlashcardStudy);
    int gap = DpiScale(hwndToolbar, gToolbarTokens.ctrlGapX);
    int ctrlH = DpiScale(hwndToolbar, gToolbarTokens.ctrlH);
    Size editSz = HwndMeasureText(hwndEdit, "8888");
    int editW = std::max(editSz.dx, DpiScale(hwndToolbar, 20));
    Size labelSz = HwndMeasureText(hwndLabel, "Timer:");
    int trioDx = gap + ctrlH + gap + labelSz.dx + gap + editW;
    int margin = DpiScale(hwndToolbar, 4);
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
    // one-shot witness for the E2E probe: in-proc geometry of anchor + trio
    // (cross-process TB_GET* queries are unreliable — marshalling)
    static bool logged = false;
    if (!logged) {
        logged = true;
        RECT rcChk{}, rcLbl{}, rcEdt{};
        GetWindowRect(hwndCheck, &rcChk);
        GetWindowRect(hwndLabel, &rcLbl);
        GetWindowRect(hwndEdit, &rcEdt);
        MapWindowPoints(HWND_DESKTOP, hwndToolbar, (LPPOINT)&rcChk, 2);
        MapWindowPoints(HWND_DESKTOP, hwndToolbar, (LPPOINT)&rcLbl, 2);
        MapWindowPoints(HWND_DESKTOP, hwndToolbar, (LPPOINT)&rcEdt, 2);
        logf("[fc] trio: anchor=(%d,%d %dx%d) trioDx=%d show=%d\n", anchor.x, anchor.y, anchor.dx, anchor.dy, trioDx,
             show ? 1 : 0);
        logf("[fc] trio: check=(%d,%d %dx%d) label=(%d,%d %dx%d) edit=(%d,%d %dx%d) [toolbar-client]\n", rcChk.left,
             rcChk.top, rcChk.right - rcChk.left, rcChk.bottom - rcChk.top, rcLbl.left, rcLbl.top,
             rcLbl.right - rcLbl.left, rcLbl.bottom - rcLbl.top, rcEdt.left, rcEdt.top, rcEdt.right - rcEdt.left,
             rcEdt.bottom - rcEdt.top);
    }
    for (HWND h : {hwndCheck, hwndLabel, hwndEdit}) {
        bool visible = IsWindowVisible(h) != FALSE;
        if (visible != show) {
            ShowWindow(h, show ? SW_SHOW : SW_HIDE);
        }
    }
}

// Rebar-side custom draw for the flashcard toolbar: themed text colors, bold
// for checked toggles, and the labels re-drawn CENTERED (horizontally AND
// vertically — design-system rule) in the POSTPAINT, the way the main
// toolbar does in ReBarWndProc (which only serves win->hwndToolbar). The
// Study label is drawn in the space right of the trio (its leading spaces
// only widen the button). This subclass runs FIRST (installed after the
// generic ones) and consumes ONLY the flashcard toolbar's NM_CUSTOMDRAW;
// everything else falls through to ReBarWndProc / dmlib.
static LRESULT CALLBACK FlashcardReBarSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                                   UINT_PTR uIdSubclass, DWORD_PTR /*dwRefData*/) {
    // themed band background (copy of ReBarWndProc's erase, which the main
    // toolbar chain installs — the flashcard rebar has no ReBarWndProc)
    if (WM_ERASEBKGND == uMsg && ThemeColorizeControls()) {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, ThemeWindowTextColor());
        COLORREF bgCol = ThemeControlBackgroundColor();
        SetBkColor(hdc, bgCol);
        auto* bgBrush = CreateSolidBrush(bgCol);
        HdcFillRect(hdc, HwndClientRect(hWnd), bgBrush);
        DeleteObject(bgBrush);
        return 1;
    }
    if (WM_NOTIFY == uMsg) {
        NMHDR* hdr = (NMHDR*)lParam;
        MainWindow* win = FindMainWindowByHwnd(hWnd);
        if (win && hdr && hdr->code == NM_CUSTOMDRAW && hdr->hwndFrom == win->flashcard.hwndToolbarFlashcard) {
            auto* custDraw = (NMTBCUSTOMDRAW*)lParam;
            switch (custDraw->nmcd.dwDrawStage) {
                case CDDS_PREPAINT:
                    return CDRF_NOTIFYITEMDRAW;
                case CDDS_ITEMPREPAINT: {
                    auto col = ThemeWindowTextColor();
                    UINT itemState = custDraw->nmcd.uItemState;
                    if (itemState & (CDIS_DISABLED | CDIS_GRAYED)) {
                        col = ThemeWindowTextDisabledColor();
                    }
                    HWND hwndToolbar = custDraw->nmcd.hdr.hwndFrom;
                    // toolbar custom draw puts the COMMAND id in dwItemSpec
                    // (toolbars are the documented exception — NOT the index),
                    // so query BY COMMAND and never pass dwItemSpec as an index
                    int btnCmd = (int)custDraw->nmcd.dwItemSpec;
                    bool isTextBtn = false;
                    TBBUTTONINFOW bi1{};
                    bi1.cbSize = sizeof(bi1);
                    bi1.dwMask = TBIF_COMMAND | TBIF_STYLE | TBIF_TEXT;
                    WCHAR tbuf1[256]{};
                    bi1.pszText = tbuf1;
                    bi1.cchText = dimof(tbuf1);
                    // raw query: the TbGetButtonInfo wrapper asserts on res<0,
                    // but comctl can answer -1 for separators/placeholder ids —
                    // log it once and fall back to defaults
                    int res1 = (int)SendMessageW(hwndToolbar, TB_GETBUTTONINFOW, btnCmd, (LPARAM)&bi1);
                    if (res1 < 0) {
                        static bool gLoggedFcBtnInfoFail = false;
                        if (!gLoggedFcBtnInfoFail) {
                            gLoggedFcBtnInfoFail = true;
                            logf("[fc] customdraw: TB_GETBUTTONINFOW failed cmd=%d count=%d state=%d\n", btnCmd,
                                 (int)SendMessageW(hwndToolbar, TB_BUTTONCOUNT, 0, 0), (int)custDraw->nmcd.uItemState);
                        }
                    } else {
                        // ALL text buttons get POSTPAINT (checked included):
                        // comctl's classic checked render paints a WHITE face
                        // (theme stripped) — the wipe in POSTPAINT replaces it
                        // with the theme bg + bold label + underline
                        if ((bi1.fsStyle & BTNS_SHOWTEXT) && tbuf1[0]) {
                            isTextBtn = true;
                        }
                    }
                    custDraw->clrText = col;
                    SetTextColor(custDraw->nmcd.hdc, col);
                    return isTextBtn ? CDRF_NEWFONT | CDRF_NOTIFYPOSTPAINT : CDRF_NEWFONT;
                }
                case CDDS_ITEMPOSTPAINT: {
                    HWND hwndToolbar = custDraw->nmcd.hdr.hwndFrom;
                    // dwItemSpec = command id (see ITEMPREPAINT) — resolve the
                    // real index only for TB_GETITEMRECT, which is index-based
                    int cmd = (int)custDraw->nmcd.dwItemSpec;
                    TBBUTTONINFOW bi2{};
                    bi2.cbSize = sizeof(bi2);
                    bi2.dwMask = TBIF_STYLE | TBIF_TEXT | TBIF_COMMAND;
                    WCHAR txtBuf[256]{};
                    bi2.pszText = txtBuf;
                    bi2.cchText = dimof(txtBuf);
                    int res2 = (int)SendMessageW(hwndToolbar, TB_GETBUTTONINFOW, cmd, (LPARAM)&bi2);
                    if (res2 < 0 || !(bi2.fsStyle & BTNS_SHOWTEXT) || !txtBuf[0]) {
                        return CDRF_DODEFAULT;
                    }
                    int idx = (int)SendMessageW(hwndToolbar, TB_COMMANDTOINDEX, cmd, 0);
                    RECT rcBtn{};
                    if (idx < 0) {
                        return CDRF_DODEFAULT; // cmd not in this toolbar
                    }
                    SendMessageW(hwndToolbar, TB_GETITEMRECT, idx, (LPARAM)&rcBtn);
                    // text-only buttons get comctl's own label draw (LIST
                    // style, ellipsized) UNDER this re-draw — wipe it first
                    // (full rect: the padded Study label centers on the whole
                    // button and extends left of the trio-shifted text rect),
                    // else the user sees two overlapping labels
                    {
                        UINT st = custDraw->nmcd.uItemState;
                        COLORREF bg = (st & CDIS_HOT) ? ThemeHotBackgroundColor() : ThemeControlBackgroundColor();
                        HBRUSH bgBr = CreateSolidBrush(bg);
                        FillRect(custDraw->nmcd.hdc, &rcBtn, bgBr);
                        DeleteObject(bgBr);
                        // comctl may reset the DC between draw stages — set the
                        // label color explicitly (disabled-aware)
                        SetTextColor(custDraw->nmcd.hdc, (st & (CDIS_DISABLED | CDIS_GRAYED))
                                                             ? ThemeWindowTextDisabledColor()
                                                             : ThemeWindowTextColor());
                    }
                    WCHAR* txt = txtBuf;
                    // labels carry leading spaces that reserve width (pad for
                    // the normal buttons, the timer trio for Study) — draw only
                    // the real label
                    while (*txt == L' ') {
                        txt++;
                    }
                    if (bi2.idCommand == CmdFlashcardStudy) {
                        // the trio sits on the button's left: keep the label
                        // inside the remaining right part so it can't slide
                        // under the edit box
                        MainWindow* win2 = FindMainWindowByHwnd(hWnd);
                        if (win2) {
                            rcBtn.left += FlashcardMeasureTimerTrioDx(win2, hwndToolbar);
                        }
                    }
                    // checked buttons draw their label BOLD (the classic
                    // checked face was wiped above — bg + underline carry the
                    // state now)
                    bool checkedBtn =
                        bi2.idCommand > 0 && SendMessageW(hwndToolbar, TB_ISBUTTONCHECKED, bi2.idCommand, 0);
                    HFONT fnt = checkedBtn ? GetAppTreeFontEx(hwndToolbar, true, false)
                                           : (HFONT)SendMessageW(hwndToolbar, WM_GETFONT, 0, 0);
                    HGDIOBJ oldF = SelectObject(custDraw->nmcd.hdc, fnt);
                    SetBkMode(custDraw->nmcd.hdc, TRANSPARENT);
                    DrawTextW(custDraw->nmcd.hdc, txt, -1, &rcBtn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(custDraw->nmcd.hdc, oldF);
                    return CDRF_DODEFAULT;
                }
                default:
                    break;
            }
            return CDRF_DODEFAULT;
        }
        // not our notification → next in the subclass chain
        return DefSubclassProc(hWnd, uMsg, wParam, lParam);
    }
    // re-lay the trio inside the Study button whenever the rebar — and with it
    // the band, the toolbar and the button rects — changes
    if (WM_SIZE == uMsg) {
        LRESULT res = DefSubclassProc(hWnd, uMsg, wParam, lParam);
        MainWindow* win = FindMainWindowByHwnd(hWnd);
        if (win && win->flashcard.hwndToolbarFlashcard && !win->isBeingClosed) {
            FlashcardPositionTimerTrio(win);
            // The flashcard toolbar is NOT subclassed with WndProcToolbar, so
            // nothing else re-fits the band when the toolbar wraps on a narrow
            // window: do it here (same helper as the main toolbar — writes only
            // RBBIM_CHILDSIZE), then grow the rebar WINDOW itself so the taller
            // band is not clipped; RelayoutFrame re-sizes the rebar from the
            // toolbar client height only on its next pass, so schedule one.
            HWND hwndFcTb = win->flashcard.hwndToolbarFlashcard;
            if (SetToolbarBandToRowHeight(hwndFcTb)) {
                REBARBANDINFOW rbi{};
                rbi.cbSize = sizeof(rbi);
                rbi.fMask = RBBIM_CHILDSIZE;
                if (SendMessageW(hWnd, RB_GETBANDINFO, 0, (LPARAM)&rbi)) {
                    Rect rcWin = HwndWindowRect(hWnd);
                    int chrome = rcWin.dy - HwndClientRect(hWnd).dy;
                    int needDy = (int)rbi.cyChild + chrome;
                    if (needDy > rcWin.dy) {
                        SetWindowPos(hWnd, nullptr, 0, 0, rcWin.dx, needDy, SWP_NOZORDER | SWP_NOMOVE);
                    }
                }
                win->uiState.layout = {}; // force the deferred relayout (see WM_SIZE)
                if (!IsInRelayoutFrame()) {
                    ScheduleUiUpdate(win, kUiRelayout);
                }
            }
        }
        return res;
    }
    if (WM_NCDESTROY == uMsg) {
        RemoveWindowSubclass(hWnd, FlashcardReBarSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

// Toolbar-side layer (the flashcard toolbar's ONLY subclass — WndProcToolbar
// is deliberately NOT in its chain). Covers what the generic chain gave the
// other toolbars: themed WM_CTLCOLOR for the trio controls, a deterministic
// ON underline under checked buttons, and trio repositioning on resize.
// TRAP (s36-ax): never install a subclass on top of a toolbar whose base proc
// is WndProcToolbar — its fallthrough is CallWindowProc(DefWndProcToolbar),
// a GLOBAL captured proc, so an extra subclass layer re-dispatches the chain
// head and recurses until the stack dies (hang). Here the base is comctl's
// original ToolbarWndProc, so DefSubclassProc lands there directly.
static LRESULT CALLBACK FlashcardToolbarSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uIdSubclass,
                                                     DWORD_PTR /*dwRefData*/) {
    if (WM_CTLCOLORSTATIC == msg || WM_CTLCOLOREDIT == msg || WM_CTLCOLORBTN == msg) {
        MainWindow* win = FindMainWindowByHwnd(hwnd);
        if (!win) {
            return DefSubclassProc(hwnd, msg, wp, lp);
        }
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, ThemeWindowTextColor());
        SetBkMode(hdc, TRANSPARENT);
        return (LRESULT)win->brControlBgColor;
    }
    // deterministic ON indicator: let the toolbar paint, then underline every
    // TBSTATE_CHECKED button (plain GetDC draw, not clipped to the update
    // region — same trick as the main toolbar's WndProcToolbar)
    if (WM_PAINT == msg) {
        LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        HDC hdc = GetDC(hwnd);
        if (hdc) {
            HBRUSH br = CreateSolidBrush(ThemeWindowTextColor());
            int count = (int)SendMessageW(hwnd, TB_BUTTONCOUNT, 0, 0);
            for (int i = 0; i < count; i++) {
                TBBUTTONINFOW bi{};
                bi.cbSize = sizeof(bi);
                bi.dwMask = TBIF_BYINDEX | TBIF_STATE;
                if (TbGetButtonInfo(hwnd, i, &bi) >= 0) {
                    if (bi.fsState & TBSTATE_CHECKED) {
                        RECT rc{};
                        if (SendMessageW(hwnd, TB_GETITEMRECT, i, (LPARAM)&rc)) {
                            RECT rcLine = {rc.left + 2, rc.bottom - 3, rc.right - 2, rc.bottom};
                            FillRect(hdc, &rcLine, br);
                        }
                    }
                }
            }
            DeleteObject(br);
            ReleaseDC(hwnd, hdc);
        }
        return res;
    }
    if (WM_SIZE == msg) {
        LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        MainWindow* win = FindMainWindowByHwnd(hwnd);
        if (win && win->flashcard.hwndToolbarFlashcard == hwnd && !win->isBeingClosed) {
            FlashcardPositionTimerTrio(win);
        }
        return res;
    }
    if (WM_NCDESTROY == msg) {
        RemoveWindowSubclass(hwnd, FlashcardToolbarSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// Create the session-timer controls (checkbox + "Timer:" label + minutes
// edit) as children of the flashcard toolbar, laid out INSIDE the Study
// button (autoscroll trio format). Positions are finalized by
// FlashcardPositionTimerTrio.
void FlashcardCreateStudyTimerControls(MainWindow* win) {
    if (win->flashcard.hwndStudyTimerCheck) {
        return; // already created
    }
    HWND hwndToolbar = win->flashcard.hwndToolbarFlashcard;
    if (!hwndToolbar) {
        return;
    }
    Rect r = TbGetRectForCmd(hwndToolbar, CmdFlashcardStudy);
    HFONT font = (HFONT)SendMessageW(hwndToolbar, WM_GETFONT, 0, 0);
    if (!font) {
        font = GetDefaultGuiFontOfSize(GetAppFontSize(win->hwndFrame));
    }
    auto* h = GetModuleHandle(nullptr);

    const int ctrlGapX = DpiScale(hwndToolbar, gToolbarTokens.ctrlGapX);
    const int ctrlH = DpiScale(hwndToolbar, gToolbarTokens.ctrlH);
    const int labelW = DpiScale(hwndToolbar, 40);

    // Checkbox: left-aligned inside the Study button, vertically centered
    win->flashcard.hwndStudyTimerCheck = CreateWindowExW(
        0, L"Button", L"", BS_CHECKBOX | WS_CHILD | WS_VISIBLE, r.x + ctrlGapX, r.y + (r.dy - ctrlH) / 2, ctrlH, ctrlH,
        hwndToolbar, (HMENU)(INT_PTR)CmdFlashcardStudyTimerToggle, h, nullptr);

    // Static "Timer:" label: right of the checkbox
    win->flashcard.hwndStudyTimerLabel =
        CreateWindowExW(0, WC_STATICW, L"Timer:", SS_CENTER | WS_CHILD | WS_VISIBLE, r.x + ctrlGapX + ctrlH + ctrlGapX,
                        r.y, labelW, r.dy, hwndToolbar, nullptr, h, nullptr);

    // Minutes edit: right of the label, into the remaining button width
    int editX = r.x + ctrlGapX + ctrlH + 2 * ctrlGapX + labelW;
    int editW = std::max(r.dx - (editX - r.x) - ctrlGapX, 20);
    win->flashcard.hwndStudyTimerEdit = CreateWindowExW(
        0, WC_EDITW, L"30", ES_NUMBER | ES_AUTOHSCROLL | ES_CENTER | WS_CHILD | WS_VISIBLE, editX,
        r.y + (r.dy - ctrlH) / 2, editW, ctrlH, hwndToolbar, (HMENU)(INT_PTR)CmdFlashcardStudyTimerEdit, h, nullptr);

    SetWindowFont(win->flashcard.hwndStudyTimerCheck, font, FALSE);
    SetWindowFont(win->flashcard.hwndStudyTimerLabel, font, FALSE);
    SetWindowFont(win->flashcard.hwndStudyTimerEdit, font, FALSE);

    // Initialize from state
    CheckDlgButton(hwndToolbar, CmdFlashcardStudyTimerToggle,
                   win->flashcard.studyTimerEnabled ? BST_CHECKED : BST_UNCHECKED);
    SetWindowTextW(win->flashcard.hwndStudyTimerEdit, ToWStrTemp(fmt("%u", win->flashcard.studyTimerMinutesSetting)).s);

    FlashcardPositionTimerTrio(win);
}

void FlashcardToolbarCreate(MainWindow* win) {
    if (win->flashcard.hwndToolbarFlashcard) {
        return; // already created
    }
    logf("[fc] FlashcardToolbarCreate - creating secondary toolbar\n");
    HINSTANCE hinst = GetModuleHandle(nullptr);
    HWND hwndParent = win->hwndFrame;

    // Create the rebar that hosts the flashcard toolbar below the main toolbar
    DWORD style = WS_CHILD | WS_CLIPCHILDREN | RBS_VARHEIGHT | CCS_NODIVIDER | CCS_NOPARENTALIGN;
    if (IsCurrentThemeDefault()) {
        style |= WS_BORDER | RBS_BANDBORDERS;
    }
    DWORD exStyle = WS_EX_TOOLWINDOW;
    HWND hwndRebar = CreateWindowExW(exStyle, REBARCLASSNAME, nullptr, style, 0, 0, 0, 0, hwndParent,
                                     (HMENU)IDC_FLASHCARD_REBAR, hinst, nullptr);

    REBARINFO rbi{};
    rbi.cbSize = sizeof(REBARINFO);
    rbi.fMask = 0;
    rbi.himl = (HIMAGELIST) nullptr;
    SendMessageW(hwndRebar, RB_SETBARINFO, 0, (LPARAM)&rbi);

    // Create the flashcard toolbar inside the rebar
    style = WS_CHILD | WS_CLIPSIBLINGS | TBSTYLE_TOOLTIPS | TBSTYLE_FLAT | TBSTYLE_LIST | CCS_NODIVIDER |
            CCS_NOPARENTALIGN | TBSTYLE_WRAPABLE;
    exStyle = 0;
    bool isRtl = (GetWindowLong(hwndParent, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
    if (isRtl) exStyle |= WS_EX_LAYOUTRTL;
    HWND hwndToolbar = CreateWindowExW(exStyle, TOOLBARCLASSNAME, nullptr, style, 0, 0, 0, 0, hwndRebar,
                                       (HMENU)IDC_FLASHCARD_TOOLBAR, hinst, nullptr);
    TbSetButtonStructSize(hwndToolbar, sizeofi(TBBUTTON));

    // ---- theming + subclassing, ALL inline (no shared theme helper) ----
    // s36-ax traps that forced this layout (all reproduced empirically):
    //  - SetWindowTheme(toolbar, L"", L"") AFTER TbAddButtons invalidates
    //    comctl's per-button layout: TB_GETITEMRECT returns FALSE (debug
    //    assert kills the creation), and a second strip after the buttons
    //    paints the band blank with no buttons (white bar, only the trio);
    //  - A shared theme helper run BEFORE TbAddButtons makes TB_ADDBUTTONS
    //    itself fail (regardless of iBitmap);
    //  - That shared helper's WndProcToolbar (base proc via SetWindowLongPtr)
    //    must NOT be wrapped with a SetWindowSubclass layer — its
    //    CallWindowProc(DefWndProcToolbar) fallthrough re-dispatches the chain
    //    head and recurses forever (hang).
    // So: strip the theme HERE (the only strip, before buttons), theme the
    // rebar directly, and use the flashcard's OWN subclass pair (see
    // FlashcardReBarSubclassProc / FlashcardToolbarSubclassProc).
    SetWindowTheme(hwndToolbar, L"", L"");
    if (!IsCurrentThemeDefault()) {
        SendMessageW(hwndRebar, RB_SETBKCOLOR, 0, ThemeControlBackgroundColor());
    }
    if (UseDarkModeLib()) {
        dmlib::setWindowNotifyCustomDrawSubclass(hwndRebar);
    }
    // flashcard layers: centered-label custom draw + themed erase + trio
    // repositioning on the rebar; themed control colors + checked underline +
    // trio repositioning on the toolbar
    SetWindowSubclass(hwndRebar, FlashcardReBarSubclassProc, kFcRebarSubclassId, 0);
    SetWindowSubclass(hwndToolbar, FlashcardToolbarSubclassProc, kFcToolbarSubclassId, 0);

    // comctl centers a button's own text under TBSTYLE_EX_MIXEDBUTTONS, so the
    // POSTPAINT centered re-draw lands on the same spot instead of ghosting
    // over a left-aligned draw (same combo as the main toolbar)
    DWORD tbEx = TbGetExtendedStyle(hwndToolbar);
    tbEx |= TBSTYLE_EX_MIXEDBUTTONS;
    TbSetExtendedStyle(hwndToolbar, tbEx);

    // The Study button hosts the timer trio INSIDE its rect (autoscroll
    // format). comctl re-derives a BTNS_AUTOSIZE button's width from its
    // label on every layout pass, so leading spaces are the width mechanism:
    // they must cover the trio plus slack (a space is much narrower than an
    // 'n' — derive the real space width from two measured strings).
    int spaceDx = HwndMeasureText(hwndToolbar, "n n").dx - HwndMeasureText(hwndToolbar, "nn").dx;
    int trioDx = FlashcardMeasureTimerTrioDx(win, hwndToolbar);
    int slack = DpiScale(hwndParent, 24);
    int nStudySpaces = spaceDx > 0 ? (trioDx + slack + spaceDx - 1) / spaceDx + 1 : 0;

    // Add study-control buttons (text-only, no icons)
    struct ToolbarButtonInfo2 {
        int cmdId;
        Str toolTip;
    };
    static ToolbarButtonInfo2 gFlashcardToolbarButtons[] = {
        {0, StrL("Cards: 0/0/0 | ")}, // card count display (button index 0, idCommand=0 = no action)
        {CmdFlashcardStudy, _TRN("Study")},
        {CmdFlashcardFocus, _TRN("Focus")},
        {CmdFlashcardReveal, _TRN("Reveal")},
        {0, StrL("Ranking:")},        // display button for the Ranking group
        {CmdFlashcardStars1, _TRN("★")},   // 1 star
        {CmdFlashcardStars2, _TRN("★★")},  // 2 stars
        {CmdFlashcardStars3, _TRN("★★★")}, // 3 stars
        {CmdFlashcardBack, _TRN("Back")},
        {CmdFlashcardNext, _TRN("Next")},
        {CmdFlashcardDeleteActive, _TRN("Delete")},
        {CmdFlashcardOrderOptions, _TRN("Order")},
        {CmdFlashcardLista, _TRN("List")},
        {CmdFlashcardFilter, _TRN("Filter")},
        {CmdFlashcardImport, _TRN("Import")},
        {CmdFlashcardSession, _TRN("Session")},
        {CmdFlashcardConfig, _TRN("Settings")},
    };
    constexpr int kFlashcardToolbarButtonsCount = dimof(gFlashcardToolbarButtons);

    TBBUTTON tbButtons[kFlashcardToolbarButtonsCount];
    for (int i = 0; i < kFlashcardToolbarButtonsCount; i++) {
        const ToolbarButtonInfo2& bi = gFlashcardToolbarButtons[i];
        TBBUTTON b{};
        b.idCommand = bi.cmdId;
        // I_IMAGENONE via TbIcon::Text: these are text-only buttons and the
        // toolbar has no image list. iBitmap=0 asked comctl for image index 0
        // of a nonexistent list — tolerated while the comctl theme was still
        // active, but TB_ADDBUTTONS starts failing once SetWindowTheme(L"")
        // strips it (s36-ax).
        b.iBitmap = (int)TbIcon::Text;
        b.fsState = TBSTATE_ENABLED;
        b.fsStyle = BTNS_BUTTON | BTNS_SHOWTEXT | BTNS_AUTOSIZE;
        Str s = trans::GetTranslation(bi.toolTip);
        if (bi.cmdId == CmdFlashcardStudy && nStudySpaces > 0) {
            // widen the Study button to host the trio: leading spaces (trimmed
            // by the POSTPAINT draw, which shifts the real label right)
            WCHAR* lbl = CWStrTemp(s);
            int lblLen = lstrlenW(lbl);
            WCHAR* buf = AllocArrayTemp<WCHAR>(nStudySpaces + lblLen + 1);
            for (int k = 0; k < nStudySpaces; k++) {
                buf[k] = L' ';
            }
            memcpy(buf + nStudySpaces, lbl, lblLen * sizeof(WCHAR));
            buf[nStudySpaces + lblLen] = 0;
            b.iString = (INT_PTR)buf;
        } else {
            b.iString = (INT_PTR)CWStrTemp(s);
        }
        tbButtons[i] = b;
    }
    TbAddButtons(hwndToolbar, kFlashcardToolbarButtonsCount, tbButtons);

    // Use the same icon/button size as the main toolbar
    int iconSize = DpiScale(hwndParent, gGlobalPrefs->toolbarSize);
    iconSize = RoundUp(iconSize, 4);
    TbSetBitmapSize(hwndToolbar, Size(iconSize, iconSize));
    TbSetButtonSize(hwndToolbar, Size(iconSize, iconSize));

    // comctl derives BTNS_SHOWTEXT widths from the label, and the derivation
    // clips longer labels once the font/DPI differ from the insert-time
    // measurement ("Settings" -> "Sett..."). Pin the measured width (label +
    // pad) like the main/Arch/Edit toolbars do.
    PostAddTextButtonSizing(win, hwndToolbar);

    Rect rc = TbGetItemRect(hwndToolbar, 0);

    ShowWindow(hwndToolbar, SW_SHOW);

    REBARBANDINFOW rbBand{};
    rbBand.cbSize = sizeof(REBARBANDINFOW);
    rbBand.fMask = RBBIM_STYLE | RBBIM_CHILD | RBBIM_CHILDSIZE;
    // same wrap-on-narrow intent as the main toolbar; the band starts at one
    // row and FlashcardReBarSubclassProc WM_SIZE grows it via
    // SetToolbarBandToRowHeight whenever the toolbar wraps (the flashcard
    // toolbar is NOT subclassed with WndProcToolbar, so the main toolbar's
    // WM_SIZE path never runs for it)
    rbBand.fStyle = RBBS_FIXEDSIZE | RBBS_VARIABLEHEIGHT;
    if (IsAppThemed() && IsCurrentThemeDefault()) {
        rbBand.fStyle |= RBBS_CHILDEDGE;
    }
    rbBand.hbmBack = nullptr;
    rbBand.lpText = (WCHAR*)L"Flashcard Toolbar"; // NOLINT
    rbBand.hwndChild = hwndToolbar;
    // one button minimum, not the whole row, so the toolbar can narrow and wrap
    rbBand.cxMinChild = rc.dx;
    rbBand.cyMinChild = rc.dy + (2 * rc.y);
    rbBand.cx = 0;
    SendMessageW(hwndRebar, RB_INSERTBAND, (WPARAM)-1, (LPARAM)&rbBand);

    // Size rebar to frame width but only toolbar height initially (v1.0.12 pattern).
    // This ensures WRAPABLE toolbar sees correct width at button-add time.
    {
        Rect rcFrame = HwndClientRect(hwndParent);
        SetWindowPos(hwndRebar, nullptr, 0, 0, rcFrame.dx, rc.dy + (2 * rc.y), SWP_NOZORDER | SWP_NOMOVE);
        // Toolbar receives WM_SIZE and wraps naturally; the band height follows
        // in FlashcardReBarSubclassProc WM_SIZE via SetToolbarBandToRowHeight.
    }

    ShowWindow(hwndRebar, SW_SHOW);

    win->flashcard.hwndReBarFlashcard = hwndRebar;
    win->flashcard.hwndToolbarFlashcard = hwndToolbar;

    // (rebar-side theming + subclasses were installed right after the toolbar
    // was created, BEFORE TbAddButtons — see above)

    // Create study timer controls (checkbox + label + minutes edit) inside the
    // Study button — MUST come after the assignments above: the function
    // reads win->flashcard.hwndToolbarFlashcard as its parent
    FlashcardCreateStudyTimerControls(win);

    logf("[fc] FlashcardToolbarCreate - toolbar created with %d buttons\n", kFlashcardToolbarButtonsCount);

    // Update the card count label
    FlashcardToolbarUpdateCount(win);

    logf("[fc] FlashcardToolbarCreate: created secondary toolbar\n");
}

void FlashcardToolbarDestroy(MainWindow* win) {
    logf("[fc] FlashcardToolbarDestroy - destroying secondary toolbar\n");
    if (!win->flashcard.hwndToolbarFlashcard) {
        return;
    }
    DestroyWindow(win->flashcard.hwndToolbarFlashcard);
    win->flashcard.hwndToolbarFlashcard = nullptr;
    DestroyWindow(win->flashcard.hwndReBarFlashcard);
    win->flashcard.hwndReBarFlashcard = nullptr;
    // Timer trio dies with the toolbar (children); drop the stale pointers
    win->flashcard.hwndStudyTimerCheck = nullptr;
    win->flashcard.hwndStudyTimerLabel = nullptr;
    win->flashcard.hwndStudyTimerEdit = nullptr;

    logf("[fc] FlashcardToolbarDestroy - done\n");
    logf("[fc] FlashcardToolbarDestroy: destroyed secondary toolbar\n");
}

// Update the flashcard toolbar card count label: "Cards: {total}/{new}/{due} | "
// Reflects the study scope: current document only, or (global session mode)
// the sum over every PDF tab of THIS window.
void FlashcardToolbarUpdateCount(MainWindow* win) {
    if (!win->flashcard.hwndToolbarFlashcard) {
        return;
    }
    int total = 0;
    int newCount = 0;
    int dueCount = 0;
    i64 now = (i64)time(nullptr) * 1000;
    auto countTab = [&](WindowTab* tab) {
        for (int i = 0; i < len(tab->flashcard.cards); i++) {
            const Flashcard& card = tab->flashcard.cards[i];
            total++;
            // Binary search in sorted states
            int foundIdx = FlashcardStateFindIdx(tab->flashcard.studyDoc.states, card.key, nullptr);
            if (foundIdx >= 0) {
                const FlashcardStudyState& s = tab->flashcard.studyDoc.states[foundIdx].state;
                if (s.rating == 0) {
                    newCount++;
                } else if (s.nextReviewAt <= now) {
                    dueCount++;
                }
            } else {
                newCount++;
            }
        }
    };
    if (win->flashcard.crossDocSession) {
        auto tabs = win->Tabs();
        for (WindowTab* tab : tabs) {
            if (FlashcardEnsureTabCards(tab)) {
                countTab(tab);
            }
        }
    } else {
        WindowTab* tab = win->CurrentTab();
        if (tab && FlashcardEnsureTabCards(tab)) {
            countTab(tab);
        }
    }
    TempStr text = fmt("Cards: %d/%d/%d | ", total, newCount, dueCount);
    TBBUTTONINFOW bi{};
    bi.cbSize = sizeof(TBBUTTONINFOW);
    bi.dwMask = TBIF_TEXT;
    bi.pszText = (WCHAR*)CWStrTemp(ToWStrTemp(Str(text)));
    SendMessageW(win->flashcard.hwndToolbarFlashcard, TB_SETBUTTONINFOW, 0, (LPARAM)&bi);
    // the count button's width change reflows the row: keep the trio inside
    // the (moved) Study button
    FlashcardPositionTimerTrio(win);
}

// Reflect study/reveal state on the toolbar buttons (checked = active).
void FlashcardToolbarUpdateState(MainWindow* win) {
    if (!win->flashcard.hwndToolbarFlashcard) {
        return;
    }
    HWND hwnd = win->flashcard.hwndToolbarFlashcard;

    // Study button: disabled (state 0) when Lista panel is OPEN; when studyMode is true keep ENABLED+CHECKED
    bool listaOpen = win->flashcard.hwndListaBox && win->uiState.fcListVisible;
    WPARAM studyState;
    if (listaOpen && !win->flashcard.studyMode) {
        studyState = 0; // disabled
    } else if (win->flashcard.studyMode) {
        studyState = TBSTATE_ENABLED | TBSTATE_CHECKED;
    } else {
        studyState = TBSTATE_ENABLED;
    }
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardStudy, MAKELONG(studyState, 0));

    WPARAM revealState = win->flashcard.revealMode ? (TBSTATE_ENABLED | TBSTATE_CHECKED) : TBSTATE_ENABLED;
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardReveal, MAKELONG(revealState, 0));

    // Focus button: enabled when study mode is active (has a current card to center)
    bool hasFocusCard = win->flashcard.studyMode && win->flashcard.currentCardIdx >= 0 &&
                        win->flashcard.currentCardIdx < len(win->flashcard.studyOrder);
    WPARAM focusState = hasFocusCard ? TBSTATE_ENABLED : 0;
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardFocus, MAKELONG(focusState, 0));

    // Next button: only meaningful in study mode with a card after the current
    // one (state 0 = grayed out)
    bool hasNext = win->flashcard.studyMode && win->flashcard.currentCardIdx + 1 < len(win->flashcard.studyOrder);
    WPARAM nextState = hasNext ? TBSTATE_ENABLED : 0;
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardNext, MAKELONG(nextState, 0));

    // Delete button: enabled when study-valid (existing) OR list-active card exists
    bool canDeleteStudy = win->flashcard.studyMode && win->flashcard.currentCardIdx >= 0 &&
                          win->flashcard.currentCardIdx < len(win->flashcard.studyOrder);
    WindowTab* curTab = win->CurrentTab();
    bool canDeleteList = win->flashcard.activeListCardTab == curTab && win->flashcard.activeListCardIdx >= 0 &&
                         win->flashcard.activeListCardIdx < len(curTab->flashcard.cards);
    WPARAM deleteState = (canDeleteStudy || canDeleteList) ? TBSTATE_ENABLED : 0;
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardDeleteActive, MAKELONG(deleteState, 0));

    // Filter button: checked when the current tab has an ACTIVE page filter
    // (enabled + non-empty expression)
    WindowTab* tab = win->CurrentTab();
    bool filterActive = tab && tab->flashcard.filterEnabled && tab->flashcard.filterExpr;
    WPARAM filterState = filterActive ? (TBSTATE_ENABLED | TBSTATE_CHECKED) : TBSTATE_ENABLED;
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardFilter, MAKELONG(filterState, 0));

    // Lista button: disabled (state 0) when studyMode is ON; else ENABLED (+CHECKED when panel open)
    WPARAM listaState;
    if (win->flashcard.studyMode) {
        listaState = 0; // disabled
    } else if (listaOpen) {
        listaState = TBSTATE_ENABLED | TBSTATE_CHECKED;
    } else {
        listaState = TBSTATE_ENABLED;
    }
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardLista, MAKELONG(listaState, 0));

    // Ranking buttons (Stars 1/2/3): checked state reflects the active card's level.
    // Active card comes from study mode (currentCardIdx) OR List selection (activeListCardIdx).
    // Enabled only when a valid active card exists.
    int activeCardLevel = 2; // default
    bool hasActiveCard = false;
    if (win->flashcard.studyMode && win->flashcard.currentCardIdx >= 0 &&
        win->flashcard.currentCardIdx < len(win->flashcard.studyOrder)) {
        FlashcardQueueEntry e = win->flashcard.studyOrder[win->flashcard.currentCardIdx];
        if (e.tab && e.cardIdx >= 0 && e.cardIdx < len(e.tab->flashcard.cards)) {
            activeCardLevel = e.tab->flashcard.cards[e.cardIdx].stars;
            hasActiveCard = true;
        }
    } else if (win->flashcard.activeListCardTab &&
               win->flashcard.activeListCardIdx >= 0 &&
               win->flashcard.activeListCardTab == win->CurrentTab() &&
               win->flashcard.activeListCardIdx < len(win->flashcard.activeListCardTab->flashcard.cards)) {
        activeCardLevel = win->flashcard.activeListCardTab->flashcard.cards[win->flashcard.activeListCardIdx].stars;
        hasActiveCard = true;
    }

    // Stars1 (level 1)
    WPARAM stars1State = hasActiveCard ? TBSTATE_ENABLED : 0;
    if (hasActiveCard && activeCardLevel == 1) {
        stars1State |= TBSTATE_CHECKED;
    }
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardStars1, MAKELONG(stars1State, 0));

    // Stars2 (level 2)
    WPARAM stars2State = hasActiveCard ? TBSTATE_ENABLED : 0;
    if (hasActiveCard && activeCardLevel == 2) {
        stars2State |= TBSTATE_CHECKED;
    }
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardStars2, MAKELONG(stars2State, 0));

    // Stars3 (level 3)
    WPARAM stars3State = hasActiveCard ? TBSTATE_ENABLED : 0;
    if (hasActiveCard && activeCardLevel == 3) {
        stars3State |= TBSTATE_CHECKED;
    }
    SendMessageW(hwnd, TB_SETSTATE, (WPARAM)CmdFlashcardStars3, MAKELONG(stars3State, 0));
}

// ---- shared dialog scaffolding (used by Order / Filter / Config) ---------
// The flashcard windows repeat one raw-Win32 pattern: register a window
// class, create the window centered on the parent, then run a modal pump
// with the parent disabled. These helpers carry the shared parts (extracted
// from the former per-dialog copies).

static void FlashcardRegisterDialogClass(const WCHAR* className, WNDPROC proc) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr; // painted in WM_PAINT
    wc.lpszClassName = className;
    // re-registering the same class+proc is harmless (ERROR_CLASS_HAS_...)
    RegisterClassExW(&wc);
}

static HWND FlashcardCreateDialogWindow(const WCHAR* className, const WCHAR* title, int cx, int cy, HWND hwndParent) {
    cx = DpiScale(hwndParent, cx);
    cy = DpiScale(hwndParent, cy);
    RECT rw;
    GetWindowRect(hwndParent, &rw);
    int x = rw.left + ((rw.right - rw.left) - cx) / 2;
    int y = rw.top + ((rw.bottom - rw.top) - cy) / 2;
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, className, title, WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, cx, cy,
                                hwndParent, nullptr, GetModuleHandle(nullptr), nullptr);
    if (hwnd) {
        // dark-mode title bar / system buttons when a dark theme is active
        ApplyDarkModeToPopupWindow(hwnd);
    }
    return hwnd;
}

// Modal pump: disable the parent while the dialog is up.
static void FlashcardRunModalDialog(HWND hwnd, HWND hwndParent, HWND hwndFocus = nullptr) {
    EnableWindow(hwndParent, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetActiveWindow(hwnd);
    if (hwndFocus) {
        SetFocus(hwndFocus);
    }
    MSG msg;
    while (IsWindow(hwnd) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    EnableWindow(hwndParent, TRUE);
    SetActiveWindow(hwndParent);
}

// ---- theme-aware drawing (works in light AND dark themes) -----------------
// All flashcard windows paint with the global theme colors (Theme.h); the
// former hard-coded white background / near-black text broke dark themes.

static void FlashcardFillBg(HDC hdc, const RECT& rc, COLORREF col) {
    HBRUSH bg = CreateSolidBrush(col);
    FillRect(hdc, &rc, bg);
    DeleteObject(bg);
}

// cached brush for WM_CTLCOLOREDIT / WM_CTLCOLORLISTBOX answers (the caller
// must NOT delete the returned brush). Rebuilt when the theme color changes.
static HBRUSH FlashcardCtlColorBrush() {
    static HBRUSH brush = nullptr;
    static COLORREF brushCol = (COLORREF)-1;
    COLORREF col = ThemeWindowBackgroundColor();
    if (!brush || brushCol != col) {
        if (brush) {
            DeleteObject(brush);
        }
        brush = CreateSolidBrush(col);
        brushCol = col;
    }
    return brush;
}

// Read an EDIT control's text (NUL-terminated by GetWindowTextW); used by
// the Filter expression input and the Config path input
static Str FcGetEditText(HWND hwndEdit) {
    WCHAR buf[4096];
    int n = GetWindowTextW(hwndEdit, buf, dimofi(buf));
    if (n <= 0) {
        return Str();
    }
    return ToUtf8Temp(WStr(buf));
}

// flat theme-colored button (hot state on hover/hold)
static void FlashcardDrawButton(HDC hdc, const RECT& rc, const WCHAR* label, bool hot) {
    FlashcardFillBg(hdc, rc, hot ? ThemeHotBackgroundColor() : ThemeWindowControlBackgroundColor());
    HPEN pen = CreatePen(PS_SOLID, 1, hot ? ThemeHotEdgeColor() : ThemeEdgeColor());
    HPEN oldPen = (HPEN)SelectObject(hdc, pen);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    DeleteObject(pen);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowTextColor());
    RECT rcText = rc;
    DrawTextW(hdc, label, -1, &rcText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

// one hold-to-confirm button: idle track line under the label + draining
// colored line while holding (progress 1 -> 0). Used by the Config window's
// clear actions and the Filter window's clear button.
static void FlashcardDrawHoldButton(HWND hwnd, HDC hdc, const RECT& rc, const WCHAR* label, bool holding,
                                    double progress, COLORREF drainColor) {
    FlashcardDrawButton(hdc, rc, label, holding);
    int lineH = DpiScale(hwnd, 3);
    int inset = DpiScale(hwnd, 10);
    int yLine = rc.bottom - DpiScale(hwnd, 9);
    int fullW = rc.right - rc.left - 2 * inset;
    int wNow = (int)(fullW * progress);
    RECT lineIdle = {rc.left + inset, yLine, rc.right - inset, yLine + lineH};
    FlashcardFillBg(hdc, lineIdle, ThemeEdgeColor()); // subtle idle hint: full-width track
    if (holding && wNow > 0) {
        RECT line = {rc.left + inset, yLine, rc.left + inset + wNow, yLine + lineH};
        FlashcardFillBg(hdc, line, drainColor);
    }
}

// ---- Flashcard Config window ----------------------------------------------
// Opens from the toolbar "Config" button. Layout (top to bottom):
//   Pasta do histórico de estudos:  [EDIT path] [📂]   — change where the
//     study-history JSONs are stored (e.g. a Google Drive folder so they
//     stay backed up). Empty = default app-data dir. Existing files are NOT
//     migrated: the new dir starts empty (changing back restores them).
//   Documentos no histórico:
//   +---------------------------------------------+
//   | book.pdf       12    3    2026-09-30 14:05 |   — owner-drawn list,
//   | other.pdf       5    0    2026-09-28 09:11 |     ~10 rows + scroll
//   +---------------------------------------------+
//   [Clear Selected (2s)] [Clear All (5s)]
//   [Link to PDF...] [Restore Backup (5s)]
//
// The clear buttons hold-to-confirm (orange 2s for the SELECTED book, red 5s
// for ALL books). X / Esc closes. Actions execute inside the window (it owns
// the selection), and every step is [fc]-logged.

enum {
    IDC_FC_CONFIG_EDIT = 60011,
    IDC_FC_CONFIG_LIST = 60012,
    IDC_FC_SESSION_SEARCH = 60013,
    IDC_FC_SESSION_LIST = 60014,
    // Import from Annotations (FC-IMP2)
    IDC_FC_IMP_ANNOT_CHK_HIGHLIGHT = 60020,
    IDC_FC_IMP_ANNOT_CHK_UNDERLINE = 60021,
    IDC_FC_IMP_ANNOT_CHK_SQUIGGLY = 60022,
    IDC_FC_IMP_ANNOT_CHK_STRIKEOUT = 60023,
    IDC_FC_IMP_ANNOT_DRYRUN = 60024,
    IDC_FC_IMP_ANNOT_BTN = 60025,
};

enum {
    kFcConfigHoldNone = 0,
    kFcConfigHoldSelected = 1,
    kFcConfigHoldAll = 2,
    kFcConfigHoldRecover = 3, // "Restore Backup" (5s hold)
};

struct ConfigDialog {
    HWND hwnd = nullptr;
    MainWindow* win = nullptr;
    HWND hwndPathEdit = nullptr;
    HWND hwndList = nullptr;
    Vec<FlashcardStudyDocInfo> docs;
    int selIdx = -1; // selected row (-1 = none)
    RECT rcEditCaption{}, rcListCaption{}, rcListHeader{};
    RECT rcBrowse{};   // 📂 folder button
    RECT rcClearSel{}; // "Clear Selected" (2s hold)
    RECT rcClearAll{}; // "Clear All" (5s hold)
    RECT rcLink{};     // "Link to PDF..." (manual resync)
    RECT rcRecover{};  // "Restore Backup" (5s hold)
    RECT rcRecheck{};  // "Re-check" (re-validate sync markers)
    int holding = kFcConfigHoldNone;
    ULONGLONG holdStartTick = 0;
    int holdMs = 2000;
    double progress = 1.0; // 1 = full drain line, drains to 0 during the hold
};

static ConfigDialog* gConfigDialog = nullptr;
static WNDPROC gConfigEditOrigProc = nullptr;

// free the owned strings of a docs vec (rows filled by FlashcardStudyListDocs)
static void ConfigFreeDocs(Vec<FlashcardStudyDocInfo>& docs) {
    for (int i = 0; i < len(docs); i++) {
        ::free(docs[i].fileName);
        ::free(docs[i].docName);
        ::free(docs[i].docPath);
    }
    docs.Reset();
}

// "YYYY-MM-DD HH:MM" from a ms timestamp; never-reviewed shows as em dash
static TempStr ConfigFormatDateTemp(i64 ms) {
    if (ms <= 0) {
        return StrL("—");
    }
    time_t secs = (time_t)(ms / 1000);
    struct tm tmv;
    if (localtime_s(&tmv, &secs) != 0) {
        return StrL("—");
    }
    return fmt("%04d-%02d-%02d %02d:%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
}

// emoji-capable font for the 📂 browse button (DEFAULT_GUI_FONT has no
// U+1F4C2 glyph); created once
static HFONT ConfigEmojiFont(HWND hwnd) {
    static HFONT font = nullptr;
    if (!font) {
        font =
            CreateFontW(-DpiScale(hwnd, 16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Emoji");
    }
    return font;
}

// modern folder picker (IFileDialog in pick-folders mode)
static bool FcPickFolder(HWND hwndOwner, TempStr& outPath) {
    IFileDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) {
        logf("[fc] Config - CoCreateInstance(FileOpenDialog) failed hr=0x%x\n", (unsigned)hr);
        return false;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    bool ok = false;
    hr = dlg->Show(hwndOwner);
    if (SUCCEEDED(hr)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR wpath = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                outPath = ToUtf8Temp(WStr(wpath));
                CoTaskMemFree(wpath);
                ok = true;
            }
            item->Release();
        }
    } else {
        logf("[fc] Config - folder picker cancelled\n");
    }
    dlg->Release();
    return ok;
}

// PDF file picker (IFileDialog in file mode) — used by the manual RESYNC
// ("Link to PDF...") so the user can point an orphaned history at the
// renamed book on disk
static bool FcPickPdfFile(HWND hwndOwner, TempStr& outPath) {
    IFileDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) {
        logf("[fc] Config - CoCreateInstance(FileOpenDialog) failed hr=0x%x\n", (unsigned)hr);
        return false;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    COMDLG_FILTERSPEC filters[] = {{L"PDF files", L"*.pdf"}};
    dlg->SetFileTypes(1, filters);
    bool ok = false;
    hr = dlg->Show(hwndOwner);
    if (SUCCEEDED(hr)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR wpath = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                outPath = ToUtf8Temp(WStr(wpath));
                CoTaskMemFree(wpath);
                ok = true;
            }
            item->Release();
        }
    } else {
        logf("[fc] Config - PDF picker cancelled\n");
    }
    dlg->Release();
    return ok;
}

// reload the history list + path edit from the current study dir
static void ConfigReloadList(ConfigDialog* d) {
    ConfigFreeDocs(d->docs);
    d->selIdx = -1;
    FlashcardStudyListDocs(d->docs);
    SendMessageW(d->hwndList, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < len(d->docs); i++) {
        SendMessageW(d->hwndList, LB_ADDSTRING, 0, (LPARAM)L"");
    }
    TempStr dir = FlashcardStudyDir();
    SetWindowTextW(d->hwndPathEdit, CWStrTemp(ToWStrTemp(Str(dir))));
    InvalidateRect(d->hwnd, nullptr, TRUE);
}

// apply a new study dir (from the 📂 picker or a typed path): persist the
// setting, make sure the dir exists, MIGRATE the existing study JSONs from
// the old dir to the new one (files already in the target are kept — the
// next save of an open book writes the up-to-date state anyway), reload the
// list. Clearing the field goes back to the default app-data dir (files
// migrate back).
static void ConfigApplyPath(ConfigDialog* d, Str path) {
    str::TrimWSInPlace(path, str::TrimOpt::Both);
    TempStr oldDir = FlashcardStudyDir();
    str::ReplaceWithCopy(&gGlobalPrefs->flashcardStudyDir, path);
    if (path) {
        dir::CreateAll(path);
    }
    SaveSettings();
    int nMoved = FlashcardStudyMigrateFiles(oldDir, FlashcardStudyDir());
    logf("[fc] Config - study dir set to '%s' (moved %d file(s) from '%s')\n", path ? path : StrL("(default app-data)"),
         nMoved, Str(oldDir));
    ConfigReloadList(d);
}

// delete the JSON of the book selected in the list (2s hold). When that book
// is open in any tab of this window, its in-memory studyDoc resets too.
static void ConfigClearSelected(ConfigDialog* d) {
    if (d->selIdx < 0 || d->selIdx >= len(d->docs)) {
        logf("[fc] Config - clear selected ignored: no row selected\n");
        return;
    }
    FlashcardStudyDocInfo& info = d->docs[d->selIdx];
    TempStr dir = FlashcardStudyDir();
    TempStr file = path::JoinTemp(dir, Str(info.fileName ? info.fileName : ""));
    if (DeleteFileW(CWStrTemp(ToWStrTemp(Str(file))))) {
        logf("[fc] Config - cleared history of '%s' (deleted %s)\n", Str(info.docName ? info.docName : "?"),
             Str(info.fileName ? info.fileName : "?"));
    } else {
        logf("[fc] Config - ERROR: failed to delete '%s' (lastError=%u)\n", Str(file), (unsigned)GetLastError());
    }
    // reset the in-memory history of any tab that IS this document (md5 match)
    auto tabs = d->win->Tabs();
    for (WindowTab* tab : tabs) {
        if (!tab->filePath) {
            continue;
        }
        TempStr studyPath = FlashcardStudyPath(tab->filePath.s);
        TempStr base = path::GetBaseNameTemp(Str(studyPath));
        if (str::Eq(Str(base), Str(info.fileName ? info.fileName : ""))) {
            tab->flashcard.studyDoc.states.Reset();
            FlashcardStopSession(d->win);
            FlashcardToolbarUpdateCount(d->win);
            FlashcardToolbarUpdateState(d->win);
            FlashcardSidebarPopulate(d->win); // every card is "new" now
            // drop the book from the single-file profile store too (no-op if absent)
            if (info.docPath && len(info.docPath) > 0) {
                ProfileDataDeleteBook(info.docPath);
            }
            MainWindowRerender(d->win);
        }
    }
    ConfigReloadList(d);
}

// delete EVERY study JSON + reset every tab's in-memory history (5s hold)
static void ConfigClearAll(ConfigDialog* d) {
    int nDeleted = FlashcardDeleteAllStudyFiles();
    ProfileDataClearStudyDocs(); // drop every book row from the single-file profile store too
    auto tabs = d->win->Tabs();
    for (WindowTab* tab : tabs) {
        tab->flashcard.studyDoc.states.Reset();
    }
    FlashcardStopSession(d->win);
    FlashcardToolbarUpdateCount(d->win);
    FlashcardToolbarUpdateState(d->win);
    FlashcardSidebarPopulate(d->win); // refresh hook: every card is "new" now
    MainWindowRerender(d->win);
    logf("[fc] Config - cleared history for ALL books (%d files)\n", nDeleted);
    ConfigReloadList(d);
}

// manual RESYNC: re-point the SELECTED book's history at a PDF picked by the
// user. Covers the rename case the automatic adopt-by-docName cannot (the
// base name changed too). The picked file's history, if open in a tab, is
// reloaded so counts/sidebar reflect the adopted states immediately.
static void ConfigResyncSelected(ConfigDialog* d) {
    if (d->selIdx < 0 || d->selIdx >= len(d->docs)) {
        logf("[fc] Config - resync ignored: no row selected\n");
        return;
    }
    FlashcardStudyDocInfo& info = d->docs[d->selIdx];
    TempStr picked = nullptr;
    if (!FcPickPdfFile(d->hwnd, picked)) {
        return; // cancelled — the picker is the confirmation
    }
    TempStr dir = FlashcardStudyDir();
    TempStr jsonPath = path::JoinTemp(dir, Str(info.fileName ? info.fileName : ""));
    if (!FlashcardStudyResync(CStrTemp(Str(jsonPath)), CStrTemp(Str(picked)))) {
        logf("[fc] Config - resync FAILED for '%s'\n", Str(info.docName ? info.docName : "?"));
        return;
    }
    auto tabs = d->win->Tabs();
    for (WindowTab* tab : tabs) {
        if (tab->filePath && str::EqI(tab->filePath, Str(picked))) {
            tab->flashcard.studyDoc = FlashcardStudyLoad(tab->filePath.s);
            FlashcardToolbarUpdateCount(d->win);
            FlashcardToolbarUpdateState(d->win);
            FlashcardSidebarPopulate(d->win);
            MainWindowRerender(d->win);
        }
    }
    ConfigReloadList(d);
}

// restore the newest backup slot over the study dir (5s hold): every open
// tab reloads its history from disk, then the list/counts/sidebar refresh
static void ConfigRecoverBackup(ConfigDialog* d) {
    int nRestored = FlashcardStudyRecoverBackup();
    if (nRestored > 0) {
        auto tabs = d->win->Tabs();
        for (WindowTab* tab : tabs) {
            if (tab->filePath) {
                tab->flashcard.studyDoc = FlashcardStudyLoad(tab->filePath.s);
            }
        }
        FlashcardToolbarUpdateCount(d->win);
        FlashcardToolbarUpdateState(d->win);
        FlashcardSidebarPopulate(d->win);
        MainWindowRerender(d->win);
    }
    ConfigReloadList(d);
}

// import the NEW flashcards from another copy of the SAME book (study
// partner's PDF) into the CURRENT tab's document: creates the missing
// highlight annotations, study history untouched (imported cards are "new")
static void ConfigLayout(ConfigDialog* d) {
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    int w = rc.right;
    int h = rc.bottom;
    int pad = DpiScale(d->hwnd, 14);
    int capDy = DpiScale(d->hwnd, 22);
    int editH = DpiScale(d->hwnd, 26);
    int btnH = DpiScale(d->hwnd, 44);
    int gap = DpiScale(d->hwnd, 10);
    int browseW = DpiScale(d->hwnd, 40);

    int y = pad;
    d->rcEditCaption = {pad, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 4);
    if (d->hwndPathEdit && d->hwndList) {
        MoveWindow(d->hwndPathEdit, pad, y, w - 2 * pad - browseW - gap, editH, TRUE);
        d->rcBrowse = {w - pad - browseW, y, w - pad, y + editH};
    }
    y += editH + DpiScale(d->hwnd, 10);
    // "Re-check" (re-validate sync markers, e.g. after a Drive folder comes
    // back online) shares the list-caption row, right-aligned; the caption
    // text stops before it
    int recheckW = DpiScale(d->hwnd, 92);
    d->rcListCaption = {pad, y, w - pad - recheckW - gap, y + capDy};
    d->rcRecheck = {w - pad - recheckW, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 4);
    // column-header strip over the list (labels line up with the row columns,
    // same anchors as ConfigDrawListItem) — s30-B
    int hdrDy = DpiScale(d->hwnd, 20);
    d->rcListHeader = {pad, y, w - pad, y + hdrDy};
    y += hdrDy;
    // two bottom rows of buttons: clears on top, resync/recover below
    int yBtn2 = h - pad - btnH;     // bottom row
    int yBtn1 = yBtn2 - gap - btnH; // row above
    if (d->hwndList) {
        MoveWindow(d->hwndList, pad, y, w - 2 * pad, yBtn1 - gap - y, TRUE);
    }
    // row 1: "Clear Selected" (2s) | "Clear All" (5s)
    int selW = DpiScale(d->hwnd, 185);
    int allW = DpiScale(d->hwnd, 185);
    int totalW = selW + allW + gap;
    int x0 = (w - totalW) / 2;
    if (x0 < 0) {
        x0 = 0; // tiny window: left-align instead of center
    }
    d->rcClearSel = {x0, yBtn1, x0 + selW, yBtn1 + btnH};
    d->rcClearAll = {x0 + selW + gap, yBtn1, x0 + selW + gap + allW, yBtn1 + btnH};
    // row 2: "Link to PDF..." | "Restore Backup"
    // (Import moved to its own toolbar button/window — s30-C)
    int linkW = DpiScale(d->hwnd, 165);
    int recW = DpiScale(d->hwnd, 165);
    int totalW2 = linkW + recW + gap;
    int x1 = (w - totalW2) / 2;
    if (x1 < 0) {
        x1 = 0;
    }
    d->rcLink = {x1, yBtn2, x1 + linkW, yBtn2 + btnH};
    d->rcRecover = {x1 + linkW + gap, yBtn2, x1 + linkW + gap + recW, yBtn2 + btnH};
}

// owner-drawn one history row: |PDF |cartões|due|última revisão| — name
// flexible on the left, numbers/date right-aligned on the right
static void ConfigDrawListItem(ConfigDialog* d, const DRAWITEMSTRUCT* dis) {
    DsAccents ac = DsAccentsGet();
    int idx = (int)dis->itemID;
    if (idx < 0 || idx >= len(d->docs)) {
        return;
    }
    const FlashcardStudyDocInfo& info = d->docs[idx];
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    bool selected = idx == d->selIdx;
    FlashcardFillBg(hdc, rc, selected ? ThemeHotBackgroundColor() : ThemeWindowBackgroundColor());
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowTextColor());
    int pad = DpiScale(d->hwnd, 6);
    int gap = DpiScale(d->hwnd, 10);
    int cLastW = DpiScale(d->hwnd, 110);
    int cNumW = DpiScale(d->hwnd, 56);
    int dotD = DpiScale(d->hwnd, 8);
    // sync marker: green = PDF found at the saved path, red = missing
    // (moved/renamed — resync needed), grey = legacy file (no path saved)
    {
        int dotX = rc.left + pad;
        int dotY = (rc.top + rc.bottom - dotD) / 2;
        COLORREF col = ac.textMuted;
        if (info.syncStatus == 1) {
            col = ac.accentGreen;
        } else if (info.syncStatus == 2) {
            col = ac.accentRed;
        }
        HBRUSH br = CreateSolidBrush(col);
        HGDIOBJ oldBr = SelectObject(hdc, br);
        HGDIOBJ oldPen = SelectObject(hdc, GetStockObject(NULL_PEN));
        Ellipse(hdc, dotX, dotY, dotX + dotD, dotY + dotD);
        SelectObject(hdc, oldPen);
        SelectObject(hdc, oldBr);
        DeleteObject(br);
    }
    // name on the left (ellipsized), up to where the numbers start
    RECT rcName = rc;
    rcName.left += pad + dotD + pad;
    rcName.right = rc.right - pad - cLastW - 2 * (gap + cNumW);
    TempStr name = fmt("%s", Str(info.docName ? info.docName : "?"));
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(name))), -1, &rcName,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    auto drawRight = [&](int xRight, TempStr txt) {
        RECT rcT = {xRight - cNumW, rc.top, xRight, rc.bottom};
        DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(txt))), -1, &rcT, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    };
    drawRight(rc.right - pad - cLastW - gap - cNumW, fmt("%d", info.dueCount));
    drawRight(rc.right - pad - cLastW - 2 * (gap + cNumW), fmt("%d", info.totalCards));
    RECT rcLast = {rc.right - pad - cLastW, rc.top, rc.right - pad, rc.bottom};
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(ConfigFormatDateTemp(info.lastReviewedAt)))), -1, &rcLast,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, oldFont);
}

static void ConfigPaint(ConfigDialog* d) {
    DsAccents ac = DsAccentsGet();
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(d->hwnd, &ps);
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    SetBkMode(hdc, TRANSPARENT);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);

    SetTextColor(hdc, ThemeWindowDarkerTextColor());
    DrawTextW(hdc, L"Study history folder (empty = app default):", -1, &d->rcEditCaption,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(hdc, L"Documents in history:", -1, &d->rcListCaption, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // column header strip: labels at the SAME x anchors the rows use
    // (pad 6 / gap 10 / cNumW 56 / cLastW 110 — keep in sync with
    // ConfigDrawListItem) so each column is visually named and aligned
    {
        int pad = DpiScale(d->hwnd, 6);
        int gap = DpiScale(d->hwnd, 10);
        int cLastW = DpiScale(d->hwnd, 110);
        int cNumW = DpiScale(d->hwnd, 56);
        int dotD = DpiScale(d->hwnd, 8);
        RECT rcH = d->rcListHeader;
        SetTextColor(hdc, ThemeWindowDarkerTextColor());
        RECT rcPdf = rcH;
        rcPdf.left += pad + dotD + pad;
        DrawTextW(hdc, L"PDF", -1, &rcPdf, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT rcCards = {rcH.right - pad - cLastW - 2 * (gap + cNumW), rcH.top,
                        rcH.right - pad - cLastW - 2 * gap - cNumW, rcH.bottom};
        DrawTextW(hdc, L"Cards", -1, &rcCards, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        RECT rcDue = {rcH.right - pad - cLastW - gap - cNumW, rcH.top, rcH.right - pad - cLastW - gap, rcH.bottom};
        DrawTextW(hdc, L"Due", -1, &rcDue, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        RECT rcLastH = {rcH.right - pad - cLastW, rcH.top, rcH.right - pad, rcH.bottom};
        DrawTextW(hdc, L"Last reviewed", -1, &rcLastH, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        // thin separator under the header
        RECT rcSep = {rcH.left, rcH.bottom, rcH.right, rcH.bottom + DpiScale(d->hwnd, 1)};
        FlashcardFillBg(hdc, rcSep, ThemeEdgeColor());
    }

    // 📂 browse button: frame + emoji glyph (needs the emoji font)
    FlashcardDrawButton(hdc, d->rcBrowse, L"", false);
    SelectObject(hdc, ConfigEmojiFont(d->hwnd));
    SetTextColor(hdc, ThemeWindowTextColor());
    RECT rcBrowse = d->rcBrowse;
    DrawTextW(hdc, L"📂", -1, &rcBrowse, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, font);

    // "Clear Selected": orange drain, 2s hold
    FlashcardDrawHoldButton(d->hwnd, hdc, d->rcClearSel, L"Clear Selected", d->holding == kFcConfigHoldSelected,
                            d->holding == kFcConfigHoldSelected ? d->progress : 1.0, ac.accentOrange);
    // "Clear All": red drain, 5s hold
    FlashcardDrawHoldButton(d->hwnd, hdc, d->rcClearAll, L"Clear All", d->holding == kFcConfigHoldAll,
                            d->holding == kFcConfigHoldAll ? d->progress : 1.0, ac.accentRed);
    // "Link to PDF...": instant (the file picker is the confirmation)
    FlashcardDrawButton(hdc, d->rcLink, L"Link to PDF...", false);
    // "Restore Backup": red drain, 5s hold (overwrites current history)
    FlashcardDrawHoldButton(d->hwnd, hdc, d->rcRecover, L"Restore Backup", d->holding == kFcConfigHoldRecover,
                            d->holding == kFcConfigHoldRecover ? d->progress : 1.0, ac.accentRed);
    // "Re-check": instant — re-validate every sync marker (e.g. a Drive
    // folder that came back online)
    FlashcardDrawButton(hdc, d->rcRecheck, L"Re-check", false);

    SelectObject(hdc, oldFont);
    EndPaint(d->hwnd, &ps);
}

// Enter in the path edit applies the typed dir; Esc closes the window
static LRESULT CALLBACK ConfigEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        if (gConfigDialog) {
            ConfigApplyPath(gConfigDialog, FcGetEditText(gConfigDialog->hwndPathEdit));
        }
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        SendMessageW(GetParent(hwnd), WM_CLOSE, 0, 0);
        return 0;
    }
    return CallWindowProc(gConfigEditOrigProc, hwnd, msg, wp, lp);
}

static LRESULT CALLBACK ConfigWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ConfigDialog* d = gConfigDialog;
    if (msg == WM_CREATE) {
        gConfigDialog->hwnd = hwnd;
        return 0;
    }
    if (!d || d->hwnd != hwnd) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_SIZE:
            ConfigLayout(d);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        case WM_ERASEBKGND:
            return 1; // painted in WM_PAINT
        case WM_PAINT:
            ConfigPaint(d);
            return 0;
        case WM_MEASUREITEM: {
            MEASUREITEMSTRUCT* mis = (MEASUREITEMSTRUCT*)lp;
            if (mis->CtlID == IDC_FC_CONFIG_LIST) {
                mis->itemHeight = DpiScale(hwnd, 24);
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT* dis = (const DRAWITEMSTRUCT*)lp;
            if (dis->CtlID == IDC_FC_CONFIG_LIST) {
                ConfigDrawListItem(d, dis);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FC_CONFIG_LIST && code == LBN_SELCHANGE) {
                // the selection PERSISTS (unlike the Filter's toggle list):
                // "Clear Selected" acts on the selected row
                d->selIdx = (int)SendMessageW(d->hwndList, LB_GETCURSEL, 0, 0);
                logf("[fc] Config - selected row %d\n", d->selIdx);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            // theme the EDIT / LISTBOX interiors (dark mode support)
            HDC hdc = (HDC)wp;
            SetBkColor(hdc, ThemeWindowBackgroundColor());
            SetTextColor(hdc, ThemeWindowTextColor());
            return (LRESULT)FlashcardCtlColorBrush();
        }
        case WM_LBUTTONDOWN: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            if (PtInRect(&d->rcRecheck, pt)) {
                logf("[fc] Config - re-check: re-validating sync markers\n");
                ConfigReloadList(d);
                d->selIdx = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (PtInRect(&d->rcBrowse, pt)) {
                TempStr path = nullptr;
                if (FcPickFolder(hwnd, path)) {
                    ConfigApplyPath(d, Str(path));
                }
            } else if (PtInRect(&d->rcLink, pt)) {
                ConfigResyncSelected(d);
            } else if (PtInRect(&d->rcClearSel, pt)) {
                if (d->selIdx < 0) {
                    logf("[fc] Config - clear selected ignored: no row selected\n");
                    return 0;
                }
                d->holding = kFcConfigHoldSelected;
                d->holdMs = 2000;
                d->holdStartTick = GetTickCount64();
                d->progress = 1.0;
                SetCapture(hwnd);
                SetTimer(hwnd, 1, 15, nullptr);
                logf("[fc] Config - hold start (selected book, %dms)\n", d->holdMs);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (PtInRect(&d->rcClearAll, pt)) {
                d->holding = kFcConfigHoldAll;
                d->holdMs = 5000;
                d->holdStartTick = GetTickCount64();
                d->progress = 1.0;
                SetCapture(hwnd);
                SetTimer(hwnd, 1, 15, nullptr);
                logf("[fc] Config - hold start (ALL books, %dms)\n", d->holdMs);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (PtInRect(&d->rcRecover, pt)) {
                d->holding = kFcConfigHoldRecover;
                d->holdMs = 5000;
                d->holdStartTick = GetTickCount64();
                d->progress = 1.0;
                SetCapture(hwnd);
                SetTimer(hwnd, 1, 15, nullptr);
                logf("[fc] Config - hold start (recover backup, %dms)\n", d->holdMs);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_TIMER: {
            if (d->holding == kFcConfigHoldNone || wp != 1) {
                return 0;
            }
            ULONGLONG elapsed = GetTickCount64() - d->holdStartTick;
            d->progress = 1.0 - (double)elapsed / (double)d->holdMs;
            if (elapsed >= (ULONGLONG)d->holdMs) {
                int action = d->holding;
                d->holding = kFcConfigHoldNone;
                logf("[fc] Config - hold CONFIRMED (action %d, %dms)\n", action, d->holdMs);
                if (action == kFcConfigHoldSelected) {
                    ConfigClearSelected(d);
                } else if (action == kFcConfigHoldRecover) {
                    ConfigRecoverBackup(d);
                } else {
                    ConfigClearAll(d);
                }
            } else {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (d->holding != kFcConfigHoldNone) {
                d->holding = kFcConfigHoldNone;
                d->progress = 1.0;
                logf("[fc] Config - hold released early\n");
            }
            KillTimer(hwnd, 1);
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                logf("[fc] Config - closed (Esc)\n");
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            logf("[fc] Config - closed (X)\n");
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, 1);
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void FlashcardConfigDialog(MainWindow* win) {
    FlashcardRegisterDialogClass(L"TUMATRA_FLASHCARD_CONFIG", ConfigWndProc);
    HWND hwndParent = win->hwndFrame;
    ConfigDialog dlg; // no {}: Vec's default ctor is explicit
    dlg.win = win;
    gConfigDialog = &dlg; // stack-local: safe, the modal pump below owns it
    HWND hwnd = FlashcardCreateDialogWindow(L"TUMATRA_FLASHCARD_CONFIG", L"Settings", 560, 506, hwndParent);
    if (!hwnd) {
        gConfigDialog = nullptr;
        return;
    }
    logf("[fc] Config - window opened\n");

    // child controls: study-dir EDIT + history LISTBOX
    HINSTANCE hinst = GetModuleHandle(nullptr);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    dlg.hwndPathEdit =
        CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", nullptr, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0,
                        0, 0, hwnd, (HMENU)IDC_FC_CONFIG_EDIT, hinst, nullptr);
    dlg.hwndList = CreateWindowExW(0, L"LISTBOX", nullptr,
                                   WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_BORDER | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
                                       LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
                                   0, 0, 0, 0, hwnd, (HMENU)IDC_FC_CONFIG_LIST, hinst, nullptr);
    SendMessageW(dlg.hwndPathEdit, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndList, WM_SETFONT, (WPARAM)font, TRUE);

    // subclass the path edit: Enter = apply, Esc = close
    if (nullptr == gConfigEditOrigProc) {
        gConfigEditOrigProc = (WNDPROC)GetWindowLongPtr(dlg.hwndPathEdit, GWLP_WNDPROC);
    }
    SetWindowLongPtr(dlg.hwndPathEdit, GWLP_WNDPROC, (LONG_PTR)ConfigEditProc);

    // Flush pending flashcard study saves so the Config window sees the latest state.
    FlashcardFlushBookkeeping(win);

    ConfigReloadList(&dlg);
    ConfigLayout(&dlg);
    FlashcardRunModalDialog(hwnd, hwndParent, dlg.hwndPathEdit);
    ConfigFreeDocs(dlg.docs); // owned strings must not outlive the pump
    gConfigDialog = nullptr;
}

// ---- Import window ---------------------------------------------------------
// Toolbar "Import" button (s30-C). Compares the CURRENT document's flashcards
// with a picked source PDF (another copy of the same book — e.g. a study
// partner's file): a | document | cards | table for both, the dry-run
// "New cards: N" diff count (same dedupe rule as the merge), and only then
// creates the new cards on confirm. Study history is never touched —
// imported cards are NEW cards. Every step is [fc]-logged.

struct ImportDialog {
    HWND hwnd = nullptr;
    MainWindow* win = nullptr;
    char* srcPath = nullptr; // owned (str::Dup): picked source PDF
    int srcCards = -1;       // source card count (-1 = nothing picked yet)
    int newCards = -1;       // dry-run diff count (-1 = not computed)
    int importedTotal = 0;   // cards created during this dialog's lifetime
    // Import from Annotations (FC-IMP2)
    bool chkHighlight = true;
    bool chkUnderline = true;
    bool chkSquiggly = true;
    bool chkStrikeOut = true;
    HWND hwndChkHighlight = nullptr;
    HWND hwndChkUnderline = nullptr;
    HWND hwndChkSquiggly = nullptr;
    HWND hwndChkStrikeOut = nullptr;
    HWND hwndDryRun = nullptr;
    HWND hwndImportAnnotBtn = nullptr;
    int annotToConvert = 0; // dry-run: annotations matching checked types
    int annotSkipped = 0;   // dry-run: duplicates (already flashcards)
    RECT rcPick{}, rcImportBtn{}, rcTable{}, rcNewLine{};
    RECT rcAnnotCap{}, rcChkHighlight{}, rcChkUnderline{}, rcChkSquiggly{}, rcChkStrikeOut{};
    RECT rcDryRun{}, rcImportAnnotBtn{};
};

static ImportDialog* gImportDialog = nullptr;

static void ImportLayout(ImportDialog* d) {
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    int w = rc.right;
    int h = rc.bottom;
    int pad = DpiScale(d->hwnd, 14);
    int btnH = DpiScale(d->hwnd, 40);
    int capDy = DpiScale(d->hwnd, 22);
    int ctrlH = DpiScale(d->hwnd, 24);
    int gap = DpiScale(d->hwnd, 10);

    // Existing PDF-import area
    d->rcTable = {pad, pad, w - pad, pad + DpiScale(d->hwnd, 108)};
    d->rcNewLine = {pad, d->rcTable.bottom + DpiScale(d->hwnd, 10), w - pad,
                    d->rcTable.bottom + DpiScale(d->hwnd, 10) + capDy};

    // Import from Annotations section (below the PDF-import area)
    int y = d->rcNewLine.bottom + DpiScale(d->hwnd, 16);
    d->rcAnnotCap = {pad, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 6);

    // Four checkboxes in a row
    int chkW = DpiScale(d->hwnd, 120);
    d->rcChkHighlight = {pad, y, pad + chkW, y + ctrlH};
    d->rcChkUnderline = {pad + chkW + gap, y, pad + 2 * chkW + gap, y + ctrlH};
    d->rcChkSquiggly = {pad + 2 * (chkW + gap), y, pad + 3 * chkW + 2 * gap, y + ctrlH};
    d->rcChkStrikeOut = {pad + 3 * (chkW + gap), y, pad + 4 * chkW + 3 * gap, y + ctrlH};

    y += ctrlH + DpiScale(d->hwnd, 10);
    // Dry-run line
    d->rcDryRun = {pad, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 10);

    // Import from Annotations button (bottom right, like the existing Import button)
    int yBtn = h - pad - btnH;
    int pickW = DpiScale(d->hwnd, 130);
    int impW = DpiScale(d->hwnd, 240);
    int impAnnotW = DpiScale(d->hwnd, 240);
    d->rcPick = {pad, yBtn, pad + pickW, yBtn + btnH};
    d->rcImportBtn = {w - pad - impW, yBtn, w - pad, yBtn + btnH};
    d->rcImportAnnotBtn = {w - pad - impAnnotW - impW - gap, yBtn, w - pad - impW - gap, yBtn + btnH};
}

static void ImportPickSource(ImportDialog* d) {
    TempStr src = nullptr;
    if (!FcPickPdfFile(d->hwnd, src)) {
        return; // cancelled
    }
    WindowTab* tab = d->win->CurrentTab();
    if (!tab) {
        return;
    }
    ::free(d->srcPath);
    d->srcPath = str::Dup(src).s;
    FlashcardEnsureTabCards(tab);
    d->newCards = FlashcardImportDiffCount(tab->flashcard.cards, d->srcPath, &d->srcCards);
    logf("[fc] Import window - source picked: '%s' (%d cards, %d new)\n", Str(d->srcPath), d->srcCards, d->newCards);
    InvalidateRect(d->hwnd, nullptr, FALSE);
}

static void ImportDoImport(ImportDialog* d) {
    if (!d->srcPath || d->newCards <= 0) {
        logf("[fc] Import window - import ignored: no new cards (pick a source first)\n");
        return;
    }
    WindowTab* tab = d->win->CurrentTab();
    if (!tab) {
        return;
    }
    DisplayModel* dm = tab->AsFixed();
    EngineBase* engine = dm ? dm->GetEngine() : nullptr;
    if (!engine || !EngineSupportsAnnotations(engine)) {
        logf("[fc] Import window - ERROR: current tab is not an annotation-capable PDF\n");
        return;
    }
    int n = FlashcardImportFromPdf(AsEngineMupdf(engine), tab->flashcard.cards, d->srcPath);
    d->importedTotal += n;
    logf("[fc] Import window - created %d new card(s)\n", n);
    if (n > 0) {
        tab->flashcard.cards = FlashcardLoadFromDocument(AsEngineMupdf(engine));
        tab->flashcard.cardsLoaded = true;
        FlashcardBuildPageIndex(tab->flashcard);
        if (d->win->flashcard.activeListCardTab == tab) {
            d->win->flashcard.activeListCardIdx = -1;
            d->win->flashcard.activeListCardTab = nullptr;
        }
        FlashcardToolbarUpdateCount(d->win);
        FlashcardToolbarUpdateState(d->win);
        FlashcardSidebarPopulate(d->win);
        MainWindowRerender(d->win);
    }
    // re-run the dry-run so the table stays truthful (usually 0 after success)
    d->newCards = FlashcardImportDiffCount(tab->flashcard.cards, d->srcPath, &d->srcCards);
    InvalidateRect(d->hwnd, nullptr, FALSE);
}

// ---- Import from Annotations (FC-IMP2) ------------------------------------
// Scan the current document's annotations of the checked types (Highlight,
// Underline, Squiggly, StrikeOut), skip TumatraPDF-Flashcard* annotations
// and widgets, dedupe against existing cards (page + bounds ±1pt) and
// intra-run, return counts for the dry-run line.
static void ImportAnnotComputeDryRun(ImportDialog* d) {
    WindowTab* tab = d->win->CurrentTab();
    if (!tab) {
        d->annotToConvert = 0;
        d->annotSkipped = 0;
        return;
    }
    DisplayModel* dm = tab->AsFixed();
    EngineBase* engine = dm ? dm->GetEngine() : nullptr;
    if (!engine || !EngineSupportsAnnotations(engine)) {
        d->annotToConvert = 0;
        d->annotSkipped = 0;
        return;
    }
    EngineMupdf* epdf = AsEngineMupdf(engine);
    if (!epdf) {
        d->annotToConvert = 0;
        d->annotSkipped = 0;
        return;
    }

    int toConvert = 0;
    int skipped = 0;

    fz_context* ctx = epdf->Ctx();
    ScopedRecursiveMutex cs(&epdf->docLock);

    int pageCount = fz_count_pages(ctx, epdf->_doc);
    for (int pageIdx = 0; pageIdx < pageCount; pageIdx++) {
        int pageNo = pageIdx + 1; // 1-based

        // Check if page has annotations
        bool hasAnnots = false;
        fz_try(ctx) {
            pdf_obj* pageObj = pdf_lookup_page_obj(ctx, epdf->pdfdoc, pageIdx);
            pdf_obj* annots = pageObj ? pdf_dict_get(ctx, pageObj, PDF_NAME(Annots)) : nullptr;
            hasAnnots = annots != nullptr && (pdf_is_array(ctx, annots) ? pdf_array_len(ctx, annots) > 0 : true);
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
        }
        if (!hasAnnots) {
            continue;
        }

        fz_page* page = fz_load_page(ctx, epdf->_doc, pageIdx);
        if (!page) {
            continue;
        }
        pdf_page* pdfpage = pdf_page_from_fz_page(ctx, page);
        if (!pdfpage) {
            fz_drop_page(ctx, page);
            continue;
        }

        for (pdf_annot* annot = pdf_first_annot(ctx, pdfpage); annot; annot = pdf_next_annot(ctx, annot)) {
            int annotType = pdf_annot_type(ctx, annot);

            // Only the four types we support
            bool isTargetType = false;
            if (annotType == PDF_ANNOT_HIGHLIGHT && d->chkHighlight)
                isTargetType = true;
            else if (annotType == PDF_ANNOT_UNDERLINE && d->chkUnderline)
                isTargetType = true;
            else if (annotType == PDF_ANNOT_SQUIGGLY && d->chkSquiggly)
                isTargetType = true;
            else if (annotType == PDF_ANNOT_STRIKE_OUT && d->chkStrikeOut)
                isTargetType = true;
            if (!isTargetType) {
                continue;
            }

            // Skip widgets/form fields
            if (annotType == PDF_ANNOT_WIDGET) {
                continue;
            }

            // Skip TumatraPDF-Flashcard* annotations (already flashcards)
            const char* author = pdf_annot_author(ctx, annot);
            if (author && str::StartsWith(Str(author), StrL("TumatraPDF-Flashcard"))) {
                continue;
            }

            // Get bounds from quad points (same as FlashcardLoadFromDocument)
            RectF bounds;
            Vec<RectF> rects;
            bool ok = false;
            fz_try(ctx) {
                fz_rect rect = pdf_bound_annot(ctx, annot);
                bounds = RectF(PointF(rect.x0, rect.y0), PointF(rect.x1, rect.y1));

                int nQuads = pdf_annot_quad_point_count(ctx, annot);
                for (int i = 0; i < nQuads; i++) {
                    fz_quad q = pdf_annot_quad_point(ctx, annot, i);
                    fz_rect qr = fz_rect_from_quad(q);
                    rects.Append(RectF(PointF(qr.x0, qr.y0), PointF(qr.x1, qr.y1)));
                }
                if (len(rects) == 0) {
                    rects.Append(bounds);
                }
                ok = true;
            }
            fz_catch(ctx) {
                fz_report_error(ctx);
            }
            if (!ok) {
                continue;
            }

            // Dedup against existing flashcards (page + bounds ±1pt)
            bool dup = false;
            for (int j = 0; j < len(tab->flashcard.cards); j++) {
                const Flashcard& ec = tab->flashcard.cards[j];
                if (FlashcardCardPageBoundsMatch(ec, pageNo, bounds)) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                skipped++;
                continue;
            }

            toConvert++;
        }

        fz_drop_page(ctx, page);
    }

    d->annotToConvert = toConvert;
    d->annotSkipped = skipped;
}

// Create flashcard Highlight annotations from the current document's
// annotations of the checked types. Skips TumatraPDF-Flashcard* and widgets.
// Dedupes against existing cards and intra-run. Returns number of cards created.
static int ImportAnnotDoImport(ImportDialog* d) {
    WindowTab* tab = d->win->CurrentTab();
    if (!tab) {
        return 0;
    }
    DisplayModel* dm = tab->AsFixed();
    EngineBase* engine = dm ? dm->GetEngine() : nullptr;
    if (!engine || !EngineSupportsAnnotations(engine)) {
        logf("[fc] ImportAnnot - ERROR: current tab is not an annotation-capable PDF\n");
        return 0;
    }
    EngineMupdf* epdf = AsEngineMupdf(engine);
    if (!epdf) {
        return 0;
    }

    int created = 0;
    // Track intra-run dedup: pageNo + bounds
    struct SeenBounds {
        int pageNo;
        RectF bounds;
    };
    Vec<SeenBounds> seenThisRun;

    fz_context* ctx = epdf->Ctx();
    ScopedRecursiveMutex cs(&epdf->docLock);

    int pageCount = fz_count_pages(ctx, epdf->_doc);
    for (int pageIdx = 0; pageIdx < pageCount; pageIdx++) {
        int pageNo = pageIdx + 1; // 1-based

        bool hasAnnots = false;
        fz_try(ctx) {
            pdf_obj* pageObj = pdf_lookup_page_obj(ctx, epdf->pdfdoc, pageIdx);
            pdf_obj* annots = pageObj ? pdf_dict_get(ctx, pageObj, PDF_NAME(Annots)) : nullptr;
            hasAnnots = annots != nullptr && (pdf_is_array(ctx, annots) ? pdf_array_len(ctx, annots) > 0 : true);
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
        }
        if (!hasAnnots) {
            continue;
        }

        fz_page* page = fz_load_page(ctx, epdf->_doc, pageIdx);
        if (!page) {
            continue;
        }
        pdf_page* pdfpage = pdf_page_from_fz_page(ctx, page);
        if (!pdfpage) {
            fz_drop_page(ctx, page);
            continue;
        }

        for (pdf_annot* annot = pdf_first_annot(ctx, pdfpage); annot; annot = pdf_next_annot(ctx, annot)) {
            int annotType = pdf_annot_type(ctx, annot);

            bool isTargetType = false;
            if (annotType == PDF_ANNOT_HIGHLIGHT && d->chkHighlight)
                isTargetType = true;
            else if (annotType == PDF_ANNOT_UNDERLINE && d->chkUnderline)
                isTargetType = true;
            else if (annotType == PDF_ANNOT_SQUIGGLY && d->chkSquiggly)
                isTargetType = true;
            else if (annotType == PDF_ANNOT_STRIKE_OUT && d->chkStrikeOut)
                isTargetType = true;
            if (!isTargetType) {
                continue;
            }

            if (annotType == PDF_ANNOT_WIDGET) {
                continue;
            }

            const char* author = pdf_annot_author(ctx, annot);
            if (author && str::StartsWith(Str(author), StrL("TumatraPDF-Flashcard"))) {
                continue;
            }

            RectF bounds;
            Vec<RectF> rects;
            bool ok = false;
            fz_try(ctx) {
                fz_rect rect = pdf_bound_annot(ctx, annot);
                bounds = RectF(PointF(rect.x0, rect.y0), PointF(rect.x1, rect.y1));

                int nQuads = pdf_annot_quad_point_count(ctx, annot);
                for (int i = 0; i < nQuads; i++) {
                    fz_quad q = pdf_annot_quad_point(ctx, annot, i);
                    fz_rect qr = fz_rect_from_quad(q);
                    rects.Append(RectF(PointF(qr.x0, qr.y0), PointF(qr.x1, qr.y1)));
                }
                if (len(rects) == 0) {
                    rects.Append(bounds);
                }
                ok = true;
            }
            fz_catch(ctx) {
                fz_report_error(ctx);
            }
            if (!ok) {
                continue;
            }

            // Dedup against existing flashcards
            bool dup = false;
            for (int j = 0; j < len(tab->flashcard.cards); j++) {
                const Flashcard& ec = tab->flashcard.cards[j];
                if (FlashcardCardPageBoundsMatch(ec, pageNo, bounds)) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }

            // Intra-run dedup
            for (const SeenBounds& sb : seenThisRun) {
                if (sb.pageNo == pageNo && sb.bounds.x == bounds.x && sb.bounds.y == bounds.y &&
                    sb.bounds.dx == bounds.dx && sb.bounds.dy == bounds.dy) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }

            // Create the flashcard Highlight annotation with identical quad points
            Annotation* newAnnot = FlashcardCreateHighlightAnnot(engine, pageNo, rects, 0, 2);
            if (newAnnot) {
                created++;
                seenThisRun.Append({pageNo, bounds});
                // Mark as modified (same pattern as FlashcardCreateHighlightAnnot / CmdFlashcardAdd)
                MarkNotificationAsModified(epdf, newAnnot);
            }
        }

        fz_drop_page(ctx, page);
    }

    if (created > 0) {
        // Reload cards so the new ones are visible everywhere
        tab->flashcard.cards = FlashcardLoadFromDocument(epdf);
        tab->flashcard.cardsLoaded = true;
        FlashcardBuildPageIndex(tab->flashcard);
        if (d->win->flashcard.activeListCardTab == tab) {
            d->win->flashcard.activeListCardIdx = -1;
            d->win->flashcard.activeListCardTab = nullptr;
        }
        FlashcardToolbarUpdateCount(d->win);
        FlashcardToolbarUpdateState(d->win);
        FlashcardSidebarPopulate(d->win);
        MainWindowRerender(d->win);
    }

    return created;
}

static void ImportPaint(ImportDialog* d) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(d->hwnd, &ps);
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    SetBkMode(hdc, TRANSPARENT);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);

    WindowTab* tab = d->win->CurrentTab();
    TempStr curName = tab ? FlashcardTabLogName(tab) : StrL("?");
    int curCards = tab ? len(tab->flashcard.cards) : 0;

    // ---- Existing PDF-import area ----
    SetTextColor(hdc, ThemeWindowTextColor());
    RECT rcCap = d->rcTable;
    rcCap.bottom = rcCap.top + DpiScale(d->hwnd, 22);
    DrawTextW(hdc, L"Compare flashcards with another copy of this document:", -1, &rcCap,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    int colCardsW = DpiScale(d->hwnd, 64);
    int rowDy = DpiScale(d->hwnd, 26);
    int y = rcCap.bottom;
    // header row: | Document | Cards |
    SetTextColor(hdc, ThemeWindowDarkerTextColor());
    RECT rcHdr = {d->rcTable.left, y, d->rcTable.right - colCardsW - DpiScale(d->hwnd, 10), y + rowDy};
    DrawTextW(hdc, L"Document", -1, &rcHdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT rcHdrC = {d->rcTable.right - colCardsW, y, d->rcTable.right, y + rowDy};
    DrawTextW(hdc, L"Cards", -1, &rcHdrC, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    y += rowDy;
    RECT rcSep = {d->rcTable.left, y, d->rcTable.right, y + DpiScale(d->hwnd, 1)};
    FlashcardFillBg(hdc, rcSep, ThemeEdgeColor());
    y += DpiScale(d->hwnd, 5);
    SetTextColor(hdc, ThemeWindowTextColor());
    // row 1: current document
    RECT rcN1 = {d->rcTable.left, y, d->rcTable.right - colCardsW - DpiScale(d->hwnd, 10), y + rowDy};
    TempStr row1 = fmt("%s   (current)", Str(curName));
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(row1))), -1, &rcN1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT rcC1 = {d->rcTable.right - colCardsW, y, d->rcTable.right, y + rowDy};
    TempStr c1 = fmt("%d", curCards);
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(c1))), -1, &rcC1, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    y += rowDy;
    // row 2: picked source (or the empty-state hint)
    if (d->srcPath) {
        TempStr srcBase = path::GetBaseNameTemp(Str(d->srcPath));
        RECT rcN2 = {d->rcTable.left, y, d->rcTable.right - colCardsW - DpiScale(d->hwnd, 10), y + rowDy};
        DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(srcBase))), -1, &rcN2,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        RECT rcC2 = {d->rcTable.right - colCardsW, y, d->rcTable.right, y + rowDy};
        TempStr c2 = fmt("%d", d->srcCards);
        DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(c2))), -1, &rcC2, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    } else {
        RECT rcN2 = {d->rcTable.left, y, d->rcTable.right, y + rowDy};
        SetTextColor(hdc, ThemeWindowDarkerTextColor());
        DrawTextW(hdc, L"— pick a source PDF below —", -1, &rcN2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    // "New cards: N" summary (+ total imported during this dialog)
    SetTextColor(hdc, ThemeWindowTextColor());
    TempStr nl;
    if (d->srcPath && d->newCards >= 0) {
        nl = fmt("New cards: %d", d->newCards);
        if (d->importedTotal > 0) {
            nl = fmt("New cards: %d   (imported %d so far)", d->newCards, d->importedTotal);
        }
    } else {
        nl = fmt("New cards: —");
    }
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(nl))), -1, &d->rcNewLine, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    FlashcardDrawButton(hdc, d->rcPick, L"Select PDF...", false);
    FlashcardDrawButton(hdc, d->rcImportBtn, L"Import new cards to this document", false);

    // ---- Import from Annotations section (FC-IMP2) ----
    SetTextColor(hdc, ThemeWindowDarkerTextColor());
    DrawTextW(hdc, L"Convert this document's annotations:", -1, &d->rcAnnotCap, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Checkboxes are drawn by the system (BS_AUTOCHECKBOX), but we need to
    // ensure their text is set. The text is set at creation time in
    // FlashcardImportDialog, so nothing extra here.

    // Dry-run line
    SetTextColor(hdc, ThemeWindowTextColor());
    TempStr dr;
    if (d->annotToConvert > 0 || d->annotSkipped > 0) {
        dr = fmt("To convert: %d (skipping %d duplicates)", d->annotToConvert, d->annotSkipped);
    } else {
        dr = fmt("To convert: —");
    }
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(dr))), -1, &d->rcDryRun, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    FlashcardDrawButton(hdc, d->rcImportAnnotBtn, L"Import from Annotations", false);

    SelectObject(hdc, oldFont);
    EndPaint(d->hwnd, &ps);
}

static LRESULT CALLBACK ImportWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ImportDialog* d = gImportDialog;
    if (msg == WM_CREATE) {
        gImportDialog->hwnd = hwnd;
        return 0;
    }
    if (!d || d->hwnd != hwnd) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_SIZE:
            ImportLayout(d);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            ImportPaint(d);
            return 0;
        case WM_CTLCOLORSTATIC: {
            // Theme checkboxes (BS_AUTOCHECKBOX) and static text (dry-run) in dark mode.
            // SetWindowTheme(L"") forces classic path so CTLCOLOR is honored.
            HDC hdc = (HDC)wp;
            SetBkColor(hdc, ThemeWindowBackgroundColor());
            SetTextColor(hdc, ThemeWindowTextColor());
            return (LRESULT)FlashcardCtlColorBrush();
        }
        case WM_CTLCOLORBTN: {
            // Theme the "Import from Annotations" push button (classic path via SetWindowTheme).
            HDC hdc = (HDC)wp;
            SetBkColor(hdc, ThemeWindowBackgroundColor());
            SetTextColor(hdc, ThemeWindowTextColor());
            return (LRESULT)FlashcardCtlColorBrush();
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            // Checkbox clicks: recompute dry-run
            if ((id == IDC_FC_IMP_ANNOT_CHK_HIGHLIGHT || id == IDC_FC_IMP_ANNOT_CHK_UNDERLINE ||
                 id == IDC_FC_IMP_ANNOT_CHK_SQUIGGLY || id == IDC_FC_IMP_ANNOT_CHK_STRIKEOUT) &&
                code == BN_CLICKED) {
                // Update checkbox state from control
                d->chkHighlight = (SendMessageW(d->hwndChkHighlight, BM_GETCHECK, 0, 0) == BST_CHECKED);
                d->chkUnderline = (SendMessageW(d->hwndChkUnderline, BM_GETCHECK, 0, 0) == BST_CHECKED);
                d->chkSquiggly = (SendMessageW(d->hwndChkSquiggly, BM_GETCHECK, 0, 0) == BST_CHECKED);
                d->chkStrikeOut = (SendMessageW(d->hwndChkStrikeOut, BM_GETCHECK, 0, 0) == BST_CHECKED);
                ImportAnnotComputeDryRun(d);
                InvalidateRect(hwnd, &d->rcDryRun, FALSE);
                return 0;
            }
            // Import from Annotations button
            if (id == IDC_FC_IMP_ANNOT_BTN && code == BN_CLICKED) {
                int created = ImportAnnotDoImport(d);
                d->importedTotal += created;
                // Update dry-run after import (usually 0)
                ImportAnnotComputeDryRun(d);
                InvalidateRect(hwnd, nullptr, FALSE);
                logf("[fc] ImportAnnot - created %d new card(s), total imported this session %d\n", created,
                     d->importedTotal);
                return 0;
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            if (PtInRect(&d->rcPick, pt)) {
                ImportPickSource(d);
            } else if (PtInRect(&d->rcImportBtn, pt)) {
                ImportDoImport(d);
            }
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void FlashcardImportDialog(MainWindow* win) {
    WindowTab* tab = win->CurrentTab();
    if (!tab) {
        logf("[fc] Import window - ERROR: no current tab\n");
        return;
    }
    DisplayModel* dm = tab->AsFixed();
    EngineBase* engine = dm ? dm->GetEngine() : nullptr;
    if (!engine || !EngineSupportsAnnotations(engine)) {
        logf("[fc] Import window - ERROR: current tab is not an annotation-capable PDF\n");
        return;
    }
    FlashcardEnsureTabCards(tab);
    FlashcardRegisterDialogClass(L"TUMATRA_FLASHCARD_IMPORT", ImportWndProc);
    HWND hwndParent = win->hwndFrame;
    ImportDialog dlg; // no {}: explicit-ctor members
    dlg.win = win;
    gImportDialog = &dlg;
    // Increased height from 360 to 500 for the Import from Annotations section
    HWND hwnd = FlashcardCreateDialogWindow(L"TUMATRA_FLASHCARD_IMPORT", L"Import Flashcards", 560, 500, hwndParent);
    if (!hwnd) {
        gImportDialog = nullptr;
        return;
    }
    logf("[fc] Import window - opened\n");
    ImportLayout(&dlg);

    // Create checkbox controls for Import from Annotations (FC-IMP2)
    HINSTANCE hinst = GetModuleHandle(nullptr);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    dlg.hwndChkHighlight = CreateWindowExW(
        0, L"Button", L"Highlight", BS_AUTOCHECKBOX | WS_CHILD | WS_VISIBLE | WS_TABSTOP, dlg.rcChkHighlight.left,
        dlg.rcChkHighlight.top, dlg.rcChkHighlight.right - dlg.rcChkHighlight.left,
        dlg.rcChkHighlight.bottom - dlg.rcChkHighlight.top, hwnd, (HMENU)(INT_PTR)IDC_FC_IMP_ANNOT_CHK_HIGHLIGHT, hinst,
        nullptr);
    SetWindowTheme(dlg.hwndChkHighlight, L"", L"");
    dlg.hwndChkUnderline = CreateWindowExW(
        0, L"Button", L"Underline", BS_AUTOCHECKBOX | WS_CHILD | WS_VISIBLE | WS_TABSTOP, dlg.rcChkUnderline.left,
        dlg.rcChkUnderline.top, dlg.rcChkUnderline.right - dlg.rcChkUnderline.left,
        dlg.rcChkUnderline.bottom - dlg.rcChkUnderline.top, hwnd, (HMENU)(INT_PTR)IDC_FC_IMP_ANNOT_CHK_UNDERLINE, hinst,
        nullptr);
    SetWindowTheme(dlg.hwndChkUnderline, L"", L"");
    dlg.hwndChkSquiggly =
        CreateWindowExW(0, L"Button", L"Squiggly", BS_AUTOCHECKBOX | WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                        dlg.rcChkSquiggly.left, dlg.rcChkSquiggly.top, dlg.rcChkSquiggly.right - dlg.rcChkSquiggly.left,
                        dlg.rcChkSquiggly.bottom - dlg.rcChkSquiggly.top, hwnd,
                        (HMENU)(INT_PTR)IDC_FC_IMP_ANNOT_CHK_SQUIGGLY, hinst, nullptr);
    SetWindowTheme(dlg.hwndChkSquiggly, L"", L"");
    dlg.hwndChkStrikeOut = CreateWindowExW(
        0, L"Button", L"StrikeOut", BS_AUTOCHECKBOX | WS_CHILD | WS_VISIBLE | WS_TABSTOP, dlg.rcChkStrikeOut.left,
        dlg.rcChkStrikeOut.top, dlg.rcChkStrikeOut.right - dlg.rcChkStrikeOut.left,
        dlg.rcChkStrikeOut.bottom - dlg.rcChkStrikeOut.top, hwnd, (HMENU)(INT_PTR)IDC_FC_IMP_ANNOT_CHK_STRIKEOUT, hinst,
        nullptr);
    SetWindowTheme(dlg.hwndChkStrikeOut, L"", L"");

    // Static dry-run text
    dlg.hwndDryRun =
        CreateWindowExW(0, WC_STATICW, L"", SS_LEFT | WS_CHILD | WS_VISIBLE, dlg.rcDryRun.left, dlg.rcDryRun.top,
                        dlg.rcDryRun.right - dlg.rcDryRun.left, dlg.rcDryRun.bottom - dlg.rcDryRun.top, hwnd,
                        (HMENU)(INT_PTR)IDC_FC_IMP_ANNOT_DRYRUN, hinst, nullptr);
    SetWindowTheme(dlg.hwndDryRun, L"", L"");

    // Import from Annotations button
    dlg.hwndImportAnnotBtn = CreateWindowExW(
        0, L"Button", L"Import from Annotations", BS_PUSHBUTTON | WS_CHILD | WS_VISIBLE | WS_TABSTOP,
        dlg.rcImportAnnotBtn.left, dlg.rcImportAnnotBtn.top, dlg.rcImportAnnotBtn.right - dlg.rcImportAnnotBtn.left,
        dlg.rcImportAnnotBtn.bottom - dlg.rcImportAnnotBtn.top, hwnd, (HMENU)(INT_PTR)IDC_FC_IMP_ANNOT_BTN, hinst,
        nullptr);
    SetWindowTheme(dlg.hwndImportAnnotBtn, L"", L"");

    // Set font for all new controls
    SendMessageW(dlg.hwndChkHighlight, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndChkUnderline, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndChkSquiggly, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndChkStrikeOut, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndDryRun, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndImportAnnotBtn, WM_SETFONT, (WPARAM)font, TRUE);

    // Initialize checkboxes (all checked by default)
    CheckDlgButton(hwnd, IDC_FC_IMP_ANNOT_CHK_HIGHLIGHT, BST_CHECKED);
    CheckDlgButton(hwnd, IDC_FC_IMP_ANNOT_CHK_UNDERLINE, BST_CHECKED);
    CheckDlgButton(hwnd, IDC_FC_IMP_ANNOT_CHK_SQUIGGLY, BST_CHECKED);
    CheckDlgButton(hwnd, IDC_FC_IMP_ANNOT_CHK_STRIKEOUT, BST_CHECKED);
    dlg.chkHighlight = dlg.chkUnderline = dlg.chkSquiggly = dlg.chkStrikeOut = true;

    // Initial dry-run computation
    ImportAnnotComputeDryRun(&dlg);

    FlashcardRunModalDialog(hwnd, hwndParent, nullptr);
    ::free(dlg.srcPath);
    gImportDialog = nullptr;
}

// ---- Session window --------------------------------------------------------
// Toolbar "Session" button (s30-D): search field + multi-select list of every
// book in the study history — | PDF | cards | due | last reviewed | tags |
// (tags column is a placeholder until a tags data model exists). "Open
// Session" launches a NEW app window with all checked books (their saved
// docPaths); books missing on disk are skipped + logged. Combined with the
// global-session cross-doc study mode this becomes a study session over
// several books. Every step is [fc]-logged.

struct SessionDialog {
    HWND hwnd = nullptr;
    MainWindow* win = nullptr;
    HWND hwndSearch = nullptr;
    HWND hwndList = nullptr;
    Vec<FlashcardStudyDocInfo> docs; // every book in the study dir
    Vec<bool> checked;               // parallel to docs
    Vec<int> displayIdx;             // listbox row -> docs index (search filter)
    RECT rcOpen{};
};

static SessionDialog* gSessionDialog = nullptr;
static WNDPROC gSessionSearchOrigProc = nullptr;

// refill the listbox with the rows matching the search text (case-insensitive
// substring on the book name; empty text = all rows)
static void SessionApplyFilter(SessionDialog* d) {
    d->displayIdx.Reset();
    Str filter;
    if (d->hwndSearch) {
        filter = FcGetEditText(d->hwndSearch);
    }
    for (int i = 0; i < len(d->docs); i++) {
        const FlashcardStudyDocInfo& info = d->docs[i];
        Str name(info.docName && len(info.docName) > 0 ? info.docName : info.fileName);
        if (len(filter) == 0 || str::ContainsI(name, filter)) {
            d->displayIdx.Append(i);
        }
    }
    if (d->hwndList) {
        SendMessageW(d->hwndList, LB_RESETCONTENT, 0, 0);
        for (int k = 0; k < len(d->displayIdx); k++) {
            int idx = d->displayIdx[k];
            Str name(d->docs[idx].docName && len(d->docs[idx].docName) > 0 ? d->docs[idx].docName
                                                                           : d->docs[idx].fileName);
            SendMessageW(d->hwndList, LB_ADDSTRING, 0, (LPARAM)CWStrTemp(ToWStrTemp(name)));
            SendMessageW(d->hwndList, LB_SETITEMDATA, k, (LPARAM)idx);
        }
        SendMessageW(d->hwndList, LB_SETCURSEL, (WPARAM)-1, 0);
    }
    logf("[fc] Session - list rebuilt: %d row(s) match\n", len(d->displayIdx));
}

static void SessionReloadList(SessionDialog* d) {
    ConfigFreeDocs(d->docs);
    d->checked.Reset();
    FlashcardStudyListDocs(d->docs);
    for (int i = 0; i < len(d->docs); i++) {
        d->checked.Append(false);
    }
    SessionApplyFilter(d);
}

static void SessionLayout(SessionDialog* d) {
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    int w = rc.right;
    int h = rc.bottom;
    int pad = DpiScale(d->hwnd, 14);
    int capDy = DpiScale(d->hwnd, 22);
    int editH = DpiScale(d->hwnd, 26);
    int btnH = DpiScale(d->hwnd, 44);
    int y = pad + capDy + DpiScale(d->hwnd, 4);
    if (d->hwndSearch) {
        MoveWindow(d->hwndSearch, pad, y, w - 2 * pad, editH, TRUE);
    }
    y += editH + DpiScale(d->hwnd, 10);
    int yBtn = h - pad - btnH;
    if (d->hwndList) {
        MoveWindow(d->hwndList, pad, y, w - 2 * pad, yBtn - DpiScale(d->hwnd, 10) - y, TRUE);
    }
    int openW = DpiScale(d->hwnd, 200);
    int x0 = (w - openW) / 2;
    if (x0 < 0) {
        x0 = 0;
    }
    d->rcOpen = {x0, yBtn, x0 + openW, yBtn + btnH};
}

// one row: [checkbox] (dot) name | cards | due | last reviewed | tags
static void SessionDrawListItem(SessionDialog* d, const DRAWITEMSTRUCT* dis) {
    DsAccents ac = DsAccentsGet();
    int idx = (int)dis->itemData;
    if (idx < 0 || idx >= len(d->docs)) {
        return;
    }
    const FlashcardStudyDocInfo& info = d->docs[idx];
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowTextColor());
    int pad = DpiScale(d->hwnd, 6);
    int gap = DpiScale(d->hwnd, 10);
    // checkbox (blue = checked, Filter-window visual language)
    int boxD = DpiScale(d->hwnd, 13);
    RECT rcBox = {rc.left + pad, (rc.top + rc.bottom - boxD) / 2, rc.left + pad + boxD,
                  (rc.top + rc.bottom - boxD) / 2 + boxD};
    FlashcardFillBg(hdc, rcBox, d->checked[idx] ? ac.accentBlue : ThemeWindowControlBackgroundColor());
    // sync dot (green/red/grey, same as the Settings window)
    int dotD = DpiScale(d->hwnd, 8);
    int dotX = rcBox.right + pad;
    {
        int dotY = (rc.top + rc.bottom - dotD) / 2;
        COLORREF col = ac.textMuted;
        if (info.syncStatus == 1) {
            col = ac.accentGreen;
        } else if (info.syncStatus == 2) {
            col = ac.accentRed;
        }
        HBRUSH br = CreateSolidBrush(col);
        HGDIOBJ oldBr = SelectObject(hdc, br);
        HGDIOBJ oldPen = SelectObject(hdc, GetStockObject(NULL_PEN));
        Ellipse(hdc, dotX, dotY, dotX + dotD, dotY + dotD);
        SelectObject(hdc, oldPen);
        SelectObject(hdc, oldBr);
        DeleteObject(br);
    }
    // columns: tags | last reviewed | due | cards (right-aligned), name left
    int cTagsW = DpiScale(d->hwnd, 56);
    int cLastW = DpiScale(d->hwnd, 110);
    int cNumW = DpiScale(d->hwnd, 56);
    auto drawRight = [&](int xRight, TempStr txt) {
        RECT rcT = {xRight - cNumW, rc.top, xRight, rc.bottom};
        DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(txt))), -1, &rcT, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    };
    int xRightBase = rc.right - pad - cTagsW;
    // tags column (placeholder — no data model yet)
    {
        RECT rcT = {xRightBase, rc.top, rc.right - pad, rc.bottom};
        SetTextColor(hdc, ThemeWindowDarkerTextColor());
        DrawTextW(hdc, L"—", -1, &rcT, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        SetTextColor(hdc, ThemeWindowTextColor());
    }
    RECT rcDate = {xRightBase - gap - cLastW, rc.top, xRightBase - gap, rc.bottom};
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(ConfigFormatDateTemp(info.lastReviewedAt)))), -1, &rcDate,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    drawRight(xRightBase - gap - cLastW - gap - cNumW, fmt("%d", info.dueCount));
    drawRight(xRightBase - gap - cLastW - 2 * (gap + cNumW), fmt("%d", info.totalCards));
    RECT rcName = rc;
    rcName.left = dotX + dotD + pad;
    rcName.right = xRightBase - gap - cLastW - 2 * (gap + cNumW) - pad;
    Str name(info.docName && len(info.docName) > 0 ? info.docName : info.fileName);
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(name)), -1, &rcName,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(hdc, oldFont);
}

static void SessionToggleItem(SessionDialog* d, int row) {
    int idx = (int)SendMessageW(d->hwndList, LB_GETITEMDATA, row, 0);
    if (idx < 0 || idx >= len(d->docs)) {
        return;
    }
    d->checked[idx] = !d->checked[idx];
    int nChecked = 0;
    for (int i = 0; i < len(d->checked); i++) {
        if (d->checked[i]) {
            nChecked++;
        }
    }
    logf("[fc] Session - %s book %d ('%s'), %d checked\n", d->checked[idx] ? StrL("checked") : StrL("unchecked"), idx,
         Str(d->docs[idx].docName ? d->docs[idx].docName : "?"), nChecked);
    // clear the selection so clicking the SAME row again still fires
    SendMessageW(d->hwndList, LB_SETCURSEL, (WPARAM)-1, 0);
    InvalidateRect(d->hwnd, nullptr, FALSE);
}

// launch a NEW app window with every CHECKED book that still exists on disk
static void SessionOpenSelected(SessionDialog* d) {
    int n = 0;
    int skipped = 0;
    str::Builder cmd;
    for (int i = 0; i < len(d->docs); i++) {
        if (!d->checked[i]) {
            continue;
        }
        FlashcardStudyDocInfo& info = d->docs[i];
        if (!info.docPath || !file::Exists(Str(info.docPath))) {
            skipped++;
            logf("[fc] Session - skipped '%s': PDF missing at '%s'\n", Str(info.docName ? info.docName : "?"),
                 Str(info.docPath ? info.docPath : "(none)"));
            continue;
        }
        cmd.AppendChar('"');
        cmd.Append(Str(info.docPath));
        cmd.AppendChar('"');
        cmd.AppendChar(' ');
        n++;
    }
    if (n == 0) {
        logf("[fc] Session - nothing to open (%d checked book(s) missing on disk)\n", skipped);
        return;
    }
    WCHAR exeW[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exeW, dimof(exeW));
    str::Builder full;
    full.AppendChar('"');
    full.Append(Str(ToUtf8Temp(WStr(exeW))));
    full.AppendChar('"');
    full.AppendChar(' ');
    Str cmdTail = cmd.TakeStr();
    full.Append(cmdTail);
    Str cmdline = full.TakeStr();
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    WCHAR* cmdW = CWStrTemp(ToWStrTemp(cmdline));
    BOOL ok = CreateProcessW(nullptr, cmdW, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    if (ok) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    logf("[fc] Session - launched new window with %d book(s) (skipped %d missing) ok=%d\n", n, skipped, ok ? 1 : 0);
}

static void SessionPaint(SessionDialog* d) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(d->hwnd, &ps);
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    SetBkMode(hdc, TRANSPARENT);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);
    SetTextColor(hdc, ThemeWindowDarkerTextColor());
    int pad = DpiScale(d->hwnd, 14);
    int capDy = DpiScale(d->hwnd, 22);
    RECT rcCap = {pad, pad, rc.right - pad, pad + capDy};
    DrawTextW(hdc, L"Search your studied books:", -1, &rcCap, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    FlashcardDrawButton(hdc, d->rcOpen, L"Open Session", false);
    SelectObject(hdc, oldFont);
    EndPaint(d->hwnd, &ps);
}

static LRESULT CALLBACK SessionSearchProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        SendMessageW(GetParent(hwnd), WM_CLOSE, 0, 0);
        return 0;
    }
    return CallWindowProc(gSessionSearchOrigProc, hwnd, msg, wp, lp);
}

static LRESULT CALLBACK SessionWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SessionDialog* d = gSessionDialog;
    if (msg == WM_CREATE) {
        gSessionDialog->hwnd = hwnd;
        return 0;
    }
    if (!d || d->hwnd != hwnd) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_SIZE:
            SessionLayout(d);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            SessionPaint(d);
            return 0;
        case WM_MEASUREITEM: {
            MEASUREITEMSTRUCT* mis = (MEASUREITEMSTRUCT*)lp;
            if (mis->CtlID == IDC_FC_SESSION_LIST) {
                mis->itemHeight = DpiScale(hwnd, 24);
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            DRAWITEMSTRUCT* dis = (DRAWITEMSTRUCT*)lp;
            if (dis->CtlID == IDC_FC_SESSION_LIST) {
                SessionDrawListItem(d, dis);
                return TRUE;
            }
            break;
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            // theme the search EDIT / book LISTBOX interiors (dark mode)
            HDC hdc = (HDC)wp;
            SetBkColor(hdc, ThemeWindowBackgroundColor());
            SetTextColor(hdc, ThemeWindowTextColor());
            return (LRESULT)FlashcardCtlColorBrush();
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FC_SESSION_SEARCH && code == EN_CHANGE) {
                SessionApplyFilter(d);
                return 0;
            }
            if (id == IDC_FC_SESSION_LIST && code == LBN_SELCHANGE) {
                int sel = (int)SendMessageW(d->hwndList, LB_GETCURSEL, 0, 0);
                if (sel >= 0) {
                    SessionToggleItem(d, sel);
                }
                return 0;
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            if (PtInRect(&d->rcOpen, pt)) {
                SessionOpenSelected(d);
            }
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void FlashcardSessionDialog(MainWindow* win) {
    FlashcardRegisterDialogClass(L"TUMATRA_FLASHCARD_SESSION", SessionWndProc);
    HWND hwndParent = win->hwndFrame;
    SessionDialog dlg; // no {}: Vec's default ctor is explicit
    dlg.win = win;
    gSessionDialog = &dlg;
    HWND hwnd = FlashcardCreateDialogWindow(L"TUMATRA_FLASHCARD_SESSION", L"Study Session", 640, 520, hwndParent);
    if (!hwnd) {
        gSessionDialog = nullptr;
        return;
    }
    logf("[fc] Session window - opened\n");

    // child controls: search EDIT + book LISTBOX
    HINSTANCE hinst = GetModuleHandle(nullptr);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    dlg.hwndSearch =
        CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", nullptr, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0,
                        0, 0, hwnd, (HMENU)IDC_FC_SESSION_SEARCH, hinst, nullptr);
    dlg.hwndList = CreateWindowExW(0, L"LISTBOX", nullptr,
                                   WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_BORDER | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
                                       LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
                                   0, 0, 0, 0, hwnd, (HMENU)IDC_FC_SESSION_LIST, hinst, nullptr);
    SendMessageW(dlg.hwndSearch, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndList, WM_SETFONT, (WPARAM)font, TRUE);

    // subclass the search edit: Esc closes (typing filters via EN_CHANGE)
    if (nullptr == gSessionSearchOrigProc) {
        gSessionSearchOrigProc = (WNDPROC)GetWindowLongPtr(dlg.hwndSearch, GWLP_WNDPROC);
    }
    SetWindowLongPtr(dlg.hwndSearch, GWLP_WNDPROC, (LONG_PTR)SessionSearchProc);

    SessionReloadList(&dlg);
    SessionLayout(&dlg);
    FlashcardRunModalDialog(hwnd, hwndParent, dlg.hwndSearch);
    ConfigFreeDocs(dlg.docs);
    gSessionDialog = nullptr;
}

// ---- Study Order options dialog -------------------------------------------
// Opens from the toolbar "Order" button. Two groups:
//   Review order:  [Sequential] [Random]
//   New cards:     [Before due] [After due] [Mixed]
// Every option click applies INSTANTLY (persists the setting, rebuilds the
// study order and restarts from its first card when a session is active).
// Close with the X or Esc — there is no OK because everything already applied.

struct OrderOptionsDialog {
    HWND hwnd = nullptr;
    MainWindow* win = nullptr;
    RECT rcSeq{}, rcRandom{};
    RECT rcNewFirst{}, rcNewLast{}, rcNewMixed{};
    RECT rcBtns[5]{}; // hit-test helpers in the same order as the constants below
};

static OrderOptionsDialog* gOrderOptionsDialog = nullptr;

enum {
    kOrderOptSeq = 0,
    kOrderOptRandom = 1,
    kOrderOptNewFirst = 2,
    kOrderOptNewLast = 3,
    kOrderOptNewMixed = 4,
};

static void OrderOptionsLayout(OrderOptionsDialog* d) {
    int pad = DpiScale(d->hwnd, 14);
    int btnW = DpiScale(d->hwnd, 110);
    int btnH = DpiScale(d->hwnd, 40);
    int gap = DpiScale(d->hwnd, 10);
    int capDy = DpiScale(d->hwnd, 24);
    int y = pad;
    // group 1 caption + buttons
    y += capDy;
    int x = pad;
    d->rcSeq = {x, y, x + btnW, y + btnH};
    x += btnW + gap;
    d->rcRandom = {x, y, x + btnW, y + btnH};
    y += btnH + pad;
    // group 2 caption + buttons
    y += capDy;
    x = pad;
    d->rcNewFirst = {x, y, x + btnW, y + btnH};
    x += btnW + gap;
    d->rcNewLast = {x, y, x + btnW, y + btnH};
    x += btnW + gap;
    d->rcNewMixed = {x, y, x + btnW, y + btnH};
    y += btnH + pad;
    d->rcBtns[kOrderOptSeq] = d->rcSeq;
    d->rcBtns[kOrderOptRandom] = d->rcRandom;
    d->rcBtns[kOrderOptNewFirst] = d->rcNewFirst;
    d->rcBtns[kOrderOptNewLast] = d->rcNewLast;
    d->rcBtns[kOrderOptNewMixed] = d->rcNewMixed;
}

static void OrderOptionsDrawOption(HWND hwnd, HDC hdc, const RECT& rc, const WCHAR* label, bool checked) {
    DsAccents ac = DsAccentsGet();
    // flat button: border + radio dot + label; the checked one gets the
    // accent border and a filled dot. Theme colors so it works in dark mode.
    FlashcardFillBg(hdc, rc, checked ? ThemeHotBackgroundColor() : ThemeWindowControlBackgroundColor());
    HPEN pen = CreatePen(PS_SOLID, checked ? 2 : 1, checked ? ac.accentBlue : ThemeEdgeColor());
    HPEN oldPen = (HPEN)SelectObject(hdc, pen);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    DeleteObject(pen);
    // radio dot at the left
    int cy = (rc.top + rc.bottom) / 2;
    int dotR = DpiScale(hwnd, 4); // dot radius, dpi-scaled
    RECT dot = {rc.left + dotR * 2, cy - dotR, rc.left + dotR * 2 + 2 * dotR, cy + dotR};
    HBRUSH dotBg = CreateSolidBrush(checked ? ac.accentBlue : ThemeWindowBackgroundColor());
    HBRUSH oldDotBg = (HBRUSH)SelectObject(hdc, dotBg);
    Ellipse(hdc, dot.left, dot.top, dot.right, dot.bottom);
    SelectObject(hdc, oldDotBg);
    DeleteObject(dotBg);
    if (!checked) {
        HPEN dotPen = CreatePen(PS_SOLID, 1, ThemeEdgeColor());
        HPEN oldDotPen = (HPEN)SelectObject(hdc, dotPen);
        Ellipse(hdc, dot.left, dot.top, dot.right, dot.bottom);
        SelectObject(hdc, oldDotPen);
        DeleteObject(dotPen);
    }
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowTextColor());
    RECT rcText = rc;
    rcText.left = dot.right + DpiScale(hwnd, 4);
    DrawTextW(hdc, label, -1, &rcText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void OrderOptionsPaint(OrderOptionsDialog* d) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(d->hwnd, &ps);
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowDarkerTextColor());
    int pad = DpiScale(d->hwnd, 14);
    RECT cap1 = {pad, pad, rc.right - pad, pad + DpiScale(d->hwnd, 24)};
    DrawTextW(hdc, L"Review order", -1, &cap1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT cap2 = {pad, d->rcNewFirst.top - DpiScale(d->hwnd, 24), rc.right - pad, d->rcNewFirst.top};
    DrawTextW(hdc, L"New cards", -1, &cap2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    bool isRandom = gGlobalPrefs->flashcardSettings.randomOrder;
    int pos = gGlobalPrefs->flashcardSettings.newCardsPosition;
    OrderOptionsDrawOption(d->hwnd, hdc, d->rcSeq, L"Sequential", !isRandom);
    OrderOptionsDrawOption(d->hwnd, hdc, d->rcRandom, L"Random", isRandom);
    OrderOptionsDrawOption(d->hwnd, hdc, d->rcNewFirst, L"Before due", pos == 0);
    OrderOptionsDrawOption(d->hwnd, hdc, d->rcNewLast, L"After due", pos == 1);
    OrderOptionsDrawOption(d->hwnd, hdc, d->rcNewMixed, L"Mixed", pos == 2);
    EndPaint(d->hwnd, &ps);
}

static LRESULT CALLBACK OrderOptionsWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    OrderOptionsDialog* d = gOrderOptionsDialog;
    if (msg == WM_CREATE) {
        gOrderOptionsDialog->hwnd = hwnd;
        return 0;
    }
    if (!d || d->hwnd != hwnd) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_SIZE:
            OrderOptionsLayout(d);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        case WM_ERASEBKGND:
            return 1; // painted in WM_PAINT
        case WM_PAINT:
            OrderOptionsPaint(d);
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            bool isRandom = gGlobalPrefs->flashcardSettings.randomOrder;
            int pos = gGlobalPrefs->flashcardSettings.newCardsPosition;
            int opt = -1;
            if (PtInRect(&d->rcSeq, pt)) {
                opt = kOrderOptSeq;
            } else if (PtInRect(&d->rcRandom, pt)) {
                opt = kOrderOptRandom;
            } else if (PtInRect(&d->rcNewFirst, pt)) {
                opt = kOrderOptNewFirst;
            } else if (PtInRect(&d->rcNewLast, pt)) {
                opt = kOrderOptNewLast;
            } else if (PtInRect(&d->rcNewMixed, pt)) {
                opt = kOrderOptNewMixed;
            }
            if (opt == kOrderOptSeq) {
                gGlobalPrefs->flashcardSettings.randomOrder = false;
            } else if (opt == kOrderOptRandom) {
                gGlobalPrefs->flashcardSettings.randomOrder = true;
            } else if (opt == kOrderOptNewFirst) {
                gGlobalPrefs->flashcardSettings.newCardsPosition = 0;
            } else if (opt == kOrderOptNewLast) {
                gGlobalPrefs->flashcardSettings.newCardsPosition = 1;
            } else if (opt == kOrderOptNewMixed) {
                gGlobalPrefs->flashcardSettings.newCardsPosition = 2;
            }
            if (opt >= 0) {
                logf("[fc] OrderOptions - order=%s newCardsPosition=%d (was order=%s pos=%d)\n",
                     gGlobalPrefs->flashcardSettings.randomOrder ? StrL("random") : StrL("sequential"),
                     gGlobalPrefs->flashcardSettings.newCardsPosition, isRandom ? StrL("random") : StrL("sequential"),
                     pos);
                // instant apply: persist + rebuild + restart from first card
                FlashcardApplyStudyOrder(d->win);
                InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void FlashcardOrderOptionsDialog(MainWindow* win) {
    FlashcardRegisterDialogClass(L"TUMATRA_FLASHCARD_ORDER", OrderOptionsWndProc);
    HWND hwndParent = win->hwndFrame;
    OrderOptionsDialog dlg; // no {}: Vec's default ctor is explicit
    dlg.win = win;
    gOrderOptionsDialog = &dlg; // stack-local: safe, the modal pump below owns it
    HWND hwnd = FlashcardCreateDialogWindow(L"TUMATRA_FLASHCARD_ORDER", L"Study Order", 388, 218, hwndParent);
    if (!hwnd) {
        gOrderOptionsDialog = nullptr;
        return;
    }
    logf("[fc] OrderOptions - dialog opened\n");
    FlashcardRunModalDialog(hwnd, hwndParent);
    gOrderOptionsDialog = nullptr;
}

// ---- Study Filter dialog ---------------------------------------------------
// Opens from the toolbar "Filter" button. Layout (top to bottom):
//   [x] Session study                           — session scope switch (on/off)
//   Documents in session:                       — owner-drawn checkbox list
//   | [ ] C:\docs\book1.pdf                     — check to include in study
//   | [ ] C:\docs\book2.pdf                     -- ignored when Session study ON
//   +------------------------------------+
//   Page filter:       [EDIT expression] — "1-15;20-25;-22-23;"
//   Chapters (bookmarks):                 — checkbox mirror of the
//   +------------------------------------+           TOC; checking a bookmark
//   | [ ] Chapter 1 (1-15)               |           injects its page range
//   | [ ] Chapter 2 (16-30)              |           into the expression
//   +------------------------------------+
//   [Filters: ON/OFF] [Clear Filters]    — clear is a 2s hold (Apply removed: auto-applies on every change)
//
// Apply happens on: Enter in the edit, every checkbox click (bookmark or
// session doc), the ON/OFF toggle, the Session study switch and the Clear
// hold. X / Esc closes and keeps the last APPLIED state (pending typed text
// is not applied).
// Each book keeps its own filter (per-tab); the cross-doc checkbox is the
// window-level session scope: current document vs all PDF tabs of THIS
// window (tabs dragged to another window no longer count).

enum {
    IDC_FC_FILTER_EDIT = 60001,
    IDC_FC_FILTER_LIST = 60002,
    IDC_FC_FILTER_SESSION_DOCS = 60003,
    IDC_FC_FILTER_STARS = 60004,
};

struct FilterBookmarkItem {
    TocItem* tocItem = nullptr; // borrowed: owned by tab->currToc
    int depth = 0;
    int pageFrom = 1;
    int pageTo = 1;
};

struct FilterOptionsDialog {
    HWND hwnd = nullptr;
    MainWindow* win = nullptr;
    WindowTab* tab = nullptr; // the tab whose filter is being edited
    HWND hwndEdit = nullptr;
    HWND hwndList = nullptr;        // bookmark listbox (owner-drawn)
    HWND hwndListSession = nullptr; // session document listbox (owner-drawn)
    HWND hwndListStars = nullptr;   // star level selector listbox (owner-drawn)
    Vec<FilterBookmarkItem> bmItems;
    Vec<bool> bmChecked;
    Vec<Str> sessionDocPaths;      // document paths of the session's loaded PDF tabs
    Vec<Str> sessionDocNames;      // base file name of each session doc (for display only)
    Vec<int> sessionDocCardCounts; // number of cards in each session doc (computed at build time)
    Vec<bool> sessionDocChecked;   // which session docs are selected for study (ALL true on open)
    // Star level filter checkboxes (0=dash, 1=1star, 2=2stars, 3=3stars)
    bool starsChecked[4] = {true, true, true, true}; // all included by default
    // INVARIANT: at least one session doc stays checked. An empty selection would silently
    // fall back to "current document" scope (BuildFilteredStudyOrder honours sessionDocSelection
    // only when it is non-empty), so unchecking the last doc is a no-op.
    RECT rcCrossDoc{};
    RECT rcSessionCaption{}; // "Documents in session:" caption
    RECT rcListSession{};    // session document listbox rect
    RECT rcStarsCaption{};   // "Stars:" caption
    RECT rcListStars{};      // star level selector listbox rect
    RECT rcEditCaption{}, rcListCaption{};
    RECT rcToggle{}, rcClear{}, rcApply{};
    int holdingClear = 0; // 0 none, 1 holding the Clear button
    ULONGLONG holdStartTick = 0;
    int holdMs = 2000;
    double progress = 1.0; // 1 = full drain line, drains to 0 during the hold
};

static FilterOptionsDialog* gFilterOptionsDialog = nullptr;
static WNDPROC gFilterEditOrigProc = nullptr;

// Flatten the TOC depth-first in document order: an item, then its whole
// subtree, then its next sibling. Items with no valid page are skipped but
// still traversed (their children may point to pages).
// Safety caps: max depth 64, max items 2000 (prevents cycles / malformed outlines).
static void FilterFlattenTocItem(TocItem* item, int depth, Vec<TocItem*>& flat, Vec<int>& depths) {
    constexpr int kMaxDepth = 64;
    constexpr int kMaxItems = 2000;
    if (!item || depth > kMaxDepth || len(flat) >= kMaxItems) {
        if (depth > kMaxDepth) {
            logf("[fc] Filter - depth cap %d reached, stopping traversal\n", kMaxDepth);
        }
        if (len(flat) >= kMaxItems) {
            logf("[fc] Filter - item cap %d reached, stopping traversal\n", kMaxItems);
        }
        return;
    }
    // Iterative sibling walk (while-loop), recurse only into children.
    // This matches the correct pattern in CommandPaletteCollect.cpp:CollectTocRec.
    for (TocItem* cur = item; cur && len(flat) < kMaxItems; cur = cur->next) {
        if (cur->pageNo >= 1) {
            flat.Append(cur);
            depths.Append(depth);
        }
        if (cur->child) {
            FilterFlattenTocItem(cur->child, depth + 1, flat, depths);
        }
    }
}

// Build the bookmark mirror. A bookmark's range runs from its own page to the
// page BEFORE the next bookmark in flattened order (children included), so a
// parent's range naturally covers all its sub-levels; the last one extends
// to the end of the document.
static void FilterBuildBookmarkItems(FilterOptionsDialog* d) {
    d->bmItems.Reset();
    d->bmChecked.Reset();
    DisplayModel* dm = d->tab->AsFixed();
    if (!dm) {
        return;
    }
    int pageCount = dm->PageCount();
    // FIX: obtain TOC from the controller (engine-owned), not from tab->currToc.
    // tab->currToc is only set when the Bookmarks panel loads (LoadTocTree),
    // so the filter dialog was empty on first open.
    // The engine caches the TocTree and owns it; we only borrow the pointer.
    TocTree* toc = d->tab->ctrl->GetToc();
    if (!toc || !toc->root) {
        logf("[fc] Filter - no TOC, bookmark mirror empty\n");
        return;
    }
    Vec<TocItem*> flat;
    Vec<int> depths;
    // Walk the root's children (top-level bookmarks). FilterFlattenTocItem
    // handles the sibling iteration internally via while-loop.
    if (toc->root->child) {
        FilterFlattenTocItem(toc->root->child, 0, flat, depths);
    }
    for (int i = 0; i < len(flat); i++) {
        FilterBookmarkItem item;
        item.tocItem = flat[i];
        item.depth = depths[i];
        item.pageFrom = flat[i]->pageNo;
        item.pageTo = (i + 1 < len(flat)) ? flat[i + 1]->pageNo - 1 : pageCount;
        if (item.pageTo < item.pageFrom) {
            item.pageTo = item.pageFrom; // next bookmark starts on the same page
        }
        d->bmItems.Append(item);
        d->bmChecked.Append(false);
    }
    logf("[fc] Filter - bookmark mirror: %d items\n", len(d->bmItems));
}

// Initialize star level filter checkboxes from the tab's starFilterMask
static void FilterInitStarsChecked(FilterOptionsDialog* d) {
    uint8_t mask = d->tab->flashcard.starFilterMask;
    for (int i = 0; i < 4; i++) {
        d->starsChecked[i] = (mask & (1 << i)) != 0;
    }
}

// Card count of one session-doc tab: cheap and exact when the tab's cards are
// already lazy-loaded; otherwise a count-only annotation scan of the engine
// (no card objects materialised, no tab state written) so a tab that was never
// studied still shows its real count. 0 for a non-PDF / null engine.
static int FilterSessionDocCardCount(WindowTab* tab) {
    if (tab->flashcard.cardsLoaded) {
        return len(tab->flashcard.cards);
    }
    EngineMupdf* engine = tab->AsFixed() ? AsEngineMupdf(tab->AsFixed()->GetEngine()) : nullptr;
    return FlashcardCountInDocument(engine);
}

// Recompute d->sessionDocCardCounts for every session-doc row (same tab order
// and skip rule as FilterBuildSessionDocItems) and repaint the list, so the
// "(Cards:NN)" labels are never stale after the Session study switch flips.
static void FilterRefreshSessionDocCounts(FilterOptionsDialog* d) {
    int row = 0;
    for (WindowTab* tab : d->win->Tabs()) {
        if (!tab || !tab->AsFixed() || !tab->filePath) {
            continue;
        }
        if (row < len(d->sessionDocCardCounts)) {
            d->sessionDocCardCounts[row] = FilterSessionDocCardCount(tab);
        }
        row++;
    }
    InvalidateRect(d->hwndListSession, nullptr, FALSE);
}

// Persist the window-level session scope (Session-study switch + document
// selection) into the flashcardSettings prefs so they survive an app restart
// (loaded back into win->flashcard in the MainWindow ctor). Paths are joined
// with '\x1F' (unit separator): ';' can legally appear in Windows file names,
// '\x1F' cannot.
static void FilterPersistSelectionPrefs(MainWindow* win) {
    gGlobalPrefs->flashcardSettings.crossDocSession = win->flashcard.crossDocSession;
    str::Builder sb;
    for (int i = 0; i < len(win->flashcard.sessionDocSelection); i++) {
        if (i > 0) {
            sb.AppendChar('\x1F');
        }
        sb.Append(win->flashcard.sessionDocSelection[i]);
    }
    str::ReplaceWithCopy(&gGlobalPrefs->sessionDocSelection, sb.TakeStr());
}

// Build the session document selector: all loaded PDF tabs of this window
// (same set as the "all PDF tabs of this window" scope). The checkboxes are
// RESTORED from win->flashcard.sessionDocSelection so reopening the dialog
// keeps the user's previous choices (they used to reset to all-checked):
//  - switch ON: all checked (the switch ignores the selection) and all paths
//    are written to the selection so the state is never stale;
//  - switch OFF + empty selection (never touched): all checked + write all;
//  - switch OFF + non-empty selection: a row is checked iff its path is in the
//    selection (documents opened later stay UNCHECKED - never chosen); the
//    selection is NOT rewritten (it already matches the checkboxes);
//  - restored checked-count == 0 (all selected docs were closed): fall back
//    to all checked + rebuild, keeping the ">=1 checked" invariant.
// The card count is the REAL number of flashcards in the document (a cross-page
// card counts as ONE card, not one per page): loaded tabs report their card
// objects, never-loaded tabs are count-scanned from their annotations.
static void FilterBuildSessionDocItems(FilterOptionsDialog* d) {
    d->sessionDocPaths.Reset();
    d->sessionDocNames.Reset();
    d->sessionDocCardCounts.Reset();
    d->sessionDocChecked.Reset();
    auto tabs = d->win->Tabs();
    for (WindowTab* tab : tabs) {
        if (!tab || !tab->AsFixed() || !tab->filePath) {
            continue;
        }
        d->sessionDocPaths.Append(tab->filePath);
        d->sessionDocNames.Append(path::GetBaseNameTemp(tab->filePath));
        d->sessionDocCardCounts.Append(FilterSessionDocCardCount(tab));
        d->sessionDocChecked.Append(true); // default; restored from the selection below when meaningful
    }
    auto& sel = d->win->flashcard.sessionDocSelection;
    bool writeAll = true; // switch ON, or empty/stale selection: all checked + write all paths
    if (!d->win->flashcard.crossDocSession && len(sel) > 0) {
        int checked = 0;
        for (int i = 0; i < len(d->sessionDocPaths); i++) {
            bool inSel = false;
            for (int k = 0; k < len(sel); k++) {
                if (str::Eq(d->sessionDocPaths[i], sel[k])) {
                    inSel = true;
                    break;
                }
            }
            d->sessionDocChecked[i] = inSel;
            if (inSel) {
                checked++;
            }
        }
        if (checked > 0) {
            // the selection already matches the checkboxes: do NOT rewrite it
            writeAll = false;
            logf("[fc] Filter - session docs: %d items, %d restored from selection\n", len(d->sessionDocPaths),
                 checked);
        } else {
            logf("[fc] Filter - session docs: %d items, selection matches no open doc -> all checked\n",
                 len(d->sessionDocPaths));
        }
    }
    if (writeAll) {
        d->win->flashcard.sessionDocSelection.Reset();
        for (int i = 0; i < len(d->sessionDocChecked); i++) {
            if (d->sessionDocChecked[i]) {
                d->win->flashcard.sessionDocSelection.Append(d->sessionDocPaths[i]);
            }
        }
        FilterPersistSelectionPrefs(d->win);
    }
    logf("[fc] Filter - session docs: %d items (all checked=%d)\n", len(d->sessionDocPaths), writeAll ? 1 : 0);
}

static void FilterSetEditText(HWND hwndEdit, Str text) {
    SetWindowTextW(hwndEdit, CWStrTemp(ToWStrTemp(text)));
}

// Save the edit's expression as the tab's filter and rebuild the session
// queue (when a session is active). Called by Enter / checkbox / Clear.
static void FilterApplyText(FilterOptionsDialog* d) {
    Str text = FcGetEditText(d->hwndEdit);
    str::ReplaceWithCopy(&d->tab->flashcard.filterExpr, text);
    logf("[fc] Filter - applied expr '%s' (enabled=%d) on '%s'\n", d->tab->flashcard.filterExpr,
         d->tab->flashcard.filterEnabled ? 1 : 0, FlashcardTabLogName(d->tab));
    FlashcardApplyStudyOrder(d->win);
    FlashcardToolbarUpdateState(d->win);
}

// Toggle the Filters ON/OFF switch: disables the filter without discarding
// the expression (compare study with/without the page restriction)
static void FilterToggleEnabled(FilterOptionsDialog* d) {
    d->tab->flashcard.filterEnabled = !d->tab->flashcard.filterEnabled;
    logf("[fc] Filter - toggle -> %s (expr kept: '%s')\n", d->tab->flashcard.filterEnabled ? StrL("ON") : StrL("OFF"),
         d->tab->flashcard.filterExpr);
    FlashcardApplyStudyOrder(d->win);
    FlashcardToolbarUpdateState(d->win);
    InvalidateRect(d->hwnd, nullptr, TRUE);
}

// Toggle the Session study switch (was "study all open PDFs" scope):
// ON = study ALL documents of this window's session (selection ignored, but all
// paths are written to sessionDocSelection so state is never stale);
// OFF = study ONLY the checked documents in the session document selector.
static void FilterToggleCrossDoc(FilterOptionsDialog* d) {
    MainWindow* win = d->win;
    win->flashcard.crossDocSession = !win->flashcard.crossDocSession;
    logf("[fc] Filter - Session study switch -> %s\n",
         win->flashcard.crossDocSession ? StrL("ON (all session docs)") : StrL("OFF (checked docs only)"));
    // When ON, write all paths so the selection is never stale; when OFF, the
    // currently-checked docs (toggled via FilterToggleSessionDoc) stay in effect.
    if (win->flashcard.crossDocSession) {
        win->flashcard.sessionDocSelection.Reset();
        for (Str& path : d->sessionDocPaths) {
            win->flashcard.sessionDocSelection.Append(path);
        }
    }
    FilterPersistSelectionPrefs(win); // keep the prefs in sync for the next restart
    FlashcardApplyStudyOrder(win);    // rebuild queue per new scope when studying
    FilterRefreshSessionDocCounts(d); // recount rows (tabs may have changed) + repaint list
    FlashcardToolbarUpdateCount(win); // count label is scope-aware
    InvalidateRect(d->hwnd, nullptr, TRUE);
}

// Toggle one session-document checkbox: add/remove that document from the
// study selection, write it to win->flashcard.sessionDocSelection, and apply
// immediately (checkbox = one-click filter, like the bookmark mirror).
// The last checked document cannot be unchecked: an empty selection would
// silently fall back to "current document" scope (BuildFilteredStudyOrder
// honours sessionDocSelection only when it is non-empty).
static void RebuildSessionDocSelection(FilterOptionsDialog* d);
static void FilterToggleSessionDoc(FilterOptionsDialog* d, int idx) {
    if (idx < 0 || idx >= len(d->sessionDocChecked)) {
        return;
    }
    int checked = 0;
    for (int i = 0; i < len(d->sessionDocChecked); i++) {
        if (d->sessionDocChecked[i]) {
            checked++;
        }
    }
    if (d->sessionDocChecked[idx]) {
        // turning OFF: refuse if this is the only checked doc (invariant: >=1 checked)
        if (checked <= 1) {
            logf("[fc] Filter - session doc %d ('%s'): refusing to uncheck the last checked doc\n", idx,
                 d->sessionDocNames[idx]);
            return;
        }
        d->sessionDocChecked[idx] = false;
        RebuildSessionDocSelection(d);
        logf("[fc] Filter - session doc %d ('%s') -> OFF (selected=%d)\n", idx, d->sessionDocNames[idx],
             len(d->win->flashcard.sessionDocSelection));
    } else {
        // turning ON: always allowed (even if it becomes the sole checked doc)
        d->sessionDocChecked[idx] = true;
        RebuildSessionDocSelection(d);
        logf("[fc] Filter - session doc %d ('%s') -> ON (selected=%d)\n", idx, d->sessionDocNames[idx],
             len(d->win->flashcard.sessionDocSelection));
    }
    FlashcardApplyStudyOrder(d->win);
    FlashcardToolbarUpdateState(d->win);
    InvalidateRect(d->hwndListSession, nullptr, FALSE); // redraw the checkbox state
}

// Rebuild win->flashcard.sessionDocSelection from the checked session docs.
// Called whenever the selection changes (checkbox toggle or switch -> ON).
static void RebuildSessionDocSelection(FilterOptionsDialog* d) {
    d->win->flashcard.sessionDocSelection.Reset();
    for (int i = 0; i < len(d->sessionDocChecked); i++) {
        if (d->sessionDocChecked[i]) {
            d->win->flashcard.sessionDocSelection.Append(d->sessionDocPaths[i]);
        }
    }
    FilterPersistSelectionPrefs(d->win); // persist for the next restart
}

// Clear (2s hold confirmed): empty expression, re-enable, uncheck all bookmarks.
// The session document selection is left untouched (it is orthogonal to the
// page filter; the "at least one doc checked" invariant is kept by
// FilterToggleSessionDoc).
static void FilterClearAll(FilterOptionsDialog* d) {
    str::ReplaceWithCopy(&d->tab->flashcard.filterExpr, Str());
    d->tab->flashcard.filterEnabled = true;
    FilterSetEditText(d->hwndEdit, Str());
    for (int i = 0; i < len(d->bmChecked); i++) {
        d->bmChecked[i] = false;
    }
    InvalidateRect(d->hwndList, nullptr, FALSE);
    logf("[fc] Filter - CLEARED (hold 2s confirmed), re-enabled\n");
    FlashcardApplyStudyOrder(d->win);
    FlashcardToolbarUpdateState(d->win);
    InvalidateRect(d->hwnd, nullptr, TRUE);
}

// A bookmark checkbox was clicked: inject/remove its page-range token into
// the edit's expression, then apply instantly (checkbox = one-click filter)
static void FilterToggleBookmark(FilterOptionsDialog* d, int idx) {
    if (idx < 0 || idx >= len(d->bmItems)) {
        return;
    }
    FilterBookmarkItem& item = d->bmItems[idx];
    d->bmChecked[idx] = !d->bmChecked[idx];
    Str text = FcGetEditText(d->hwndEdit);
    Str token = fmt("%d-%d;", item.pageFrom, item.pageTo);
    Str newText;
    if (d->bmChecked[idx]) {
        if (str::IndexOf(text, token) < 0) {
            newText = fmt("%s%s", text, token);
        } else {
            newText = text;
        }
    } else {
        int pos = str::IndexOf(text, token);
        if (pos >= 0 && pos + len(token) <= len(text)) {
            newText = fmt("%s%s", Str(text.s, pos), Str(text.s + pos + len(token), len(text) - pos - len(token)));
        } else {
            newText = text;
        }
    }
    FilterSetEditText(d->hwndEdit, newText);
    logf("[fc] Filter - bookmark '%s' range %d-%d -> %s\n", item.tocItem ? item.tocItem->title : StrL("?"),
         item.pageFrom, item.pageTo, d->bmChecked[idx] ? StrL("checked (added)") : StrL("unchecked (removed)"));
    FilterApplyText(d);
    InvalidateRect(d->hwndList, nullptr, FALSE); // redraw the checkbox state
}

static void FilterOptionsLayout(FilterOptionsDialog* d) {
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    int w = rc.right;
    int h = rc.bottom;
    int pad = DpiScale(d->hwnd, 14);
    int capDy = DpiScale(d->hwnd, 22);
    int editH = DpiScale(d->hwnd, 26);
    int btnH = DpiScale(d->hwnd, 44);
    int gap = DpiScale(d->hwnd, 10);

    int y = pad;
    d->rcCrossDoc = {pad, y, w - pad, y + DpiScale(d->hwnd, 28)};
    y = d->rcCrossDoc.bottom + DpiScale(d->hwnd, 8);
    // session document selector: caption + owner-drawn checkbox list
    d->rcSessionCaption = {pad, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 4);
    int listSessionH = DpiScale(d->hwnd, 6 * 24); // 6 doc rows
    if (d->hwndListSession) {
        MoveWindow(d->hwndListSession, pad, y, w - 2 * pad, listSessionH, TRUE);
    }
    y += listSessionH + DpiScale(d->hwnd, 10);
    // Star level selector: caption + owner-drawn checkbox list
    d->rcStarsCaption = {pad, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 4);
    int listStarsH = DpiScale(d->hwnd, 4 * 24); // 4 star level rows
    if (d->hwndListStars) {
        MoveWindow(d->hwndListStars, pad, y, w - 2 * pad, listStarsH, TRUE);
    }
    y += listStarsH + DpiScale(d->hwnd, 10);
    d->rcEditCaption = {pad, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 4);
    if (d->hwndEdit) {
        MoveWindow(d->hwndEdit, pad, y, w - 2 * pad, editH, TRUE);
    }
    y += editH + DpiScale(d->hwnd, 10);
    d->rcListCaption = {pad, y, w - pad, y + capDy};
    y += capDy + DpiScale(d->hwnd, 4);
    int yBtn = h - pad - btnH;
    if (d->hwndList) {
        MoveWindow(d->hwndList, pad, y, w - 2 * pad, yBtn - gap - y, TRUE);
    }
    // bottom button row: Filters ON/OFF | Clear Filters (hold 2s) | Apply (right-aligned: applies + closes)
    int toggleW = DpiScale(d->hwnd, 130);
    int clearW = DpiScale(d->hwnd, 170);
    int x = pad;
    d->rcToggle = {x, yBtn, x + toggleW, yBtn + btnH};
    x += toggleW + gap;
    d->rcClear = {x, yBtn, x + clearW, yBtn + btnH};
    int applyW = DpiScale(d->hwnd, 110);
    d->rcApply = {w - pad - applyW, yBtn, w - pad, yBtn + btnH};
}

static void FilterDrawCheckbox(HWND hwnd, HDC hdc, int x, int y, bool checked) {
    DsAccents ac = DsAccentsGet();
    int side = DpiScale(hwnd, 14);
    RECT box = {x, y, x + side, y + side};
    // theme-aware: unchecked box in window bg, checked in the blue accent
    FlashcardFillBg(hdc, box, checked ? ac.accentBlue : ThemeWindowBackgroundColor());
    HPEN pen = CreatePen(PS_SOLID, checked ? 2 : 1, checked ? ac.accentBlue : ThemeEdgeColor());
    HPEN oldPen = (HPEN)SelectObject(hdc, pen);
    HBRUSH oldBrush = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, box.left, box.top, box.right, box.bottom);
    if (checked) {
        // crude check mark: two lines inside the box (white = readable on
        // both the accent fill and in dark themes)
        SelectObject(hdc, GetStockObject(WHITE_PEN));
        MoveToEx(hdc, box.left + side / 4, box.top + side / 2, nullptr);
        LineTo(hdc, box.left + side * 2 / 5, box.bottom - side / 4);
        LineTo(hdc, box.right - side / 4, box.top + side / 4);
    }
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    DeleteObject(pen);
}

static void FilterOptionsPaint(FilterOptionsDialog* d) {
    DsAccents ac = DsAccentsGet();
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(d->hwnd, &ps);
    RECT rc;
    GetClientRect(d->hwnd, &rc);
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);
    SetBkMode(hdc, TRANSPARENT);

    // Session study switch row
    FilterDrawCheckbox(d->hwnd, hdc, d->rcCrossDoc.left + DpiScale(d->hwnd, 2), d->rcCrossDoc.top + 2,
                       d->win->flashcard.crossDocSession);
    SetTextColor(hdc, ThemeWindowTextColor());
    RECT rcCrossText = d->rcCrossDoc;
    rcCrossText.left += DpiScale(d->hwnd, 24);
    DrawTextW(hdc, L"Session study", -1, &rcCrossText, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // session document selector caption + list (all docs checked by default;
    // uncheck to exclude from study when Session study is OFF)
    SetTextColor(hdc, ThemeWindowDarkerTextColor());
    DrawTextW(hdc, L"Documents in session — uncheck to exclude from study (ignored when Session study is ON)", -1,
              &d->rcSessionCaption, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(hdc, L"Page filter (e.g. 1-15;20-25;-22-23;)", -1, &d->rcEditCaption,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(hdc, L"Chapters (bookmarks) — checking injects the range into the filter", -1, &d->rcListCaption,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    // Star level selector caption
    SetTextColor(hdc, ThemeWindowDarkerTextColor());
    DrawTextW(hdc, L"Stars — uncheck to exclude cards of that level from study", -1,
              &d->rcStarsCaption, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // bottom buttons
    bool filterOn = d->tab->flashcard.filterEnabled;
    TempStr toggleLabel = filterOn ? StrL("Filters: ON") : StrL("Filters: OFF");
    FlashcardDrawButton(hdc, d->rcToggle, (WCHAR*)CWStrTemp(ToWStrTemp(Str(toggleLabel))), false);
    FlashcardDrawHoldButton(d->hwnd, hdc, d->rcClear, L"Clear Filters", d->holdingClear == 1,
                            d->holdingClear == 1 ? d->progress : 1.0, ac.accentRed);
    // Apply: same owner-drawn FlashcardDrawButton as the other bottom buttons,
    // so it inherits the theme tokens (correct in dark AND light themes)
    FlashcardDrawButton(hdc, d->rcApply, L"Apply", false);

    SelectObject(hdc, oldFont);
    EndPaint(d->hwnd, &ps);
}

// Owner-draw one bookmark row: checkbox (indented by tree depth) + title +
// its page range
static void FilterDrawListItem(FilterOptionsDialog* d, const DRAWITEMSTRUCT* dis) {
    int idx = (int)dis->itemID;
    if (idx < 0 || idx >= len(d->bmItems)) {
        return;
    }
    const FilterBookmarkItem& item = d->bmItems[idx];
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);
    int indent = DpiScale(d->hwnd, 16) * item.depth;
    int boxSide = DpiScale(d->hwnd, 14);
    FilterDrawCheckbox(d->hwnd, hdc, rc.left + DpiScale(d->hwnd, 6) + indent,
                       rc.top + (rc.bottom - rc.top - boxSide) / 2, d->bmChecked[idx]);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowTextColor());
    TempStr label = fmt("%s  (%d-%d)", item.tocItem ? item.tocItem->title : StrL("?"), item.pageFrom, item.pageTo);
    RECT rcText = rc;
    rcText.left += DpiScale(d->hwnd, 6) + indent + boxSide + DpiScale(d->hwnd, 8);
    rcText.right -= DpiScale(d->hwnd, 8);
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(Str(label))), -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, oldFont);
}

// Owner-draw one session-document row: checkbox + document base name (left-
// aligned) + card count "(Cards:NN)" (right-aligned within the row).
static void FilterDrawSessionDocItem(FilterOptionsDialog* d, const DRAWITEMSTRUCT* dis) {
    int idx = (int)dis->itemID;
    if (idx < 0 || idx >= len(d->sessionDocPaths)) {
        return;
    }
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);
    int boxSide = DpiScale(d->hwnd, 14);
    FilterDrawCheckbox(d->hwnd, hdc, rc.left + DpiScale(d->hwnd, 6), rc.top + (rc.bottom - rc.top - boxSide) / 2,
                       d->sessionDocChecked[idx]);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowTextColor());
    // left-aligned base file name
    RECT rcName = rc;
    rcName.left += DpiScale(d->hwnd, 6) + boxSide + DpiScale(d->hwnd, 8);
    rcName.right -= DpiScale(d->hwnd, 8);
    TempStr name = d->sessionDocNames[idx];
    // right-aligned card count "(Cards:NN)"
    TempStr countLabel = fmt("(Cards:%d)", d->sessionDocCardCounts[idx]);
    RECT rcCount = rc;
    rcCount.right -= DpiScale(d->hwnd, 8);
    // measure count width so the name does not overlap it
    RECT rcCountMeasure = rcCount;
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(countLabel)), -1, &rcCountMeasure,
              DT_CALCRECT | DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    int countW = rcCountMeasure.right - rcCountMeasure.left;
    rcName.right -= countW + DpiScale(d->hwnd, 8);
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(name)), -1, &rcName,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    DrawTextW(hdc, CWStrTemp(ToWStrTemp(countLabel)), -1, &rcCount,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, oldFont);
}

// Owner-draw one star level row: checkbox + level label (0=dash, 1=★, 2=★★, 3=★★★)
static void FilterDrawStarsItem(FilterOptionsDialog* d, const DRAWITEMSTRUCT* dis) {
    int idx = (int)dis->itemID;
    if (idx < 0 || idx >= 4) {
        return;
    }
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;
    FlashcardFillBg(hdc, rc, ThemeWindowBackgroundColor());
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HFONT oldFont = (HFONT)SelectObject(hdc, font);
    int boxSide = DpiScale(d->hwnd, 14);
    FilterDrawCheckbox(d->hwnd, hdc, rc.left + DpiScale(d->hwnd, 6), rc.top + (rc.bottom - rc.top - boxSide) / 2,
                       d->starsChecked[idx]);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThemeWindowTextColor());
    // level label
    WCHAR label[32];
    if (idx == 0) {
        wcscpy_s(label, L"0  (dash / lowest)");
    } else {
        // build star string
        WCHAR stars[4] = {0};
        for (int i = 0; i < idx; i++) {
            stars[i] = 0x2605; // ★
        }
        swprintf_s(label, L"%d  %s", idx, stars);
    }
    RECT rcText = rc;
    rcText.left += DpiScale(d->hwnd, 6) + boxSide + DpiScale(d->hwnd, 8);
    rcText.right -= DpiScale(d->hwnd, 8);
    DrawTextW(hdc, label, -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, oldFont);
}

// Enter in the edit applies; Esc closes the dialog
static LRESULT CALLBACK FilterEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        if (gFilterOptionsDialog) {
            FilterApplyText(gFilterOptionsDialog);
        }
        return 0;
    }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        SendMessageW(GetParent(hwnd), WM_CLOSE, 0, 0);
        return 0;
    }
    return CallWindowProc(gFilterEditOrigProc, hwnd, msg, wp, lp);
}

// Apply everything (expression + document selection + study order) and close
// the dialog — the Apply button. Close path is the same as X / Esc (DestroyWindow).
static void FilterApplyAndClose(FilterOptionsDialog* d) {
    FilterApplyText(d);            // expr -> tab->flashcard.filterExpr, rebuild study order, toolbar state
    RebuildSessionDocSelection(d); // checkboxes -> win->flashcard.sessionDocSelection (+ persist prefs)
    FlashcardToolbarUpdateCount(d->win);
    logf("[fc] Filter - Apply: applied and closing\n");
    DestroyWindow(d->hwnd);
}

static LRESULT CALLBACK FilterOptionsWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    FilterOptionsDialog* d = gFilterOptionsDialog;
    if (msg == WM_CREATE) {
        gFilterOptionsDialog->hwnd = hwnd;
        return 0;
    }
    if (!d || d->hwnd != hwnd) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_SIZE:
            FilterOptionsLayout(d);
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        case WM_ERASEBKGND:
            return 1; // painted in WM_PAINT
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            // theme the expression EDIT / bookmark LISTBOX interiors (dark
            // mode support) — same answer the Settings window gives (s30-A)
            HDC hdc = (HDC)wp;
            SetBkColor(hdc, ThemeWindowBackgroundColor());
            SetTextColor(hdc, ThemeWindowTextColor());
            return (LRESULT)FlashcardCtlColorBrush();
        }
        case WM_PAINT:
            FilterOptionsPaint(d);
            return 0;
        case WM_MEASUREITEM: {
            MEASUREITEMSTRUCT* mis = (MEASUREITEMSTRUCT*)lp;
            if (mis->CtlID == IDC_FC_FILTER_LIST || mis->CtlID == IDC_FC_FILTER_SESSION_DOCS || mis->CtlID == IDC_FC_FILTER_STARS) {
                mis->itemHeight = DpiScale(hwnd, 24);
                return TRUE;
            }
            break;
        }
        case WM_DRAWITEM: {
            const DRAWITEMSTRUCT* dis = (const DRAWITEMSTRUCT*)lp;
            if (dis->CtlID == IDC_FC_FILTER_LIST) {
                FilterDrawListItem(d, dis);
                return TRUE;
            }
            if (dis->CtlID == IDC_FC_FILTER_SESSION_DOCS) {
                FilterDrawSessionDocItem(d, dis);
                return TRUE;
            }
            if (dis->CtlID == IDC_FC_FILTER_STARS) {
                FilterDrawStarsItem(d, dis);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == IDC_FC_FILTER_LIST && code == LBN_SELCHANGE) {
                int sel = (int)SendMessageW(d->hwndList, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < len(d->bmItems)) {
                    FilterToggleBookmark(d, sel);
                }
                // clear the selection so clicking the SAME row again still
                // fires LBN_SELCHANGE (toggle semantics)
                SendMessageW(d->hwndList, LB_SETCURSEL, (WPARAM)-1, 0);
                return 0;
            }
            if (id == IDC_FC_FILTER_SESSION_DOCS && code == LBN_SELCHANGE) {
                int sel = (int)SendMessageW(d->hwndListSession, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < len(d->sessionDocPaths)) {
                    FilterToggleSessionDoc(d, sel);
                }
                SendMessageW(d->hwndListSession, LB_SETCURSEL, (WPARAM)-1, 0);
                return 0;
            }
            if (id == IDC_FC_FILTER_STARS && code == LBN_SELCHANGE) {
                int sel = (int)SendMessageW(d->hwndListStars, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < 4) {
                    d->starsChecked[sel] = !d->starsChecked[sel];
                    // Update the tab's starFilterMask
                    uint8_t mask = 0;
                    for (int i = 0; i < 4; i++) {
                        if (d->starsChecked[i]) {
                            mask |= (1 << i);
                        }
                    }
                    d->tab->flashcard.starFilterMask = mask;
                    // Rebuild study order immediately
                    FilterApplyText(d);
                    InvalidateRect(d->hwndListStars, nullptr, FALSE);
                }
                SendMessageW(d->hwndListStars, LB_SETCURSEL, (WPARAM)-1, 0);
                return 0;
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
            if (PtInRect(&d->rcCrossDoc, pt)) {
                FilterToggleCrossDoc(d);
            } else if (PtInRect(&d->rcToggle, pt)) {
                FilterToggleEnabled(d);
            } else if (PtInRect(&d->rcApply, pt)) {
                FilterApplyAndClose(d); // apply + close
            } else if (PtInRect(&d->rcClear, pt)) {
                // hold-to-confirm clear (2s, red draining line)
                d->holdingClear = 1;
                d->holdStartTick = GetTickCount64();
                d->progress = 1.0;
                SetCapture(hwnd);
                SetTimer(hwnd, 1, 15, nullptr);
                logf("[fc] Filter - clear hold start (2000ms)\n");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_TIMER: {
            if (d->holdingClear == 0 || wp != 1) {
                return 0;
            }
            ULONGLONG elapsed = GetTickCount64() - d->holdStartTick;
            d->progress = 1.0 - (double)elapsed / (double)d->holdMs;
            if (elapsed >= (ULONGLONG)d->holdMs) {
                d->holdingClear = 0;
                logf("[fc] Filter - clear hold CONFIRMED\n");
                FilterClearAll(d);
            } else {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (d->holdingClear != 0) {
                d->holdingClear = 0;
                d->progress = 1.0;
                logf("[fc] Filter - clear hold released early\n");
            }
            KillTimer(hwnd, 1);
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                logf("[fc] Filter - closed (Esc)\n");
                DestroyWindow(hwnd);
            } else if (wp == VK_RETURN) {
                FilterApplyText(d);
            }
            return 0;
        case WM_CLOSE:
            logf("[fc] Filter - closed (X)\n");
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, 1);
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void FlashcardFilterOptionsDialog(MainWindow* win) {
    FlashcardRegisterDialogClass(L"TUMATRA_FLASHCARD_FILTER", FilterOptionsWndProc);

    WindowTab* tab = win->CurrentTab();
    if (!tab || !tab->AsFixed()) {
        logf("[fc] Filter - ERROR: no PDF document loaded\n");
        return;
    }
    HWND hwndParent = win->hwndFrame;
    FilterOptionsDialog dlg; // no {}: Vec's default ctor is explicit
    dlg.win = win;
    dlg.tab = tab;
    gFilterOptionsDialog = &dlg; // stack-local: safe, the modal pump below owns it

    HWND hwnd = FlashcardCreateDialogWindow(L"TUMATRA_FLASHCARD_FILTER", L"Study Filter", 560, 500, hwndParent);
    if (!hwnd) {
        gFilterOptionsDialog = nullptr;
        return;
    }
    logf("[fc] Filter - dialog opened\n");

    // child controls: expression EDIT + bookmark LISTBOX + session-doc LISTBOX
    HINSTANCE hinst = GetModuleHandle(nullptr);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    dlg.hwndEdit =
        CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", nullptr, WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0,
                        0, 0, hwnd, (HMENU)IDC_FC_FILTER_EDIT, hinst, nullptr);
    dlg.hwndList = CreateWindowExW(0, L"LISTBOX", nullptr,
                                   WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_BORDER | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
                                       LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
                                   0, 0, 0, 0, hwnd, (HMENU)IDC_FC_FILTER_LIST, hinst, nullptr);
    dlg.hwndListSession = CreateWindowExW(0, L"LISTBOX", nullptr,
                                          WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_BORDER | LBS_NOTIFY |
                                              LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
                                          0, 0, 0, 0, hwnd, (HMENU)IDC_FC_FILTER_SESSION_DOCS, hinst, nullptr);
    SendMessageW(dlg.hwndEdit, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndList, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(dlg.hwndListSession, WM_SETFONT, (WPARAM)font, TRUE);

    // Star level selector listbox (owner-drawn checkboxes for levels 0..3)
    dlg.hwndListStars = CreateWindowExW(0, L"LISTBOX", nullptr,
                                        WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT | WS_TABSTOP,
                                        0, 0, 0, 0, hwnd, (HMENU)IDC_FC_FILTER_STARS, hinst, nullptr);
    SendMessageW(dlg.hwndListStars, WM_SETFONT, (WPARAM)font, TRUE);

    FilterBuildBookmarkItems(&dlg);
    for (int i = 0; i < len(dlg.bmItems); i++) {
        SendMessageW(dlg.hwndList, LB_ADDSTRING, 0, (LPARAM)L"");
    }
    FilterBuildSessionDocItems(&dlg);
    for (int i = 0; i < len(dlg.sessionDocPaths); i++) {
        SendMessageW(dlg.hwndListSession, LB_ADDSTRING, 0, (LPARAM)L"");
    }
    // Star level selector: 4 items (0=dash, 1=1star, 2=2stars, 3=3stars)
    for (int i = 0; i < 4; i++) {
        SendMessageW(dlg.hwndListStars, LB_ADDSTRING, 0, (LPARAM)L"");
    }
    FilterInitStarsChecked(&dlg);
    // preset the expression with the tab's current filter
    FilterSetEditText(dlg.hwndEdit, tab->flashcard.filterExpr);

    // subclass the edit: Enter = apply, Esc = close
    if (nullptr == gFilterEditOrigProc) {
        gFilterEditOrigProc = (WNDPROC)GetWindowLongPtr(dlg.hwndEdit, GWLP_WNDPROC);
    }
    SetWindowLongPtr(dlg.hwndEdit, GWLP_WNDPROC, (LONG_PTR)FilterEditProc);

    FilterOptionsLayout(&dlg);
    InvalidateRect(hwnd, nullptr, TRUE);
    FlashcardRunModalDialog(hwnd, hwndParent, dlg.hwndEdit);
    gFilterOptionsDialog = nullptr;
}

// ---- test surface (G6) ----

// Dump dialog state as key=value lines appended to out:
//   scope=crossDoc|current
//   docCount=<n>
//   selectedCount=<n>
//   hasApplyButton=<0|1>  (1: the Apply button is present)
//   applyRect=<l,t,r,b>     (client rect of the Apply button, for tests)
//   switch=<0|1>          (1 = Session study ON)
//   selected=<path1;path2>
void FlashcardFilterDialogGetState(Vec<Str>& out) {
    FilterOptionsDialog* d = gFilterOptionsDialog;
    if (!d) {
        return;
    }
    out.Append(fmt("scope=%s", d->win->flashcard.crossDocSession ? StrL("crossDoc") : StrL("current")));
    out.Append(fmt("docCount=%d", len(d->sessionDocPaths)));
    for (int i = 0; i < len(d->sessionDocCardCounts); i++) {
        out.Append(fmt("cards%d=%d", i, d->sessionDocCardCounts[i]));
    }
    int selectedCount = 0;
    str::Builder sb;
    for (int i = 0; i < len(d->sessionDocChecked); i++) {
        if (d->sessionDocChecked[i]) {
            selectedCount++;
            if (len(sb) > 0) {
                sb.AppendChar(';');
            }
            sb.Append(d->sessionDocPaths[i]);
        }
    }
    out.Append(fmt("selectedCount=%d", selectedCount));
    out.Append(fmt("hasApplyButton=%d", 1));
    out.Append(fmt("applyRect=%d,%d,%d,%d", d->rcApply.left, d->rcApply.top, d->rcApply.right, d->rcApply.bottom));
    out.Append(fmt("switch=%d", d->win->flashcard.crossDocSession ? 1 : 0));
    out.Append(fmt("selected=%s", sb.TakeStr()));
    logf("[fc] Filter - dialog state dumped\n");
}

// Toggle the idx-th document checkbox in the session document selector.
// Applies immediately (rebuilds study order). Returns false if no dialog or invalid idx.
bool FlashcardFilterDialogToggleDoc(int idx) {
    FilterOptionsDialog* d = gFilterOptionsDialog;
    if (!d) {
        return false;
    }
    if (idx < 0 || idx >= len(d->sessionDocChecked)) {
        return false;
    }
    FilterToggleSessionDoc(d, idx);
    return true;
}

// Set the Session study switch (crossDocSession). Applies immediately.
// Returns false if no dialog.
bool FlashcardFilterDialogSetSessionStudy(bool on) {
    FilterOptionsDialog* d = gFilterOptionsDialog;
    if (!d) {
        return false;
    }
    if (d->win->flashcard.crossDocSession != on) {
        FilterToggleCrossDoc(d);
    }
    return true;
}