/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// Flashcard Lista panel — docked RIGHT-side sidebar (AI-chat panel pattern)
// listing the current document's flashcards in 4 columns:
//   Flashcard (masked-text snippet) | Pág | Due (countdown) | Status
// Status colors: new=blue, due=orange, learn=purple, ok=green. Clicking a
// row navigates the view to that card. Width is drag-resizable via a
// vertical splitter; the LabelWithClose title hides the panel.

#include "base/Base.h"
#include "base/Win.h"
#include "base/Dpi.h"
#include "wingui/UIModels.h"
#include "wingui/Layout.h"
#include "wingui/WinGui.h"
#include "wingui/LabelWithCloseWnd.h"
#include "Settings.h"
#include "DocController.h"
#include "EngineBase.h"
#include "DisplayModel.h"
#include "GlobalPrefs.h"
#include "AppSettings.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "SumatraPDF.h"
#include "Theme.h"
#include "ToolbarLayout.h"
#include "Translations.h"
#include "resource.h"
#include "Darkmodelib.h"
#include "Flashcard.h"
#include "FlashcardSidebar.h"

constexpr int kFcListMinDx = 260;

// width of the visual splitter (must match SumatraPDF.cpp's kSplitterDx)
constexpr int kFcSplitterDx = 4;

static WNDPROC gWndProcListaBox = nullptr;
static WNDPROC gWndProcListaHeader = nullptr;
static HBRUSH gFcListBgBrush = nullptr;
static COLORREF gFcListBgColor = 0;

// ---- column anchors (shared by the header strip and item drawing) --------

struct FcListCols {
    int xLabel = 0; // left edge of the label column
    int labelMaxW = 0;
    int xStarR = 0;  // right edge of the Stars column (n/3)
    int xPagR = 0;   // right edge of the Pág number
    int xDueR = 0;   // right edge of the Due countdown
    int xStatus = 0; // left edge of the Status word
};

static FcListCols FcListColumnAnchors(HWND hwnd, int w) {
    FcListCols c;
    int gap = DpiScale(hwnd, 8);
    int wStatus = DpiScale(hwnd, 78);
    int wDue = DpiScale(hwnd, 64);
    int wPag = DpiScale(hwnd, 52);
    int wStar = DpiScale(hwnd, 56); // ~44dpi for "0/3".."3/3" numeric column
    c.xStatus = w - gap - wStatus;
    c.xDueR = c.xStatus - gap;
    c.xPagR = c.xDueR - wDue - gap;
    c.xStarR = c.xPagR - wPag - gap;
    c.xLabel = gap;
    c.labelMaxW = c.xStarR - wStar - gap - c.xLabel;
    if (c.labelMaxW < 40) {
        c.labelMaxW = 40;
    }
    return c;
}

// ---- per-row status / countdown ------------------------------------------

// status word + color from the card's study state (computed at draw time so
// the Due countdown stays fresh without repopulating)
// Uses DsAccentsGet() at paint time for theme-aware colors (never baked).
static COLORREF FcListStatusColor(const FcListRow& row, i64 now) {
    DsAccents ac = DsAccentsGet();
    bool isNew = row.rating == 0;
    if (isNew) {
        return ac.accentBlue;
    }
    if (row.nextReviewAt <= now) {
        return ac.accentOrange;
    }
    if (row.interval <= 1) {
        return ac.accentPurple;
    }
    return ac.accentGreen;
}

static TempStr FcListStatusTextTemp(const FcListRow& row, i64 now) {
    if (row.rating == 0) {
        return StrL("new");
    }
    if (row.nextReviewAt <= now) {
        return StrL("due");
    }
    if (row.interval <= 1) {
        return StrL("learn");
    }
    return StrL("ok");
}

// countdown until the next review: "0min" when due, then min/h/day buckets.
// New cards have no schedule — show an em dash.
static TempStr FcListDueTextTemp(const FcListRow& row, i64 now) {
    if (row.rating == 0) {
        return StrL("\xe2\x80\x94"); // em dash
    }
    i64 delta = row.nextReviewAt - now;
    if (delta <= 0) {
        return StrL("0min");
    }
    i64 mins = delta / 60000;
    if (mins < 60) {
        return fmt("%dmin", (int)mins);
    }
    i64 hours = delta / 3600000;
    if (hours < 48) {
        return fmt("%dh", (int)hours);
    }
    return fmt("%dd", (int)(delta / 86400000));
}

// ---- masked-text label extraction ----------------------------------------

// true if the codepoint rect overlaps any of the mask rects (inflated a bit so
// adjacent lines whose bbox clips the mask still match)
static bool FcRectHitsMask(const Rect& cpRect, const Vec<RectF>& rects) {
    float inf = 1.5f;
    for (const RectF& r : rects) {
        float rx = r.x - inf, ry = r.y - inf;
        float rdx = r.dx + 2 * inf, rdy = r.dy + 2 * inf;
        bool overlap = (float)cpRect.x < rx + rdx && (float)(cpRect.x + cpRect.dx) > rx && (float)cpRect.y < ry + rdy &&
                       (float)(cpRect.y + cpRect.dy) > ry;
        if (overlap) {
            return true;
        }
    }
    return false;
}

// build the card label by walking each page's extracted text and keeping the
// codepoints that sit under the card's mask rects. pageText is a cache owned
// by the caller (re-extracted when pageNo changes). A cross-page cloze appends
// the masked text of EVERY page it covers. Falls back to "Card N" when nothing
// matches.
static TempWStr FcListCardLabelTemp(WindowTab* tab, const Flashcard& card, int cardNo, PageText& pt, int& ptPage) {
    TempStr fallback = fmt("Card %d", cardNo);
    EngineBase* engine = tab->GetEngine();
    if (!engine) {
        return str::DupTemp(ToWStrTemp(fallback));
    }

    WCHAR buf[256];
    int n = 0;
    bool truncated = false;
    bool needsSep = false; // a space before every page after the first

    auto appendPage = [&](int pageNo, const Vec<RectF>& rects) {
        if (n >= 250) {
            truncated = true;
            return;
        }
        if (ptPage != pageNo || !pt.text || !pt.coords) {
            FreePageText(&pt);
            pt = engine->ExtractPageText(pageNo);
            ptPage = pageNo;
        }
        if (!pt.text || !pt.coords || pt.nCodepoints <= 0) {
            return;
        }
        if (needsSep && n < 250) {
            buf[n++] = ' ';
        }
        int byteIdx = 0;
        int cpIdx = 0;
        bool lastWasSpace = true;
        while (byteIdx < pt.len && cpIdx < pt.nCodepoints && n < 250) {
            int nBytes = 0;
            u32 cp = (u32)Utf8CodepointAtByte(pt.text, byteIdx, &nBytes);
            if (nBytes <= 0) {
                break;
            }
            if (FcRectHitsMask(pt.coords[cpIdx], rects)) {
                // collapse whitespace runs (multi-line masks read as one line)
                if (cp == '\n' || cp == '\r' || cp == ' ' || cp == '\t') {
                    if (!lastWasSpace) {
                        buf[n++] = ' ';
                        lastWasSpace = true;
                    }
                } else {
                    lastWasSpace = false;
                    if (cp > 0xffff && n < 248) {
                        cp -= 0x10000;
                        buf[n++] = (WCHAR)(0xd800 + (cp >> 10));
                        buf[n++] = (WCHAR)(0xdc00 + (cp & 0x3ff));
                    } else if (cp <= 0xffff) {
                        buf[n++] = (WCHAR)cp;
                    }
                }
            }
            byteIdx += nBytes;
            cpIdx++;
        }
        if (byteIdx < pt.len || cpIdx < pt.nCodepoints) {
            truncated = true; // stopped early on this page: label is cut
        }
        if (n > 0) {
            needsSep = true;
        }
    };

    appendPage(card.pageNo, card.rects);
    for (int g = 0; g < len(card.extraPages); g++) {
        appendPage(card.extraPages[g].pageNo, card.extraPages[g].rects);
    }

    while (n > 0 && buf[n - 1] == ' ') {
        n--; // trim trailing space
    }
    if (n == 0) {
        return str::DupTemp(ToWStrTemp(fallback));
    }
    buf[n] = 0;
    if (truncated) {
        // truncated because the card is huge: hint with an ellipsis
        buf[n - 1] = 0x2026; // …
    }
    return str::DupTemp(WStr(buf, n));
}

// ---- painting -------------------------------------------------------------

static void FcListEnsureBgBrush() {
    COLORREF bg = ThemeControlBackgroundColor();
    if (!gFcListBgBrush || gFcListBgColor != bg) {
        if (gFcListBgBrush) {
            DeleteObject(gFcListBgBrush);
        }
        gFcListBgBrush = CreateSolidBrush(bg);
        gFcListBgColor = bg;
    }
}

// draw one listbox row: label (ellipsis), right-aligned page + countdown,
// color-coded status word
static void FcListDrawItem(MainWindow* win, const DRAWITEMSTRUCT* dis) {
    HWND hwnd = dis->hwndItem;
    int w = dis->rcItem.right - dis->rcItem.left;
    FcListCols cols = FcListColumnAnchors(hwnd, w);
    FcListEnsureBgBrush();

    bool selected = (dis->itemState & ODS_SELECTED) != 0;
    // TUMATRA-FORK(s64-R9l): selection palette from theme tokens (was hardcoded RGB pairs)
    COLORREF bg = selected ? ThemeHotBackgroundColor() : ThemeControlBackgroundColor();
    HBRUSH brush = CreateSolidBrush(bg);
    FillRect(dis->hDC, &dis->rcItem, brush);
    DeleteObject(brush);

    if ((int)dis->itemID >= len(win->flashcard.listaRows)) {
        return;
    }
    const FcListRow& row = win->flashcard.listaRows[(int)dis->itemID];

    i64 now = (i64)time(nullptr) * 1000;
    COLORREF txtCol = ThemeWindowTextColor();
    COLORREF statusCol = FcListStatusColor(row, now);
    if (selected) {
        // TUMATRA-FORK(s64-R9l): amber highlight from theme, readable over selection bg
        statusCol = ThemeNotificationsHighlightColor();
    }

    HFONT font = GetAppTreeFont(win->hwndFrame);
    HGDIOBJ prevFont = SelectObject(dis->hDC, font);
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, txtCol);

    RECT rcLabel{dis->rcItem.left + cols.xLabel, dis->rcItem.top, dis->rcItem.left + cols.xLabel + cols.labelMaxW,
                 dis->rcItem.bottom};
    WCHAR buf[256];
    LRESULT n = SendMessageW(hwnd, LB_GETTEXT, dis->itemID, (LPARAM)buf);
    if (n > 0) {
        RECT rc = rcLabel;
        DrawTextW(dis->hDC, buf, (int)n, &rc, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }

    TempStr starTxt = fmt("%d/3", row.stars);
    RECT rcStar{dis->rcItem.left + cols.xStarR - 50, dis->rcItem.top, dis->rcItem.left + cols.xStarR, dis->rcItem.bottom};
    WStr starW = ToWStrTemp(starTxt);
    DrawTextW(dis->hDC, starW.s, len(starW), &rcStar, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

    TempStr pagTxt = (row.pageNoEnd > row.pageNo) ? fmt("%d-%d", row.pageNo, row.pageNoEnd) : fmt("%d", row.pageNo);
    RECT rcPag{dis->rcItem.left + cols.xPagR - 60, dis->rcItem.top, dis->rcItem.left + cols.xPagR, dis->rcItem.bottom};
    WStr pagW = ToWStrTemp(pagTxt);
    DrawTextW(dis->hDC, pagW.s, len(pagW), &rcPag, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

    TempStr dueTxt = FcListDueTextTemp(row, now);
    RECT rcDue{dis->rcItem.left + cols.xDueR - 60, dis->rcItem.top, dis->rcItem.left + cols.xDueR, dis->rcItem.bottom};
    WStr dueW = ToWStrTemp(dueTxt);
    DrawTextW(dis->hDC, dueW.s, len(dueW), &rcDue, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

    TempStr statusTxt = FcListStatusTextTemp(row, now);
    SetTextColor(dis->hDC, statusCol);
    RECT rcStatus{dis->rcItem.left + cols.xStatus, dis->rcItem.top, dis->rcItem.left + cols.xStatus + 80,
                  dis->rcItem.bottom};
    WStr statusW = ToWStrTemp(statusTxt);
    DrawTextW(dis->hDC, statusW.s, len(statusW), &rcStatus, DT_SINGLELINE | DT_VCENTER);

    SelectObject(dis->hDC, prevFont);
}

// the column-title strip above the list
static LRESULT CALLBACK WndProcListaHeader(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FcListEnsureBgBrush();
            FillRect(hdc, &rc, gFcListBgBrush);
            int w = rc.right - rc.left;
            FcListCols cols = FcListColumnAnchors(hwnd, w);

            MainWindow* win = FindMainWindowByHwnd(GetParent(hwnd));
            HFONT font = win ? GetAppTreeFont(win->hwndFrame) : nullptr;
            HGDIOBJ prevFont = font ? SelectObject(hdc, font) : nullptr;
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, ThemeWindowTextColor());

            auto drawCol = [&](const WCHAR* s, int xRightOrLeft, bool rightAlign) {
                RECT rcCol{rc.left, rc.top, rc.right, rc.bottom};
                UINT fmt = DT_SINGLELINE | DT_VCENTER;
                if (rightAlign) {
                    rcCol.left = xRightOrLeft - 70;
                    rcCol.right = xRightOrLeft;
                    fmt |= DT_RIGHT;
                } else {
                    rcCol.left = xRightOrLeft;
                    rcCol.right = xRightOrLeft + 300;
                    fmt |= DT_LEFT;
                }
                DrawTextW(hdc, s, -1, &rcCol, fmt);
            };
            drawCol(L"Flashcard", cols.xLabel, false);
            drawCol(L"⭐", cols.xStarR, true);   // Stars column header (star glyph)
            drawCol(L"Page", cols.xPagR, true);
            drawCol(L"Due", cols.xDueR, true);
            drawCol(L"Status", cols.xStatus, false);

            if (prevFont) {
                SelectObject(hdc, prevFont);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            break;
    }
    return CallWindowProc(gWndProcListaHeader, hwnd, msg, wp, lp);
}

// Clear the Lista-selected active card state
static void FlashcardActiveListClear(MainWindow* win) {
    win->flashcard.activeListCardIdx = -1;
    win->flashcard.activeListCardTab = nullptr;
}

// ---- container (box) subclass ---------------------------------------------

// manual layout: title strip, column-header strip, list fills the rest (the
// AI-chat panel positions its webview the same way, via lastBounds)
static void LayoutListaContainer(MainWindow* win) {
    if (!win || !win->flashcard.hwndListaBox) {
        return;
    }
    Rect rc = HwndClientRect(win->flashcard.hwndListaBox);
    if (rc.IsEmpty()) {
        return;
    }
    int labelH = DpiScale(win->flashcard.hwndListaBox, 24);
    if (win->flashcard.listaLabel && win->flashcard.listaLabel->hwnd) {
        Size ideal = win->flashcard.listaLabel->GetIdealSize();
        if (ideal.dy > labelH) {
            labelH = ideal.dy;
        }
        MoveWindow(win->flashcard.listaLabel->hwnd, rc.x, rc.y, rc.dx, labelH, TRUE);
    }
    int headerH = DpiScale(win->flashcard.hwndListaBox, 20);
    MoveWindow(win->flashcard.hwndListaHeader, rc.x, rc.y + labelH, rc.dx, headerH, TRUE);
    int listY = rc.y + labelH + headerH;
    MoveWindow(win->flashcard.hwndListaView, rc.x, listY, rc.dx, rc.dy - labelH - headerH, TRUE);
}

static LRESULT CALLBACK WndProcListaBox(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* win = FindMainWindowByHwnd(hwnd);
    if (!win) {
        return CallWindowProc(gWndProcListaBox, hwnd, msg, wp, lp);
    }

    switch (msg) {
        case WM_SIZE:
            LayoutListaContainer(win);
            break;

        case WM_MEASUREITEM: {
            // per-row height from the tree font (the listbox is owner-drawn)
            auto* mis = (MEASUREITEMSTRUCT*)lp;
            if (mis->CtlID != IDC_FLASHCARD_LIST) {
                break;
            }
            HWND hwndList = win->flashcard.hwndListaView;
            HDC hdc = GetDC(hwndList);
            HFONT font = GetAppTreeFont(win->hwndFrame);
            HGDIOBJ prev = SelectObject(hdc, font);
            TEXTMETRICW tm{};
            GetTextMetricsW(hdc, &tm);
            SelectObject(hdc, prev);
            ReleaseDC(hwndList, hdc);
            mis->itemHeight = tm.tmHeight + DpiScale(hwnd, 6);
            return TRUE;
        }

        case WM_DRAWITEM: {
            auto* dis = (DRAWITEMSTRUCT*)lp;
            if (dis->CtlID != IDC_FLASHCARD_LIST) {
                break;
            }
            FcListDrawItem(win, dis);
            return TRUE;
        }

        case WM_CTLCOLORLISTBOX:
            FcListEnsureBgBrush();
            SetBkColor((HDC)wp, ThemeControlBackgroundColor());
            SetTextColor((HDC)wp, ThemeWindowTextColor());
            return (LRESULT)gFcListBgBrush;

        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == IDC_FLASHCARD_LABEL_WITH_CLOSE) {
                // close button on the title strip hides the panel
                FlashcardSidebarToggle(win);
                return 0;
            }
            if (id == IDC_FLASHCARD_LIST && HIWORD(wp) == LBN_SELCHANGE) {
                LRESULT sel = SendMessageW(win->flashcard.hwndListaView, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && sel < len(win->flashcard.listaRows)) {
                    const FcListRow& row = win->flashcard.listaRows[(int)sel];
                    if (row.tab) {
                        win->flashcard.activeListCardTab = row.tab;
                        win->flashcard.activeListCardIdx = row.cardIdx;
                        FlashcardQueueEntry e{row.tab, row.cardIdx};
                        logf("[fc] Lista - click: navigating to card %d of '%s' (tab switch=%s)\n",
                             row.cardIdx, FlashcardTabLogName(row.tab),
                             win->CurrentTab() != row.tab ? StrL("yes") : StrL("no"));
                        FlashcardNavigateToEntry(win, e, true);
                        MainWindowRerender(win);
                        FlashcardToolbarUpdateState(win);
                    }
                }
                return 0;
            }
            break;
        }
        default:
            break;
    }
    return CallWindowProc(gWndProcListaBox, hwnd, msg, wp, lp);
}

// ---- splitter -------------------------------------------------------------

static void OnFcListSplitterMove(Splitter::MoveEvent* ev) {
    Splitter* splitter = ev->w;
    MainWindow* win = FindMainWindowByHwnd(splitter->hwnd);
    if (!win) {
        return;
    }
    Point pcur = HwndGetCursorPos(win->hwndFrame);
    Rect rFrame = HwndClientRect(win->hwndFrame);
    int dx = rFrame.dx - pcur.x;
    // when the AI chat panel is also open it keeps its width; the Lista
    // panel must fit in what remains
    if (win->uiState.aiChatVisible && win->hwndAiChatBox) {
        dx -= win->aiChatDx + DpiScale(win->hwndFrame, kFcSplitterDx);
    }
    int minDx = DpiScale(win->hwndFrame, kFcListMinDx);
    if (dx < minDx || dx > rFrame.dx / 2) {
        ev->resizeAllowed = false;
        return;
    }
    win->flashcard.listaDx = dx;
    if (ev->finishedDragging) {
        ScheduleUiUpdate(win, kUiRelayout | kUiNoToolbars);
    }
}

// ---- create / destroy / toggle / populate --------------------------------

void FlashcardSidebarCreate(MainWindow* win) {
    if (win->flashcard.hwndListaBox) {
        return;
    }
    logf("[fc] FlashcardSidebarCreate - creating docked Lista panel\n");

    HMODULE h = GetModuleHandleW(nullptr);
    DWORD style = WS_CHILD | WS_CLIPCHILDREN;
    win->flashcard.hwndListaBox =
        CreateWindowExW(0, WC_STATIC, L"", style, 0, 0, 0, 0, win->hwndFrame, nullptr, h, nullptr);
    if (!win->flashcard.hwndListaBox) {
        return;
    }
    HWND box = win->flashcard.hwndListaBox;

    // splitter between the panel and the canvas (resize applied on release)
    {
        Splitter::CreateArgs args;
        args.parent = win->hwndFrame;
        args.type = SplitterType::Vert;
        args.isLive = false;
        win->flashcard.listaSplitter = new Splitter();
        win->flashcard.listaSplitter->onMove = MkFunc1Void(OnFcListSplitterMove);
        win->flashcard.listaSplitter->Create(args);
    }

    // title strip with close button
    auto* label = new LabelWithCloseWnd();
    {
        LabelWithCloseWnd::CreateArgs args;
        args.parent = box;
        args.cmdId = IDC_FLASHCARD_LABEL_WITH_CLOSE;
        args.font = GetAppSidebarLabelFont(win->hwndFrame);
        args.isRtl = IsUIRtl();
        label->Create(args);
    }
    label->SetPaddingXY(2, 2);
    label->SetText(StrL("Flashcards"));
    win->flashcard.listaLabel = label;

    // column-title strip (custom painted to align with the row columns)
    win->flashcard.hwndListaHeader =
        CreateWindowExW(0, WC_STATIC, L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, box, nullptr, h, nullptr);
    if (win->flashcard.hwndListaHeader && !gWndProcListaHeader) {
        gWndProcListaHeader = (WNDPROC)GetWindowLongPtr(win->flashcard.hwndListaHeader, GWLP_WNDPROC);
    }
    if (win->flashcard.hwndListaHeader) {
        SetWindowLongPtr(win->flashcard.hwndListaHeader, GWLP_WNDPROC, (LONG_PTR)WndProcListaHeader);
    }

    // the list itself: owner-drawn fixed-height rows; the label string is
    // stored in the item, numeric per-row state in win->flashcard.listaRows
    DWORD listStyle =
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT;
    win->flashcard.hwndListaView = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTBOX, L"", listStyle, 0, 0, 0, 0, box,
                                                   (HMENU)IDC_FLASHCARD_LIST, h, nullptr);

    if (nullptr == gWndProcListaBox) {
        gWndProcListaBox = (WNDPROC)GetWindowLongPtr(box, GWLP_WNDPROC);
    }
    SetWindowLongPtr(box, GWLP_WNDPROC, (LONG_PTR)WndProcListaBox);

    // the box subclass must be in place before the list's item height is set:
    // WM_MEASUREITEM for an owner-draw-fixed listbox fires at window creation
    // (before the subclass) and never again, so apply the row height ourselves
    // with the tree font — LB_SETITEMHEIGHT re-measures internally
    HWND hwndList = win->flashcard.hwndListaView;
    if (hwndList) {
        HFONT treeFont = GetAppTreeFont(win->hwndFrame);
        SendMessageW(hwndList, WM_SETFONT, (WPARAM)treeFont, TRUE);
        HDC hdc = GetDC(hwndList);
        HGDIOBJ prev = SelectObject(hdc, treeFont);
        TEXTMETRICW tm{};
        GetTextMetricsW(hdc, &tm);
        SelectObject(hdc, prev);
        ReleaseDC(hwndList, hdc);
        int itemH = tm.tmHeight + DpiScale(box, 6);
        SendMessageW(hwndList, LB_SETITEMHEIGHT, 0, itemH);
    }

    if (UseDarkModeLib() && !IsCurrentThemeDefault()) {
        dmlib::setChildCtrlsSubclassAndTheme(box);
    }

    LayoutListaContainer(win);
    UpdateControlsColors(win);
}

void FlashcardSidebarDestroy(MainWindow* win) {
    if (!win->flashcard.hwndListaBox) {
        return;
    }
    logf("[fc] FlashcardSidebarDestroy - destroying Lista panel\n");

    win->uiState.fcListVisible = false;
    FlashcardActiveListClear(win);
    win->flashcard.listaRows.Reset();
    if (win->flashcard.listaSplitter) {
        delete win->flashcard.listaSplitter;
        win->flashcard.listaSplitter = nullptr;
    }
    if (win->flashcard.listaLabel) {
        delete win->flashcard.listaLabel;
        win->flashcard.listaLabel = nullptr;
    }
    DestroyWindow(win->flashcard.hwndListaBox);
    win->flashcard.hwndListaBox = nullptr;
    win->flashcard.hwndListaView = nullptr;
    win->flashcard.hwndListaHeader = nullptr;
}

void FlashcardSidebarToggle(MainWindow* win) {
    logf("[fc] FlashcardSidebarToggle\n");
    // the panel only exists while flashcard mode is on (the toolbar that owns
    // the Lista button is created/destroyed with it)
    if (!win->flashcard.on) {
        logf("[fc] FlashcardSidebarToggle - flashcard mode off, ignoring\n");
        return;
    }
    if (!win->flashcard.hwndListaBox) {
        FlashcardSidebarCreate(win);
        if (!win->flashcard.hwndListaBox) {
            return;
        }
        win->uiState.fcListVisible = true;
        FlashcardSidebarPopulate(win);
    } else {
        win->uiState.fcListVisible = !win->uiState.fcListVisible;
        if (win->uiState.fcListVisible) {
            FlashcardSidebarPopulate(win);
        } else {
            FlashcardActiveListClear(win);
        }
    }
    // apply the geometry change (canvas grows/shrinks)
    ScheduleUiUpdate(win, kUiRelayout);
    FlashcardToolbarUpdateState(win);
}

// Ensure the Lista panel is open (never hides it): used by the ctrl+click
// routing on flashcard highlights. Requires flashcard mode on (turn it on at
// the call site first).
void FlashcardSidebarShow(MainWindow* win) {
    if (!win->flashcard.on) {
        return;
    }
    if (!win->flashcard.hwndListaBox) {
        FlashcardSidebarCreate(win);
        if (!win->flashcard.hwndListaBox) {
            return;
        }
        win->uiState.fcListVisible = true;
        FlashcardSidebarPopulate(win);
    } else if (!win->uiState.fcListVisible) {
        win->uiState.fcListVisible = true;
        FlashcardSidebarPopulate(win);
    } else {
        return; // already visible
    }
    // apply the geometry change (canvas grows/shrinks)
    ScheduleUiUpdate(win, kUiRelayout);
    FlashcardToolbarUpdateState(win);
}

void FlashcardSidebarPopulate(MainWindow* win) {
    if (!win->flashcard.hwndListaBox || !win->flashcard.hwndListaView || !win->uiState.fcListVisible) {
        return;
    }
    HWND hwndList = win->flashcard.hwndListaView;
    SendMessageW(hwndList, LB_RESETCONTENT, 0, 0);
    win->flashcard.listaRows.Reset();

    int nNew = 0, nDue = 0, nLearn = 0, nOk = 0;
    int totalCards = 0;

    if (win->flashcard.crossDocSession) {
        // Session study ON: show cards from the global studyOrder (all selected documents)
        // Cards are already lazy-loaded by BuildFilteredStudyOrder
        logf("[fc] FlashcardSidebarPopulate - session study ON, %d entries in studyOrder\n", len(win->flashcard.studyOrder));
        for (int oi = 0; oi < len(win->flashcard.studyOrder); oi++) {
            const FlashcardQueueEntry& e = win->flashcard.studyOrder[oi];
            if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
                continue; // stale entry (tab closed or card removed)
            }
            // RESET page-text cache per tab so labels don't leak between documents
            PageText pt{};
            int ptPage = -1;

            Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
            FcListRow row;
            row.cardIdx = e.cardIdx;
            row.tab = e.tab; // which document this card belongs to
            row.pageNo = card.pageNo;
            row.pageNoEnd = len(card.extraPages) > 0 ? card.extraPages[len(card.extraPages) - 1].pageNo : card.pageNo;
            row.stars = card.stars;
            // Binary search in sorted states
            int foundIdx = FlashcardStateFindIdx(e.tab->flashcard.studyDoc.states, card.key, nullptr);
            if (foundIdx >= 0) {
                const FlashcardStudyState& st = e.tab->flashcard.studyDoc.states[foundIdx].state;
                row.rating = st.rating;
                row.interval = st.interval;
                row.nextReviewAt = st.nextReviewAt;
            }
            if (row.rating == 0) {
                nNew++;
            } else if (row.nextReviewAt <= (i64)time(nullptr) * 1000) {
                nDue++;
            } else if (row.interval <= 1) {
                nLearn++;
            } else {
                nOk++;
            }

            WStr label = FcListCardLabelTemp(e.tab, card, totalCards + 1, pt, ptPage);
            int itemIdx = (int)SendMessageW(hwndList, LB_ADDSTRING, 0, (LPARAM)label.s);
            if (itemIdx != LB_ERR) {
                SendMessageW(hwndList, LB_SETITEMDATA, (WPARAM)itemIdx, (LPARAM)totalCards);
            }
            win->flashcard.listaRows.Append(row);
            totalCards++;
            FreePageText(&pt);
        }
    } else {
        // Idle / scope study: show cards from all in-scope selected documents
        auto tabs = win->Tabs();
        for (WindowTab* tab : tabs) {
            if (!tab || !tab->AsFixed() || !FlashcardEnsureTabCards(tab)) {
                continue;
            }
            if (!FlashcardTabInSelection(win, tab)) {
                continue;
            }
            // RESET page-text cache per tab so labels don't leak between documents
            PageText pt{};
            int ptPage = -1;

            int nCards = len(tab->flashcard.cards);
            logf("[fc] FlashcardSidebarPopulate - tab '%s' adding %d cards\n", FlashcardTabLogName(tab), nCards);
            for (int i = 0; i < nCards; i++) {
                Flashcard& card = tab->flashcard.cards[i];

                FcListRow row;
                row.cardIdx = i;
                row.tab = tab; // which document this card belongs to
                row.pageNo = card.pageNo;
                row.pageNoEnd = len(card.extraPages) > 0 ? card.extraPages[len(card.extraPages) - 1].pageNo : card.pageNo;
                row.stars = card.stars;
                // Binary search in sorted states
                int foundIdx = FlashcardStateFindIdx(tab->flashcard.studyDoc.states, card.key, nullptr);
                if (foundIdx >= 0) {
                    const FlashcardStudyState& st = tab->flashcard.studyDoc.states[foundIdx].state;
                    row.rating = st.rating;
                    row.interval = st.interval;
                    row.nextReviewAt = st.nextReviewAt;
                }
                if (row.rating == 0) {
                    nNew++;
                } else if (row.nextReviewAt <= (i64)time(nullptr) * 1000) {
                    nDue++;
                } else if (row.interval <= 1) {
                    nLearn++;
                } else {
                    nOk++;
                }

                WStr label = FcListCardLabelTemp(tab, card, totalCards + 1, pt, ptPage);
                int itemIdx = (int)SendMessageW(hwndList, LB_ADDSTRING, 0, (LPARAM)label.s);
                if (itemIdx != LB_ERR) {
                    SendMessageW(hwndList, LB_SETITEMDATA, (WPARAM)itemIdx, (LPARAM)totalCards);
                }
                win->flashcard.listaRows.Append(row);
                totalCards++;
            }
            FreePageText(&pt);
        }
    }

    // don't keep a selection from the previous population
    SendMessageW(hwndList, LB_SETCURSEL, (WPARAM)-1, 0);

    logf("[fc] FlashcardSidebarPopulate - %d cards total (new=%d due=%d learn=%d ok=%d)\n", totalCards, nNew, nDue, nLearn, nOk);
}

// re-lay out + repaint after RelayoutFrame moved the panel
void RelayoutFlashcardListPanel(MainWindow* win) {
    if (!win || !win->flashcard.hwndListaBox || !win->uiState.fcListVisible) {
        return;
    }
    LayoutListaContainer(win);
    RedrawWindow(win->flashcard.hwndListaBox, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
    if (win->flashcard.listaSplitter && win->flashcard.listaSplitter->hwnd) {
        HwndInvalidate(win->flashcard.listaSplitter->hwnd, true);
    }
}

// Select and scroll to a card in the Lista panel. Used by Canvas ctrl+click
// on a flashcard highlight. Returns true if the card was found and selected.
// cardIdx is the row index in listaRows (not the per-tab card index).
bool FlashcardSidebarSelectAndScrollToCard(MainWindow* win, int rowIdx) {
    if (!win || !win->flashcard.hwndListaView) {
        return false;
    }
    if (rowIdx < 0 || rowIdx >= len(win->flashcard.listaRows)) {
        return false;
    }
    HWND hwndList = win->flashcard.hwndListaView;
    // Select the item
    SendMessageW(hwndList, LB_SETCURSEL, (WPARAM)rowIdx, 0);
    // Scroll to make it visible
    SendMessageW(hwndList, LB_SETTOPINDEX, (WPARAM)rowIdx, 0);
    // Update active card state and navigate
    const FcListRow& row = win->flashcard.listaRows[rowIdx];
    if (row.tab) {
        win->flashcard.activeListCardTab = row.tab;
        win->flashcard.activeListCardIdx = row.cardIdx;
        FlashcardNavigateToCard(win, row.tab, row.cardIdx);
        MainWindowRerender(win);
        FlashcardToolbarUpdateState(win);
        return true;
    }
    return false;
}

// Incremental sidebar update: refresh a single row whose study state changed (rating).
// Returns true if incremental update was performed, false if full rebuild needed.
// Preconditions for incremental update:
//  1. Lista panel exists and is visible
//  2. The rated card's tab is the current tab (incremental update only works
//     when the rated card is in the current tab; cross-tab rating requires
//     full rebuild via FlashcardSidebarPopulate).
//  3. The studyOrder index is valid and maps to a card in the current tab
//  4. The listaRows count matches the listbox item count (no structural changes)
//  5. The card hasn't been added/removed (only state changed: rating/interval/nextReviewAt)
// If any precondition fails, returns false and caller must do full rebuild via FlashcardSidebarPopulate.
// The static label (masked text) does not change on state update -> no page text extraction.
bool FlashcardSidebarUpdateIncremental(MainWindow* win, int studyOrderIdx, WindowTab* tab) {
    if (!win || !win->flashcard.hwndListaBox || !win->flashcard.hwndListaView || !win->uiState.fcListVisible) {
        return false;
    }
    // Incremental update only works when the rated card is in the current tab.
    // Cross-tab rating requires full rebuild via FlashcardSidebarPopulate.
    WindowTab* curTab = win->CurrentTab();
    if (tab != curTab) {
        logf("[fc][perf] sidebar: incremental skipped (tab mismatch: rated=%p current=%p)\n", (void*)tab,
             (void*)curTab);
        return false;
    }
    if (!tab || studyOrderIdx < 0) {
        return false;
    }
    // The studyOrder entry must be valid
    if (studyOrderIdx >= len(win->flashcard.studyOrder)) {
        logf("[fc][perf] sidebar: incremental skipped (studyOrderIdx=%d >= len=%d)\n", studyOrderIdx,
             len(win->flashcard.studyOrder));
        return false;
    }
    FlashcardQueueEntry& e = win->flashcard.studyOrder[studyOrderIdx];
    if (e.tab != tab || e.cardIdx < 0 || e.cardIdx >= len(tab->flashcard.cards)) {
        logf("[fc][perf] sidebar: incremental skipped (invalid queue entry tab=%p cardIdx=%d)\n", (void*)e.tab,
             e.cardIdx);
        return false;
    }
    // The card in the tab's cards array
    Flashcard& card = tab->flashcard.cards[e.cardIdx];
    // Find the corresponding row in listaRows (by tab + cardIdx, since cardIdx alone
    // is not unique across multiple tabs in the session List)
    int rowIdx = -1;
    for (int i = 0; i < len(win->flashcard.listaRows); i++) {
        if (win->flashcard.listaRows[i].tab == tab && win->flashcard.listaRows[i].cardIdx == e.cardIdx) {
            rowIdx = i;
            break;
        }
    }
    if (rowIdx < 0) {
        logf("[fc][perf] sidebar: incremental skipped (tab=%p cardIdx=%d not found in listaRows)\n", (void*)tab, e.cardIdx);
        return false;
    }
    // Verify listbox item count matches listaRows count (no structural changes)
    HWND hwndList = win->flashcard.hwndListaView;
    int listCount = (int)SendMessageW(hwndList, LB_GETCOUNT, 0, 0);
    if (listCount != len(win->flashcard.listaRows)) {
        logf("[fc][perf] sidebar: incremental skipped (listCount=%d != listaRows=%d)\n", listCount,
             len(win->flashcard.listaRows));
        return false;
    }
    // Verify the listbox item data at rowIdx matches the row index
    LRESULT itemData = SendMessageW(hwndList, LB_GETITEMDATA, (WPARAM)rowIdx, 0);
    if (itemData != rowIdx) {
        logf("[fc][perf] sidebar: incremental skipped (itemData=%lld != rowIdx=%d)\n", itemData, rowIdx);
        return false;
    }
    // All preconditions met: update the row's state data from the study state
    int foundIdx = FlashcardStateFindIdx(tab->flashcard.studyDoc.states, card.key, nullptr);
    if (foundIdx >= 0) {
        const FlashcardStudyState& st = tab->flashcard.studyDoc.states[foundIdx].state;
        win->flashcard.listaRows[rowIdx].rating = st.rating;
        win->flashcard.listaRows[rowIdx].interval = st.interval;
        win->flashcard.listaRows[rowIdx].nextReviewAt = st.nextReviewAt;
    } else {
        // No study state (shouldn't happen after rating, but handle gracefully)
        win->flashcard.listaRows[rowIdx].rating = 0;
        win->flashcard.listaRows[rowIdx].interval = 0;
        win->flashcard.listaRows[rowIdx].nextReviewAt = 0;
    }
    // The static label (masked text) is stored in the listbox item itself and
    // does not change when only the study state changes. We do NOT re-extract
    // page text here - that only happens in full rebuild (FlashcardSidebarPopulate).
    // Invalidate just this row to trigger owner-draw repaint with new Due/Status.
    RECT itemRect;
    if (SendMessageW(hwndList, LB_GETITEMRECT, (WPARAM)rowIdx, (LPARAM)&itemRect)) {
        InvalidateRect(hwndList, &itemRect, TRUE);
    }
    // Also update the Due/Status in the header strip if it shows aggregates
    // (not needed currently, but kept for symmetry)
    logf("[fc][perf] sidebar: incremental updated row=%d cardIdx=%d rating=%d interval=%d\n", rowIdx, e.cardIdx,
         win->flashcard.listaRows[rowIdx].rating, win->flashcard.listaRows[rowIdx].interval);
    return true;
}
