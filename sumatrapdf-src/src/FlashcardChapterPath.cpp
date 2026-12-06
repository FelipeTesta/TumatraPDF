#include "base/Base.h"
#include "base/Win.h"
#include "Settings.h"
#include "GlobalPrefs.h"
#include "DocController.h"
#include "TreeModel.h"
#include "EngineBase.h"
#include "DisplayModel.h"
#include "WindowTab.h"
#include "MainWindow.h"
#include "Commands.h"
#include "Toolbar.h"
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

// Pure: last TOC item in document order whose pageNo <= physPageNo.
// That item's range covers the page (its range runs from its own page to the
// page before the next flattened item, or end of doc for the last one).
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
    for (int i = 0; i < len(flat); i++) {
        if (flat[i]->pageNo <= physPageNo) {
            best = flat[i]; // document order: keep the last one that qualifies
        }
    }
    return best;
}

FlashcardChapterPath FlashcardChapterPathForPage(TocTree* toc, int physPageNo) {
    FlashcardChapterPath res;
    TocItem* item = FindContainingItem(toc, physPageNo);
    if (!item) {
        return res; // empty levels
    }
    CollectAncestorChain(item, res.levels);
    return res;
}

// ---- pure truncation formatter ----------------------------------------------

static int StrLenChars(const Str& s) {
    return len(s);
}

// Truncate a single level's title to fit `budget` chars, cutting the excess
// at the BEGINNING and prefixing '…' when it doesn't fit.
// Always returns a heap-allocated Str (caller must str::Free). Never exceeds
// `budget` bytes.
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
        // Only room for the ellipsis itself (… = U+2026, 3 UTF-8 bytes: E2 80 A6).
        static char kEllipsis[] = "\xE2\x80\xA6";
        sb.Append(Str{kEllipsis, 3});
        return sb.TakeStr();
    }
    int keep = budget - 1; // chars from the end
    const char* src = title.s + (n - keep);
    sb.Append(Str{"\xE2\x80\xA6", 3}); // ellipsis U+2026
    for (int i = 0; i < keep; i++) {
        sb.AppendChar(src[i]);
    }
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

// ---- overlay update-if-changed ----------------------------------------------

namespace {
// Per-window chapter overlay state (file-local, no MainWindow.h changes).
static int gLastPhysPage = -1;
static Str gLastText; // owned (str::Dup), freed on replace/clear
} // namespace

void UpdateChapterOverlayText(MainWindow* win) {
    if (!win || !win->flashcard.on) {
        if (win->autoScroll.hwndEtaLabel) {
            ShowWindow(win->autoScroll.hwndEtaLabel, SW_HIDE);
        }
        gLastPhysPage = -1;
        str::Free(gLastText);
        gLastText = {};
        return;
    }

    // ETA (autoscroll) wins: hide chapter label while autoscroll ETA is showing.
    if (win->autoScroll.active && win->autoScroll.hwndEtaLabel && IsWindowVisible(win->autoScroll.hwndEtaLabel)) {
        ShowWindow(win->autoScroll.hwndEtaLabel, SW_HIDE);
        gLastPhysPage = -1;
        str::Free(gLastText);
        gLastText = {};
        return;
    }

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
        // No TOC or page before first bookmark: hide.
        if (win->autoScroll.hwndEtaLabel) {
            ShowWindow(win->autoScroll.hwndEtaLabel, SW_HIDE);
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

    // Ensure the overlay window exists (reuse the ETA overlay window).
    if (!win->autoScroll.hwndEtaLabel) {
        CreateEtaLabel(win);
    }
    HWND hwndLabel = win->autoScroll.hwndEtaLabel;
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
