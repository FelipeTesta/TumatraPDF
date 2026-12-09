#include "base/Base.h"
#include "base/Dpi.h"
#include "base/Win.h"
#include "Settings.h"
#include "GlobalPrefs.h"
#include "DocController.h"
#include "TreeModel.h"
#include "EngineBase.h"
#include "DisplayModel.h"
#include "WindowTab.h"
#include "MainWindow.h"
#include "FlashcardChapterPath.h"

// ---- pure TOC path lookup ---------------------------------------------------

// Flatten the TOC depth-first in document order (item, then its subtree, then
// next sibling), skipping items with no valid page. Mirrors the bookmark-mirror
// logic in FlashcardToolbar.cpp:FilterFlattenTocItem.
static void FlattenTocWithPages(TocItem* item, Vec<TocItem*>& flat) {
    if (!item) {
        return;
    }
    if (item->pageNo >= 1) {
        flat.Append(item);
    }
    FlattenTocWithPages(item->child, flat);
    FlattenTocWithPages(item->next, flat);
}

// Walk up from `item` to the root, collecting titles. Returns levels in
// root-to-item order (newest/last level = `item` itself).
static void CollectAncestorChain(TocItem* item, Vec<Str>& out) {
    if (!item) {
        return;
    }
    Vec<TocItem*> rev;
    for (TocItem* cur = item; cur; cur = cur->parent) {
        rev.Append(cur);
    }
    for (int i = len(rev) - 1; i >= 0; i--) {
        out.Append(rev[i]->title);
    }
}

// Pure: the TOC item whose page RANGE covers physPageNo.
// An item's range starts at its own pageNo and ends immediately before the
// next item's start page (in ascending page order). Among items whose
// pageNo <= physPageNo, the containing item is the one with the LARGEST
// pageNo (ties -> first in document order). This is independent of DFS order:
// e.g. Capitolo 1 (page 1) and Capitolo 2 (page 50) -> page 49 selects
// Capitolo 1, not Capitolo 2.
static TocItem* FindContainingItem(TocTree* toc, int physPageNo) {
    if (!toc || !toc->root) {
        return nullptr;
    }
    Vec<TocItem*> flat;
    // Start from the real root's children (root itself is a sentinel).
    for (TocItem* child = toc->root->child; child; child = child->next) {
        FlattenTocWithPages(child, flat);
    }
    TocItem* best = nullptr;
    int bestPageNo = -1;
    for (int i = 0; i < len(flat); i++) {
        Str ti{flat[i]->title.s, flat[i]->title.len};
        logf("[fc-chapter]   flat[%d] pageNo=%d title='%s'\n", i, flat[i]->pageNo, ti);
        if (flat[i]->pageNo <= physPageNo && flat[i]->pageNo > bestPageNo) {
            bestPageNo = flat[i]->pageNo;
            best = flat[i]; // ties: first in document order wins (strictly greater)
        }
    }
    Str bi{best ? best->title.s : nullptr, best ? best->title.len : 0};
    logf("[fc-chapter] FindContainingItem -> best pageNo=%d title='%s'\n", best ? best->pageNo : -1, bi);
    return best;
}

FlashcardChapterPath FlashcardChapterPathForPage(TocTree* toc, int physPageNo) {
    FlashcardChapterPath res;
    TocItem* item = FindContainingItem(toc, physPageNo);
    if (!item) {
        logf("[fc-chapter] FindContainingItem returned nullptr for physPageNo=%d\n", physPageNo);
        return res; // empty levels
    }
    Str ii{item->title.s, item->title.len};
    logf("[fc-chapter] FindContainingItem(physPageNo=%d) -> item->pageNo=%d title='%s'\n",
         physPageNo, item->pageNo, ii);
    CollectAncestorChain(item, res.levels);
    return res;
}

// ---- pure truncation formatter ----------------------------------------------

static int StrLenChars(const Str& s) {
    // Count UTF-8 codepoints (characters), not bytes. '…' (U+2026) counts as 1.
    return Utf8CodepointCount(s);
}

// Truncate a single level's title to fit `budget` characters, cutting the
// excess at the BEGINNING and prefixing '…' when it doesn't fit.
// Always returns a heap-allocated Str (caller must str::Free). Never exceeds
// `budget` characters (counting the ellipsis as 1 character).
static Str TruncateLevel(const Str& title, int budget) {
    str::Builder sb;
    if (budget <= 0) {
        return sb.TakeStr();
    }
    int n = StrLenChars(title);
    if (n <= budget) {
        sb.Append(title);
        return sb.TakeStr();
    }
    if (budget < 2) {
        // Only room for the ellipsis itself (… = U+2026, 1 character).
        static char kEllipsis[] = "\xE2\x80\xA6";
        sb.Append(Str{kEllipsis, 3});
        return sb.TakeStr();
    }
    int keep = budget - 1; // characters from the end
    const int startCodepoint = n - keep; // codepoint index where kept portion starts
    int startByte = Utf8CodepointToByteIndex(title, startCodepoint);
    int byteLen = title.s ? title.len : 0; // byte count, not char count
    sb.Append(Str{"\xE2\x80\xA6", 3}); // ellipsis U+2026
    sb.Append(Str{title.s + startByte, byteLen - startByte}); // bytes from startByte to end
    return sb.TakeStr();
}

// Format chapter path with per-level budget distribution.
// N includes separators ('/') and ellipsis ('…', 1 char each).
// Returns a heap-allocated Str (caller must str::Free).
Str FormatChapterPath(const Vec<Str>& levels, int maxChars) {
    if (maxChars <= 0 || len(levels) == 0) {
        return {};
    }
    int nLevels = len(levels);
    int totalSep = nLevels - 1; // one '/' between levels

    // Equal base budget per level: (maxChars - totalSep) / nLevels.
    int baseBudget = (maxChars - totalSep) / nLevels;
    if (baseBudget < 1) {
        baseBudget = 1; // each level gets at least 1 char (for '…' if needed)
    }

    // Per-level budgets, starting equal.
    Vec<int> budgets;
    for (int i = 0; i < nLevels; i++) {
        budgets.Append(baseBudget);
    }

    // Redistribute: levels shorter than their budget give unused budget to
    // levels that need more. Iterate until stable.
    bool changed = true;
    while (changed) {
        changed = false;
        int spare = 0;
        for (int i = 0; i < nLevels; i++) {
            int need = StrLenChars(levels[i]);
            if (need < budgets[i]) {
                spare += budgets[i] - need;
                budgets[i] = need;
            }
        }
        if (spare > 0) {
            for (int i = 0; i < nLevels && spare > 0; i++) {
                int need = StrLenChars(levels[i]);
                if (need > budgets[i]) {
                    int give = need - budgets[i];
                    if (give > spare) {
                        give = spare;
                    }
                    budgets[i] += give;
                    spare -= give;
                    changed = true;
                }
            }
        }
    }

    // Build result: join truncated levels with '/'.
    str::Builder sb;
    for (int i = 0; i < nLevels; i++) {
        if (i > 0) {
            sb.AppendChar('/');
        }
        Str t = TruncateLevel(levels[i], budgets[i]);
        sb.Append(t);
        str::Free(t);
    }
    return sb.TakeStr();
}

// ---- overlay (own window, separate from ETA overlay) -----------------------

// Chapter overlay window class (own class, separate from ETA overlay's
// TumatraPDFEtaOverlay). Same painting: color-key background erased, text on
// black pill. Own HWND: win->flashcard.hwndChapterLabel.
static constexpr wchar_t kChapterOverlayClass[] = L"TumatraPDFChapterOverlay";
// Color-key used to make the overlay background transparent (magenta).
static constexpr COLORREF kChapterOverlayKeyColor = RGB(255, 0, 255);

static LRESULT CALLBACK WndProcChapterOverlay(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH hBrush = CreateSolidBrush(kChapterOverlayKeyColor);
            FillRect(hdc, &rc, hBrush);
            DeleteObject(hBrush);
            InflateRect(&rc, -4, -2);
            HBRUSH bg = CreateSolidBrush(RGB(0, 0, 0));
            FillRect(hdc, &rc, bg);
            DeleteObject(bg);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(255, 255, 255));
            wchar_t text[64] = {};
            GetWindowTextW(hwnd, text, dimof(text));
            DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            EndPaint(hwnd, &ps);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Creates the chapter label overlay as a bottom-left canvas child window.
// Own HWND stored in win->flashcard.hwndChapterLabel — never touches the ETA
// overlay's window (win->autoScroll.hwndEtaLabel).
void CreateChapterLabel(MainWindow* win) {
    if (win->flashcard.hwndChapterLabel != nullptr) {
        return; // already created
    }
    if (!win->hwndCanvas) {
        return;
    }
    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = WndProcChapterOverlay;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kChapterOverlayClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        classRegistered = true;
    }
    RECT rcCanvas;
    GetWindowRect(win->hwndCanvas, &rcCanvas);
    MapWindowPoints(HWND_DESKTOP, GetParent(win->hwndCanvas), (LPPOINT)&rcCanvas, 2);
    int dx = DpiScale(win->hwndFrame, 200); // width for chapter path text
    int dy = DpiScale(win->hwndFrame, 22);
    // Hidden until first page has a TOC chapter (UpdateChapterOverlayText shows it).
    HWND h =
        CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT, kChapterOverlayClass, L"", WS_CHILD,
                        rcCanvas.left, rcCanvas.top, dx, dy, GetParent(win->hwndCanvas),
                        (HMENU) nullptr, GetModuleHandleW(nullptr), nullptr);
    win->flashcard.hwndChapterLabel = h;
    SetLayeredWindowAttributes(h, kChapterOverlayKeyColor, 0, LWA_COLORKEY);
    PositionChapterLabel(win);
}

// Positions the chapter overlay at the bottom-left corner of the canvas.
// ETA overlay is bottom-right; chapter label is bottom-left so they never overlap.
void PositionChapterLabel(MainWindow* win) {
    HWND hwndLabel = win->flashcard.hwndChapterLabel;
    if (!hwndLabel || !win->hwndCanvas) {
        return;
    }
    RECT rcCanvas;
    GetWindowRect(win->hwndCanvas, &rcCanvas);
    MapWindowPoints(HWND_DESKTOP, GetParent(win->hwndCanvas), (LPPOINT)&rcCanvas, 2);
    int dx = DpiScale(win->hwndFrame, 240); // width for long chapter paths
    int dy = DpiScale(win->hwndFrame, 22);
    int margin = DpiScale(win->hwndFrame, 8);
    int x = margin; // bottom-left
    int y = (rcCanvas.bottom - rcCanvas.top) - dy - margin;
    SetWindowPos(hwndLabel, HWND_TOP, rcCanvas.left + x, rcCanvas.top + y, dx, dy, SWP_NOACTIVATE);
}

// Per-window chapter overlay state (no MainWindow.h changes beyond the handle).
namespace {
static int gLastPhysPage = -1;
static Str gLastText; // owned (str::Dup), freed on replace/clear
} // namespace

void UpdateChapterOverlayText(MainWindow* win) {
    if (!win || !win->flashcard.on) {
        // Flashcard mode off: hide chapter overlay if present.
        if (win->flashcard.hwndChapterLabel) {
            ShowWindow(win->flashcard.hwndChapterLabel, SW_HIDE);
        }
        gLastPhysPage = -1;
        str::Free(gLastText);
        gLastText = {};
        return;
    }

    // NEVER touch win->autoScroll.hwndEtaLabel — the ETA overlay is independent.
    // The chapter overlay only hides ITSELF when flashcard mode is off or no TOC.

    WindowTab* tab = win->CurrentTab();
    if (!tab) {
        return;
    }
    DisplayModel* dm = tab->AsFixed();
    if (!dm) {
        return;
    }
    int virtPage = dm->CurrentPageNo();
    if (!dm->ValidPageNo(virtPage)) {
        return;
    }
    int physPage = dm->VirtualToPhysical(virtPage);

    // Only recompute when the physical page changed.
    if (physPage == gLastPhysPage) {
        return;
    }

    TocTree* toc = tab->currToc;
    if (!toc) {
        // TOC sidebar may be closed: fall back to the engine's TOC tree.
        toc = tab->ctrl ? tab->ctrl->GetToc() : nullptr;
    }
    FlashcardChapterPath path = FlashcardChapterPathForPage(toc, physPage);
    if (len(path.levels) == 0) {
        // No TOC or page before first bookmark: hide chapter overlay only.
        if (win->flashcard.hwndChapterLabel) {
            ShowWindow(win->flashcard.hwndChapterLabel, SW_HIDE);
        }
        str::Free(gLastText);
        gLastText = {};
        gLastPhysPage = physPage;
        return;
    }

    int maxChars = gGlobalPrefs->flashcardSettings.flashcardChapterMaxChars;
    Str text = FormatChapterPath(path.levels, maxChars);

    // No change since last time: just advance the page cache.
    if (gLastText.s && str::Eq(gLastText, text)) {
        str::Free(text);
        gLastPhysPage = physPage;
        return;
    }

    // Ensure the overlay window exists (own window, never the ETA overlay).
    if (!win->flashcard.hwndChapterLabel) {
        CreateChapterLabel(win);
    }
    HWND hwndLabel = win->flashcard.hwndChapterLabel;
    if (!hwndLabel) {
        str::Free(gLastText);
        str::Free(text);
        gLastText = {};
        gLastPhysPage = physPage;
        return;
    }

    HwndSetText(hwndLabel, text);
    ShowWindow(hwndLabel, SW_SHOW);
    HwndInvalidateRect(hwndLabel, HwndClientRect(hwndLabel), false);

    str::Free(gLastText);
    gLastText = text;
    gLastPhysPage = physPage;
}

void ClearChapterOverlayState() {
    gLastPhysPage = -1;
    str::Free(gLastText);
    gLastText = {};
}

Str GetChapterLabelText() {
    return gLastText;
}
