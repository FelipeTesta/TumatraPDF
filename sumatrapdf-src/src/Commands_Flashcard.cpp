/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "Commands.h"
#include "Settings.h"
#include "SumatraConfig.h" // gForTesting: under -for-testing the prewarmer must stay active
#include "GlobalPrefs.h"
#include "Translations.h"
#include "Annotation.h"
#include "DocProperties.h"
#include "TreeModel.h"
#include "DocController.h"
#include "EngineBase.h"
#include "DisplayModel.h"
#include "RenderCache.h"
extern "C" {
#include <mupdf/pdf.h>
}
#include "EngineMupdf.h"
#include "base/GuessFileType.h"
#include "base/File.h"
#include "base/Win.h"
#include "EngineAll.h"
#include "SumatraPDF.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "Tabs.h"
#include "Toolbar.h"
#include "SumatraDialogs.h"
#include "AppSettings.h"
#include "Selection.h"
#include "EditAnnotations.h"
#include "Flashcard.h"
#include "FlashcardSidebar.h"
#include "FlashcardStats.h"
#include "ProfileData.h"
#include "SidecarContainer.h"
#include "Canvas.h"   // kFlashcardStudyTimerID
#include "Theme.h"    // ThemeWindowBackgroundColor, DpiScale
#include "base/Dpi.h" // DpiScale
#include "AutoScroll.h"
#include "Notifications.h"
#include "Commands_Flashcard.h"

bool RelayoutFrame(MainWindow* win, bool updateToolbars = true, int sidebarDx = -1);

static void AddUniquePageNo(Vec<int>& pageNos, int pageNo) {
    for (int i = 0; i < len(pageNos); i++) {
        if (pageNos[i] == pageNo) return;
    }
    pageNos.Append(pageNo);
}

// True when the current text selection re-creates an EXISTING flashcard:
// identical page set with each page's union-bounds within 1pt. Single-char
// differences shift the bounds by more than 1pt ("casca de cebola" allowed).
static bool FlashcardSelectionIsDuplicate(WindowTab* tab, const Vec<SelectionOnPage>* sel, const Vec<int>& pageNos) {
    if (!tab || !sel || len(pageNos) == 0) {
        return false;
    }
    // per-page union bounds of the selection
    Vec<RectF> selByPage;
    Vec<int> selPageNos;
    auto UnionRectLocal = [](const RectF& a, const RectF& b) -> RectF {
        float left = a.x < b.x ? a.x : b.x;
        float top = a.y < b.y ? a.y : b.y;
        float rightA = a.x + a.dx;
        float rightB = b.x + b.dx;
        float bottomA = a.y + a.dy;
        float bottomB = b.y + b.dy;
        float right = rightA > rightB ? rightA : rightB;
        float bottom = bottomA > bottomB ? bottomA : bottomB;
        return RectF(left, top, right - left, bottom - top);
    };
    for (auto& s : *sel) {
        bool found = false;
        for (int i = 0; i < len(selPageNos); i++) {
            if (selPageNos[i] == s.pageNo) {
                selByPage[i] = UnionRectLocal(selByPage[i], s.rect);
                found = true;
                break;
            }
        }
        if (!found) {
            selPageNos.Append(s.pageNo);
            selByPage.Append(s.rect);
        }
    }
    for (int i = 0; i < len(selPageNos); i++) {
        if (!(selByPage[i].dx > 0.f && selByPage[i].dy > 0.f)) {
            return false; // selection not on this page? treat as non-duplicate… actually just skip this page
        }
    }
    DisplayModel* dm = tab ? tab->AsFixed() : nullptr;
    EngineBase* engine = dm ? dm->GetEngine() : nullptr;
    if (!engine) {
        return false;
    }
    auto nearF = [](float a, float b) {
        float d = a - b;
        return d < 0 ? -d : d;
    };
    bool allPagesMatch = true;
    for (int i = 0; i < len(selPageNos); i++) {
        int pageNo = selPageNos[i];
        const RectF& u = selByPage[i];
        Vec<Annotation*> annots;
        if (!EngineGetPageAnnotations(engine, pageNo, annots)) {
            allPagesMatch = false;
            break;
        }
        bool pageHasDup = false;
        for (Annotation* a : annots) {
            if (!a) {
                continue;
            }
            if (a->type != AnnotationType::Highlight) {
                continue;
            }
            Str author = Author(a);
            if (!str::StartsWith(author, StrL("TumatraPDF-Flashcard"))) {
                continue;
            }
            if (nearF(a->bounds.x, u.x) < 1.0f && nearF(a->bounds.y, u.y) < 1.0f && nearF(a->bounds.dx, u.dx) < 1.0f &&
                nearF(a->bounds.dy, u.dy) < 1.0f) {
                pageHasDup = true;
                break;
            }
        }
        if (!pageHasDup) {
            allPagesMatch = false;
            break;
        }
    }
    return allPagesMatch;
}

// xorshift128+ generator: better distribution than rand() (and rand()%n is
// modulo-biased). Seeded once at first use; good enough for shuffling the
// study queue.
static u64 sXorshift128State[2] = {0, 0};

static u64 Xorshift128Next() {
    u64* s = sXorshift128State;
    if (s[0] == 0 && s[1] == 0) {
        u64 t = (u64)time(nullptr) ^ ((u64)GetTickCount64() << 21);
        s[0] = t ? t : 88172645463325252ULL;
        s[1] = t ^ 0x9E3779B97F4A7C15ULL;
    }
    u64 x = s[0];
    u64 y = s[1];
    s[0] = y;
    x ^= x << 23;
    x ^= x >> 17;
    x ^= y ^ (y >> 26);
    s[1] = x;
    return x + y;
}

template <typename T>
static void ShuffleVecInPlace(Vec<T>& v) {
    for (int i = len(v) - 1; i > 0; i--) {
        int j = (int)(Xorshift128Next() % ((u64)i + 1));
        T tmp = v[i];
        v[i] = v[j];
        v[j] = tmp;
    }
}

// Lazy-load a tab's flashcard cards + study states. Returns true when the tab
// is a loaded PDF document (cards ready to use, even if it has 0 cards);
// false for non-document tabs, non-PDF engines or not-yet-loaded tabs.
bool FlashcardEnsureTabCards(WindowTab* tab) {
    if (!tab || tab->IsNonDocumentTab()) {
        return false;
    }
    DisplayModel* dm = tab->AsFixed();
    if (!dm) {
        return false;
    }
    if (!tab->flashcard.cardsLoaded) {
        auto* engine = AsEngineMupdf(dm->GetEngine());
        if (!engine) {
            return false;
        }
        tab->flashcard.cards = FlashcardLoadFromDocument(engine);
        tab->flashcard.cardsLoaded = true;
        FlashcardBuildPageIndex(tab->flashcard);
        if (tab->filePath) {
            tab->flashcard.studyDoc = FlashcardStudyLoad(tab->filePath.s);
        }
        logf("[fc] EnsureTabCards - '%s': loaded %d cards, %d study states\n", FlashcardTabLogName(tab),
             len(tab->flashcard.cards), len(tab->flashcard.studyDoc.states));
    }
    return true;
}

// Clear the Lista-selected active card state when a tab's cards are reloaded.
// Call this at every site that reassigns tab->flashcard.cards via FlashcardLoadFromDocument.
static void FlashcardActiveListClearIfTab(MainWindow* win, WindowTab* tab) {
    if (win->flashcard.activeListCardTab == tab) {
        win->flashcard.activeListCardIdx = -1;
        win->flashcard.activeListCardTab = nullptr;
    }
}

// Shared refresh after a flashcard annotation is deleted by ANY path.
// Reloads cards from document, repopulates List panel, clears active selection if it pointed to the deleted tab.
static void FlashcardRefreshAfterDelete(MainWindow* win, WindowTab* tab) {
    if (!win || !tab) return;
    DisplayModel* dm = tab->AsFixed();
    if (!dm) return;
    EngineBase* engine = dm->GetEngine();
    if (!engine) return;

    // Reload cards from document
    tab->flashcard.cards = FlashcardLoadFromDocument(AsEngineMupdf(engine));
    tab->flashcard.cardsLoaded = true;
    FlashcardBuildPageIndex(tab->flashcard);

    // Clear active list selection if it points to this tab
    FlashcardActiveListClearIfTab(win, tab);

    // Repopulate List panel if visible
    if (win->uiState.fcListVisible) {
        FlashcardSidebarPopulate(win);
    }

    // Update toolbar count
    FlashcardToolbarUpdateCount(win);
}

// Index of a tab inside win->tabs, -1 when the tab is no longer in this
// window (closed, or dragged out to another window — global sessions only
// count tabs that live in THIS window)
static int FindTabIndex(MainWindow* win, WindowTab* tab) {
    auto tabs = win->Tabs();
    for (int i = 0; i < len(tabs); i++) {
        if (tabs[i] == tab) {
            return i;
        }
    }
    return -1;
}

// Collect this tab's new/due cards into the group vectors, applying the tab's
// own page filter (each book keeps its own filter — a global session respects
// every book's filter independently).
static void CollectTabCards(MainWindow* win, WindowTab* tab, i64 now, Vec<FlashcardQueueEntry>& newCards,
                            Vec<FlashcardQueueEntry>& dueCards) {
    DisplayModel* dm = tab->AsFixed();
    if (!dm) {
        return;
    }
    int pageCount = dm->PageCount();
    // The filter expression is typed against the page numbers the USER SEES.
    // Under two-column v2 those are VIRTUAL (physical page k renders as virtual
    // 2k-1 / 2k), so the filter is evaluated in that space. Cards store PHYSICAL
    // pages, so a card passes when either of its virtual columns is included.
    // v2 off: virtual == physical, behaviour unchanged.
    bool v2 = dm->IsViewportCropV2Active();
    int filterPageCount = v2 ? dm->VirtualPageCount() : pageCount;
    // evaluate the page filter once per tab: pages[i-1] = 1 when included
    Vec<u8> pages;
    bool filtered = false;
    if (tab->flashcard.filterEnabled && tab->flashcard.filterExpr) {
        filtered = FlashcardFilterEval(tab->flashcard.filterExpr, filterPageCount, pages);
        logf("[fc] CollectTabCards - '%s': filter '%s' -> %s (%s pages, %d)\n", FlashcardTabLogName(tab),
             tab->flashcard.filterExpr, filtered ? StrL("active") : StrL("inactive (empty/invalid)"),
             v2 ? StrL("virtual") : StrL("physical"), filterPageCount);
    }
    auto virtualPageInFilter = [&](int vpg) { return vpg >= 1 && vpg <= len(pages) && pages[vpg - 1]; };
    // a cross-page card passes the page filter when ANY of its pages is in it
    auto pageInFilter = [&](int physicalPageNo) {
        if (!v2) {
            return virtualPageInFilter(physicalPageNo);
        }
        int leftColumn = 2 * physicalPageNo - 1;
        return virtualPageInFilter(leftColumn) || virtualPageInFilter(leftColumn + 1);
    };
    // Star level filter: check if card's stars level is included in the tab's starFilterMask
    auto starInFilter = [&](int stars) {
        return (tab->flashcard.starFilterMask & (1 << stars)) != 0;
    };
    int nBefore = len(newCards) + len(dueCards);
    for (int i = 0; i < len(tab->flashcard.cards); i++) {
        Flashcard& card = tab->flashcard.cards[i];
        // Star level filter: skip cards whose star level is not included
        if (!starInFilter(card.stars)) {
            continue;
        }
        if (filtered) {
            bool ok = pageInFilter(card.pageNo);
            for (int k = 0; !ok && k < len(card.extraPages); k++) {
                ok = pageInFilter(card.extraPages[k].pageNo);
            }
            if (!ok) {
                continue;
            }
        }
        // SRS: include only cards that are new (never rated) or due for review
        bool isNew = true;
        bool isDue = false;
        // Binary search in sorted states.
        int foundIdx = FlashcardStateFindIdx(tab->flashcard.studyDoc.states, card.key, nullptr);
        if (foundIdx >= 0) {
            const FlashcardStudyState& s = tab->flashcard.studyDoc.states[foundIdx].state;
            isNew = (s.rating == 0);
            isDue = (!isNew && s.nextReviewAt <= now);
        }
        FlashcardQueueEntry entry;
        entry.tab = tab;
        entry.cardIdx = i;
        if (isNew) {
            newCards.Append(entry);
        } else if (isDue) {
            dueCards.Append(entry);
        }
    }
    logf("[fc] CollectTabCards - '%s': %d cards pass (of %d)\n", FlashcardTabLogName(tab),
         len(newCards) + len(dueCards) - nBefore, len(tab->flashcard.cards));
}

// Helper: delete all flashcard annotations belonging to a card (primary page + extraPages)
// Returns true on success, false if the engine doesn't support annotations or any delete failed
static bool FlashcardDeleteCardAnnotations(WindowTab* tab, Flashcard& card) {
    DisplayModel* dm = tab->AsFixed();
    if (!dm) {
        return false;
    }
    EngineBase* engine = dm->GetEngine();
    if (!engine || !EngineSupportsAnnotations(engine)) {
        return false;
    }
    // capture the page list (primary + extraPages)
    Vec<int> pages;
    pages.Append(card.pageNo);
    for (const FlashcardPageGroup& g : card.extraPages) {
        pages.Append(g.pageNo);
    }
    // collect the card's flashcard annotations on all pages
    Vec<Annotation*> toDelete;
    for (int pageNo : pages) {
        Vec<Annotation*> annots;
        if (!EngineGetPageAnnotations(engine, pageNo, annots)) {
            continue;
        }
        for (Annotation* a : annots) {
            if (!a) {
                continue;
            }
            Str author = Author(a);
            if (!str::StartsWith(author, StrL("TumatraPDF-Flashcard"))) {
                continue;
            }
            if (!FlashcardCardPageBoundsMatch(card, pageNo, a->bounds)) {
                continue;
            }
            toDelete.Append(a);
        }
    }
    logf("[fc] FlashcardDeleteCardAnnotations - removing %d annotation(s) of card ('%s')\n", len(toDelete),
         FlashcardTabLogName(tab));
    bool allOk = true;
    for (Annotation* a : toDelete) {
        bool ok = DeleteAnnotationAndUpdateUI(tab, a);
        if (!ok) {
            allOk = false;
        }
    }
    return allOk;
}

// True when `tab` is allowed into the study order: when sessionDocSelection is
// empty there is no restriction; otherwise only tabs whose filePath is in the
// selection are included. The parallel agent populates sessionDocSelection from
// the filter dialog. crossDocSession=on ignores this (all documents).
bool FlashcardTabInSelection(MainWindow* win, WindowTab* tab) {
    auto& sel = win->flashcard.sessionDocSelection;
    if (len(sel) == 0) {
        return true; // no restriction
    }
    for (int i = 0; i < len(sel); i++) {
        if (str::Eq(tab->filePath, sel[i])) {
            return true;
        }
    }
    return false;
}

// True when sessionDocSelection is non-empty but matches NONE of the window's
// open tabs - every path in it is stale (document renamed/moved/closed since
// the selection was written). The Filter dialog treats such a selection as "no
// restriction" (all checked + rebuild); the study path must do the same, else
// a stale selection silently excludes the current document and EMPTIES the
// study order (nothing rated, nothing saved). The selection itself is NOT
// cleared here - the user keeps their choice for the next session; only the
// study scope ignores it.
static bool FlashcardSelectionMatchesNoOpenTab(MainWindow* win) {
    auto& sel = win->flashcard.sessionDocSelection;
    if (len(sel) == 0) {
        return false; // empty selection is no restriction, not a stale one
    }
    auto tabs = win->Tabs();
    for (WindowTab* tab : tabs) {
        for (int i = 0; i < len(sel); i++) {
            if (str::Eq(tab->filePath, sel[i])) {
                return false; // at least one open tab is still selected
            }
        }
    }
    return true;
}

static void BuildFilteredStudyOrder(MainWindow* win) {
    win->flashcard.studyOrder.Reset();
    i64 now = (i64)time(nullptr) * 1000;
    // collect new (never rated) and due cards SEPARATELY so the NewCardsPosition
    // setting can order them relative to each other
    Vec<FlashcardQueueEntry> newCards;
    Vec<FlashcardQueueEntry> dueCards;
    int nTabsUsed = 0;
    if (win->flashcard.crossDocSession) {
        // global session: all PDF tabs of THIS window (other windows never count)
        auto tabs = win->Tabs();
        for (WindowTab* tab : tabs) {
            if (FlashcardEnsureTabCards(tab)) {
                nTabsUsed++;
                CollectTabCards(win, tab, now, newCards, dueCards);
            }
        }
    } else {
        WindowTab* tab = win->CurrentTab();
        if (tab && FlashcardEnsureTabCards(tab)) {
            if (FlashcardTabInSelection(win, tab)) {
                nTabsUsed = 1;
                CollectTabCards(win, tab, now, newCards, dueCards);
            } else if (FlashcardSelectionMatchesNoOpenTab(win)) {
                // stale selection: every path in it is closed/gone - study the
                // current document instead of emptying the queue
                logf("[fc] session selection matches no open document - ignoring it (no restriction)\n");
                nTabsUsed = 1;
                CollectTabCards(win, tab, now, newCards, dueCards);
            }
        }
    }
    // random order (user setting): shuffle WITHIN each group, so the
    // new-cards position keeps its meaning (position = group order,
    // random = inside-group order)
    if (gGlobalPrefs->flashcardSettings.randomOrder) {
        ShuffleVecInPlace(newCards);
        ShuffleVecInPlace(dueCards);
    }
    // combine per NewCardsPosition: 0 = new first, 1 = new last,
    // 2 = mixed (proportional interleave, like Anki's "mix")
    int pos = gGlobalPrefs->flashcardSettings.newCardsPosition;
    int nNew = len(newCards);
    int nDue = len(dueCards);
    if (pos == 0) {
        win->flashcard.studyOrder.Append(newCards);
        win->flashcard.studyOrder.Append(dueCards);
    } else if (pos == 1) {
        win->flashcard.studyOrder.Append(dueCards);
        win->flashcard.studyOrder.Append(newCards);
    } else {
        int total = nNew + nDue;
        int iNew = 0, iDue = 0;
        for (int k = 0; k < total; k++) {
            // proportional stepping: take a new card when its "share" of the
            // queue has not been consumed yet; else the next due card
            if (iNew < nNew && (iDue >= nDue || (k * nNew) / total >= iNew)) {
                win->flashcard.studyOrder.Append(newCards[iNew++]);
            } else {
                win->flashcard.studyOrder.Append(dueCards[iDue++]);
            }
        }
    }
    TempStr posStr = pos == 0 ? StrL("newFirst") : (pos == 1 ? StrL("newLast") : StrL("mixed"));
    logf("[fc] BuildFilteredStudyOrder - %d cards (scope=%s, tabsUsed=%d, order=%s, new=%s, nNew=%d, nDue=%d)\n",
         len(win->flashcard.studyOrder), win->flashcard.crossDocSession ? StrL("global-session") : StrL("current-doc"),
         nTabsUsed, gGlobalPrefs->flashcardSettings.randomOrder ? StrL("random") : StrL("sequential"), posStr, nNew,
         nDue);
}

// --- s64-R9p adaptive prewarmer (P1+P2) ---
// Phase 1: EWMA of per-advance card-switch cost (win->flashcard.cardSwitchMsEwma,
// updated in the FlashcardNavigateToEntry wrapper) drives a prefetch budget
// N = clamp(round(150/ewma), 0, tierCap). Silent degrade (N=0, no UI) when the
// machine is weak (tier 0), under memory pressure, or ewma > 400 ms.
// Phase 2: single BELOW_NORMAL worker thread with a mutex-protected FIFO
// queue (<=4 jobs in flight, <=2 tile requests, <=2 warm docs per batch). An
// epoch counter (Interlocked) is bumped on any invalidation — stale jobs
// no-op. Engine access ONLY via the locked GetFzPageInfo(loadQuick=true)
// (pagesLock + renderLock); never raw fz ctx / _doc. Tiles only for same-dm
// near-visible virtual pages via gRenderCache (self-synchronizing).
struct FcWarmJob {
    LONG epoch = 0;
    WindowTab* tab = nullptr;
    DisplayModel* dm = nullptr;
    EngineMupdf* engine = nullptr;
    int pageNo = -1; // physical page
    Vec<int> extraPages;
    bool wantTile = false;
    int vPage = -1; // virtual page (cache key for RequestRendering)
    // Background scroll: card lives in another tab; the UI thread scrolls it to
    // the card while the user reads the current card. scrollYAtQueue is captured
    // at enqueue time (UI thread, safe to read dm) so we can detect if the user
    // moved the view and must not yank it (R3).
    bool wantBgScroll = false;
    int scrollYAtQueue = 0;
};

static volatile LONG gFcWarmEpoch = 1;
static volatile LONG gFcWarmActive = 0; // jobs executing right now
static CRITICAL_SECTION gFcWarmLock;
static bool gFcWarmLockInit = false;
static Vec<FcWarmJob> gFcWarmQueue;
static HANDLE gFcWarmThread = nullptr;
static HANDLE gFcWarmSignal = nullptr; // auto-reset: queue possibly non-empty
static bool gFcWarmStop = false;       // guarded by gFcWarmLock

static int FlashcardPrewarmTierCap() {
    static int cap = -1;
    if (cap < 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        MEMORYSTATUSEX ms;
        ms.dwLength = sizeof(ms);
        GlobalMemoryStatusEx(&ms);
        u64 totalPhys = ms.ullTotalPhys;
        DWORD cores = si.dwNumberOfProcessors;
        u64 gb = 1024ull * 1024 * 1024;
        if (cores <= 2 || totalPhys < 4 * gb) {
            cap = 0; // weak machine: silent N=0
        } else if (cores <= 4 || totalPhys < 8 * gb) {
            cap = 1;
        } else {
            cap = 2; // default target N <= 2
        }
    }
    return cap;
}

static int FlashcardPrewarmBudget(MainWindow* win) {
    double ewma = win->flashcard.cardSwitchMsEwma;
    // Under -for-testing the prewarmer must stay active (budget >= 1) so that
    // the cross-tab prewarm test can prove bg-scroll applied=1 instead of
    // passing vacuously on budget=0 (memory pressure / weak machine degrade).
    if (!gForTesting && ewma > 400.0) {
        return 0; // switch too slow to benefit — silent degrade
    }
    if (!gForTesting) {
        MEMORYSTATUSEX ms;
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms) && (ms.dwMemoryLoad >= 85 || ms.ullAvailPhys < 512ull * 1024 * 1024)) {
            return 0; // memory pressure — silent degrade
        }
    }
    int cap = FlashcardPrewarmTierCap();
    double d = ewma < 1.0 ? 1.0 : ewma;
    int n = (int)(150.0 / d + 0.5);
    if (n < 0) {
        n = 0;
    }
    if (!gForTesting && n > cap) {
        n = cap;
    }
    if (n < 1) {
        n = 1;
    }
    return n;
}

// TASK 2(a): Sync page-info prefetch gets its own count that does NOT
// collapse to 0 when ewma>400 or tier cap=0. The page-info parse is cheap
// (sub-ms when cached, a few ms cold) and MUST warm at least the NEW card
// (which Navigate is about to use). Returns 1..tierCap (max 2). The tile
// prewarm continues to use FlashcardPrewarmBudget (can be 0).
// Rationale for floor=1 on weak machines (cap=0): GetFzPageInfo(loadQuick=true)
// is sub-ms when cached, a few ms for first-touch parse -> acceptable overhead
// even on <=2 cores / <4 GB RAM. The floor breaks the vicious circle where
// zero prefetch -> cold parse -> slow nav -> low EWMA -> zero prefetch.
static int FlashcardPrefetchCount(MainWindow* win) {
    int cap = FlashcardPrewarmTierCap();
    if (cap <= 0) {
        return 1; // weak machine: still warm the immediate next card (floor=1)
    }
    return cap; // 1 or 2 — never more than the tile tier cap
}

static DWORD WINAPI FlashcardPrewarmWorker(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        FcWarmJob job;
        bool haveJob = false;
        EnterCriticalSection(&gFcWarmLock);
        // Drain stale jobs immediately (no 40 ms wait penalty): pop until we find
        // a fresh job or the queue empties. A stale job (epoch bumped by
        // FlashcardPrewarmInvalidate) is discarded and the loop continues — the
        // pump re-enqueues it on the next advance via prewarmFilledForIdx.
        while (len(gFcWarmQueue) > 0) {
            job = gFcWarmQueue[0];
            // slice F7: Release the job's inner extraPages buffer before
            // RemoveAt overwrites this element (RemoveAt memmoves without
            // freeing Vec members, so the buffer would leak).
            gFcWarmQueue[0].extraPages.FreeEls();
            gFcWarmQueue.RemoveAt(0);
            if (job.epoch == gFcWarmEpoch && gFcWarmActive < 4) {
                InterlockedIncrement(&gFcWarmActive);
                haveJob = true;
            }
        }
        if (!haveJob) {
            if (gFcWarmStop) {
                LeaveCriticalSection(&gFcWarmLock);
                break;
            }
            LeaveCriticalSection(&gFcWarmLock);
            WaitForSingleObject(gFcWarmSignal, 40);
            continue;
        }
        LeaveCriticalSection(&gFcWarmLock);
        if (job.engine) {
            job.engine->GetFzPageInfo(job.pageNo, true);
            int nExtra = len(job.extraPages);
            for (int k = 0; k < nExtra; k++) {
                job.engine->GetFzPageInfo(job.extraPages[k], true);
            }
        }
        if (job.wantTile && job.dm && gRenderCache) {
            if (job.epoch == gFcWarmEpoch && !job.dm->pauseRendering && job.dm->ValidPageNo(job.vPage)) {
                gRenderCache->RequestRenderingSpeculativeTile(job.dm, job.vPage);
            }
        }
        InterlockedDecrement(&gFcWarmActive);
    }
    return 0;
}

void FlashcardPrewarmInvalidate() {
    InterlockedIncrement(&gFcWarmEpoch);
    if (!gFcWarmLockInit) {
        return;
    }
    EnterCriticalSection(&gFcWarmLock);
    int dropped = len(gFcWarmQueue);
    // slice F7: release each queued job's inner extraPages buffer before Reset
    // (Reset frees the outer array but not each FcWarmJob's Vec<int> buffer).
    for (int i = 0; i < dropped; i++) {
        gFcWarmQueue[i].extraPages.FreeEls();
    }
    gFcWarmQueue.Reset();
    LeaveCriticalSection(&gFcWarmLock);
    // The epoch filter in the worker already discards stale jobs (epoch
    // mismatch). No wait for in-flight jobs — the old drain loop was dead
    // (condition false immediately because deadline = now+50, so
    // (int)(GetTickCount() - deadline) < 0 is never true). Removing it
    // avoids a potential UI freeze from Sleep(1) timer granularity.
    if (dropped > 0) {
        logf("[fc][perf] prewarm invalidate epoch=%d dropped=%d\n", (int)gFcWarmEpoch, dropped);
    }
}

// Apply a pending background-scroll target on the UI thread.
// R2: never mutate DisplayModel from the worker thread — this runs on the UI
//     thread (called from FlashcardStudyTick).
// R3: don't fight the user — apply only when (a) the target tab is not the
//     focused (current) tab, and (b) the tab's scroll position is still where
//     it was when the target was queued.
// R6: the epoch check protects against a tab closing mid-flight —
//     FlashcardPrewarmInvalidate bumps gFcWarmEpoch on tab close / order rebuild
//     / session end, making the target stale. All access is UI-thread only, so
//     the bgScrollTab pointer cannot dangle between the epoch check and the dm
//     dereference.
static void FlashcardApplyPendingBgScroll(MainWindow* win) {
    WindowTab* tab = win->flashcard.bgScrollTab;
    if (!tab || win->flashcard.bgScrollApplied) {
        win->flashcard.bgScrollTab = nullptr;
        win->flashcard.bgScrollApplied = false;
        return;
    }
    if (win->flashcard.bgScrollEpoch != gFcWarmEpoch) {
        // Stale target: invalidation bumped the epoch (tab closed, order rebuilt,
        // session ended). Drop it.
        logf("[fc][perf] prewarm bg-scroll tab=%p page=%d applied=0 reason=stale-epoch\n", (void*)tab,
             win->flashcard.bgScrollPageNo);
        win->flashcard.bgScrollTab = nullptr;
        win->flashcard.bgScrollApplied = false;
        return;
    }
    if (tab == win->CurrentTab()) {
        // R3: the target tab is the focused tab — don't yank the user's view.
        logf("[fc][perf] prewarm bg-scroll tab=%p page=%d applied=0 reason=target-tab-focused\n", (void*)tab,
             win->flashcard.bgScrollPageNo);
        win->flashcard.bgScrollTab = nullptr;
        win->flashcard.bgScrollApplied = false;
        return;
    }
    DisplayModel* dm = tab->AsFixed();
    if (!dm) {
        logf("[fc][perf] prewarm bg-scroll tab=%p page=%d applied=0 reason=no-dm\n", (void*)tab,
             win->flashcard.bgScrollPageNo);
        win->flashcard.bgScrollTab = nullptr;
        win->flashcard.bgScrollApplied = false;
        return;
    }
    // R3: if the user scrolled this tab manually after the target was queued,
    // don't yank the view.
    if (dm->yOffset() != win->flashcard.bgScrollYAtQueue) {
        logf("[fc][perf] prewarm bg-scroll tab=%p page=%d applied=0 reason=scroll-moved was=%d now=%d\n", (void*)tab,
             win->flashcard.bgScrollPageNo, win->flashcard.bgScrollYAtQueue, (int)dm->yOffset());
        win->flashcard.bgScrollTab = nullptr;
        win->flashcard.bgScrollApplied = false;
        return;
    }
    // Center the card in the viewport (same idiom as FlashcardNavigateToEntryInner:
    // CvtToScreen gives viewport-relative coords; ScrollYBy clamps).
    int vPage = dm->PhysicalToVirtualPage(win->flashcard.bgScrollPageNo, win->flashcard.bgScrollAnchor);
    if (!dm->ValidPageNo(vPage)) {
        logf("[fc][perf] prewarm bg-scroll tab=%p page=%d applied=0 reason=invalid-vpage\n", (void*)tab,
             win->flashcard.bgScrollPageNo);
        win->flashcard.bgScrollTab = nullptr;
        win->flashcard.bgScrollApplied = false;
        return;
    }
    // Switch the background tab's DisplayModel to the card's virtual page
    // (does NOT activate the tab — only mutates this tab's internal page state)
    dm->GoToPage(vPage, false); // addNavPoint=false: don't pollute nav history
    Rect screenRect = dm->CvtToScreen(vPage, win->flashcard.bgScrollAnchor);
    int dy = screenRect.y + screenRect.dy / 2 - dm->viewPort.dy / 2;
    if (dy != 0) {
        dm->ScrollYBy(dy, false);
    }
    win->flashcard.bgScrollTab = nullptr;
    win->flashcard.bgScrollApplied = true;
    logf("[fc][perf] prewarm bg-scroll tab=%p page=%d applied=1 dy=%d\n", (void*)tab, win->flashcard.bgScrollPageNo,
         dy);
}

static void FlashcardPrewarmEnsureWorker() {
    if (!gFcWarmLockInit) {
        InitializeCriticalSection(&gFcWarmLock);
        gFcWarmSignal = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        gFcWarmLockInit = true;
    }
    if (gFcWarmThread) {
        if (WaitForSingleObject(gFcWarmThread, 0) == WAIT_OBJECT_0) {
            CloseHandle(gFcWarmThread); // previous worker exited on its own
            gFcWarmThread = nullptr;
        } else {
            return;
        }
    }
    gFcWarmStop = false;
    gFcWarmThread = CreateThread(nullptr, 0, FlashcardPrewarmWorker, nullptr, 0, nullptr);
    if (!gFcWarmThread) {
        logf("[fc][perf] prewarm worker create FAILED - sync prefetch floor only\n");
    } else {
        logf("[fc][perf] prewarm worker started\n");
    }
}

static void FlashcardPrewarmShutdown() {
    if (!gFcWarmLockInit || !gFcWarmThread) {
        return;
    }
    FlashcardPrewarmInvalidate();
    EnterCriticalSection(&gFcWarmLock);
    gFcWarmStop = true;
    LeaveCriticalSection(&gFcWarmLock);
    SetEvent(gFcWarmSignal);
    if (WaitForSingleObject(gFcWarmThread, 500) == WAIT_TIMEOUT) {
        logf("[fc][perf] prewarm worker did not stop in 500ms - leaving it running\n");
        return; // never close the handle of a live thread
    }
    CloseHandle(gFcWarmThread);
    gFcWarmThread = nullptr;
    logf("[fc][perf] prewarm worker stopped\n");
}

// ===== Study Save Worker (Phase 4: move per-book JSON write off UI thread) =====
// Job: write the per-book study JSON (legacy sidecar) to disk.
// The worker does NOT touch the live tab->flashcard.studyDoc. The UI thread
// copies the states Vec and the resolved file path, and hands the snapshot to
// the worker. The profile write (ProfileDataUpdateStudyDoc) stays on the UI
// thread because ProfileData (gProfile) is not thread-safe (no locks).
// Ordering: coalesce per book path — keep only the newest snapshot for a given
// study file. Different books proceed in parallel.
// UI thread never blocks on the worker, EXCEPT at app exit where it joins with
// a bounded timeout (3s) so the last states are not lost.

struct FcSaveJob {
    // Snapshot of study states (copied from tab->flashcard.studyDoc.states on UI thread)
    Vec<FlashcardStudyDoc::StateEntry> states;
    // Resolved study file path (computed on UI thread via FlashcardStudyPath)
    Str path; // owned, freed with str::Free
    // Document display name (base name of PDF) and full path — needed by Config
    // window listing and sync/move detection. Resolved on UI thread.
    Str docName;
    Str docPath;
    int version = 1; // study doc version
    // For error handling: if write fails, we keep the dirty flag so next flush retries.
    // The UI thread sets this when enqueueing; worker clears on success.
    // Not used directly here but documented for the invariant.
    // Retry count for failed writes (bounded to 3 attempts).
    int retryCount = 0;
};

static CRITICAL_SECTION gFcSaveLock;
static bool gFcSaveLockInit = false;
static Vec<FcSaveJob> gFcSaveQueue;
static HANDLE gFcSaveThread = nullptr;
static HANDLE gFcSaveSignal = nullptr;  // auto-reset event: queue possibly non-empty
static bool gFcSaveStop = false;        // guarded by gFcSaveLock
static volatile LONG gFcSaveActive = 0; // jobs executing right now

// Forward declaration
static void FlashcardSaveEnsureWorker();

// Coalescing map: path -> index in gFcSaveQueue (newest snapshot per path).
// We use a simple linear search since the queue is small (one per dirty book).
// When enqueueing a job for a path that already has a pending job, we replace
// the old job's states with the new snapshot (newest wins) and free the old path.

static void FcSaveQueueInit() {
    if (!gFcSaveLockInit) {
        InitializeCriticalSection(&gFcSaveLock);
        gFcSaveSignal = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        gFcSaveLockInit = true;
    }
}

static void FcSaveJobFree(FcSaveJob& job) {
    if (!str::IsNull(job.path)) {
        str::Free(job.path);
        job.path = {};
    }
    if (!str::IsNull(job.docName)) {
        str::Free(job.docName);
        job.docName = {};
    }
    if (!str::IsNull(job.docPath)) {
        str::Free(job.docPath);
        job.docPath = {};
    }
    job.states.Clear();
}

static void FcSaveEnqueue(const Vec<FlashcardStudyDoc::StateEntry>& states, const char* path, Str docName, Str docPath,
                          int version) {
    FcSaveQueueInit();
    FlashcardSaveEnsureWorker(); // start worker thread lazily on first enqueue

    // Make a copy of the states (snapshot) and the path string
    FcSaveJob job;
    job.states = states; // Vec copy constructor does deep copy of elements
    job.path = str::Dup(path);
    job.docName = str::Dup(docName);
    job.docPath = str::Dup(docPath);
    job.version = version;

    EnterCriticalSection(&gFcSaveLock);

    // Coalesce: find existing job for the same path, replace its states
    int existingIdx = -1;
    for (int i = 0; i < len(gFcSaveQueue); i++) {
        if (!str::IsNull(gFcSaveQueue[i].path) && str::Eq(gFcSaveQueue[i].path, Str(path))) {
            existingIdx = i;
            break;
        }
    }

    if (existingIdx >= 0) {
        // Replace the old snapshot with the new one (newest wins)
        FcSaveJobFree(gFcSaveQueue[existingIdx]);
        gFcSaveQueue[existingIdx] = job;
        logf("[fc][perf] save worker: coalesced job for '%s' (queue len=%d)\n", Str(path), len(gFcSaveQueue));
    } else {
        gFcSaveQueue.Append(job);
        logf("[fc][perf] save worker: enqueued job for '%s' (queue len=%d)\n", Str(path), len(gFcSaveQueue));
    }

    LeaveCriticalSection(&gFcSaveLock);
    SetEvent(gFcSaveSignal);
}

// Write the per-book JSON to the .tmt container (canonical store) instead of
// the loose legacy file, which stays a frozen backup — never written.
// This runs on the worker thread. Returns true on success, false on failure.
// FIX (mirror s93 profile fix): the temp file must live OUTSIDE the
// synced data root (OS temp dir). A cloud sync (DriveFS) can truncate the
// .tmp on read-back; we verify length + content before committing.
static bool FcSaveWriteJob(FcSaveJob& job) {
    u64 t0 = GetTickCount64();
    // Use OS temp dir (outside any synced folder) for the temp file
    TempStr osTmpDir = GetTempDirTemp();
    if (!osTmpDir) {
        logf("[fc][perf] save worker ERROR: failed to get OS temp dir\n");
        return false;
    }
    WCHAR bodyTmpW[MAX_PATH]{};
    if (!GetTempFileNameW(CWStrTemp(ToWStrTemp(Str(osTmpDir))), L"fcst", 0, bodyTmpW)) {
        logf("[fc][perf] save worker ERROR: failed to create temp file in OS temp\n");
        return false;
    }
    TempStr bodyTmp = ToUtf8Temp(WStr(bodyTmpW));

    FILE* f = _wfopen(CWStrTemp(ToWStrTemp(Str(bodyTmp))), L"wb");
    if (!f) {
        logf("[fc][perf] save worker ERROR: failed to open '%s' for writing\n", Str(bodyTmp));
        return false;
    }

    bool ok = FlashcardStudyWriteJsonToFile(f, job.version, job.docName, job.docPath, job.states);

    fclose(f);

    if (!ok) {
        logf("[fc][perf] save worker ERROR: write failed for '%s'\n", Str(job.path));
        file::Delete(Str(bodyTmp));
        return false;
    }

    // the on-disk size of the local temp file (NOT a read-back) is the expected
    // length; a read-back that returns fewer bytes is a short read (synced-drive
    // behaviour) and must abort the save
    u64 expectedLen = 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(CWStrTemp(ToWStrTemp(Str(bodyTmp))), GetFileExInfoStandard, &fad)) {
        expectedLen = fad.nFileSizeLow;
    }
    Str jsonTemp = file::ReadFile(Str(bodyTmp));
    // an empty read-back (len == 0) must be treated as a FAILURE: log it loudly
    // and DO NOT write an empty entry (the previous good entry must stay)
    if (!jsonTemp.s || len(jsonTemp) == 0 || (expectedLen > 0 && (u64)len(jsonTemp) != expectedLen)) {
        logf(
            "[fc][perf] save worker ERROR: short/empty read-back of the temp study JSON (%d of %llu bytes) "
            "— ABORTING, keeping the old entry\n",
            jsonTemp.s ? len(jsonTemp) : -1, (unsigned long long)expectedLen);
        file::Delete(Str(bodyTmp));
        return false;
    }
    file::Delete(Str(bodyTmp));

    // entry name inside the container: study/<md5>.json
    TempStr baseName = path::GetBaseNameTemp(Str(job.path));
    TempStr entryName = fmt("study/%s", Str(baseName));
    bool wrote = sidecar::SidecarWrite(entryName.s, reinterpret_cast<const u8*>(jsonTemp.s), jsonTemp.len);
    if (!wrote) {
        logf("[fc][perf] save worker ERROR: container write failed for '%s'\n", Str(entryName));
        return false;
    }

    u64 t1 = GetTickCount64();
    logf("[fc][perf] save worker: wrote container entry '%s' %llu bytes in %llums ok=1\n", Str(entryName),
         (unsigned long long)jsonTemp.len, (unsigned long long)(t1 - t0));
    return true;
}

static DWORD WINAPI FlashcardSaveWorker(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        FcSaveJob job;
        bool haveJob = false;
        EnterCriticalSection(&gFcSaveLock);
        if (len(gFcSaveQueue) > 0) {
            job = gFcSaveQueue[0];
            gFcSaveQueue.RemoveAt(0);
            InterlockedIncrement(&gFcSaveActive);
            haveJob = true;
        } else if (gFcSaveStop) {
            LeaveCriticalSection(&gFcSaveLock);
            break;
        }
        LeaveCriticalSection(&gFcSaveLock);

        if (!haveJob) {
            WaitForSingleObject(gFcSaveSignal, 40);
            continue;
        }

        bool ok = FcSaveWriteJob(job);
        if (!ok) {
            // Retry logic: bounded attempts (max 3) with short backoff.
            // The job struct has a retryCount field; we re-enqueue the same job
            // if retries remain, otherwise log final failure and drop.
            if (job.retryCount < 3) {
                job.retryCount++;
                logf("[fc][perf] save worker: write FAILED for '%s' (attempt %d/3, retrying in 100ms)\n", Str(job.path),
                     job.retryCount);
                Sleep(100); // short backoff
                EnterCriticalSection(&gFcSaveLock);
                // Re-enqueue at front to retry immediately
                gFcSaveQueue.InsertAt(0, job);
                LeaveCriticalSection(&gFcSaveLock);
                InterlockedDecrement(&gFcSaveActive);
                continue; // retry loop
            } else {
                logf("[fc][perf] save worker: write FAILED for '%s' after 3 attempts (giving up)\n", Str(job.path));
            }
        } else {
            logf("[fc][perf] save worker: write succeeded for '%s'\n", Str(job.path));
        }

        FcSaveJobFree(job);
        InterlockedDecrement(&gFcSaveActive);
    }
    return 0;
}

static void FlashcardSaveEnsureWorker() {
    FcSaveQueueInit();
    if (gFcSaveThread) {
        if (WaitForSingleObject(gFcSaveThread, 0) == WAIT_OBJECT_0) {
            CloseHandle(gFcSaveThread); // previous worker exited on its own
            gFcSaveThread = nullptr;
        } else {
            return;
        }
    }
    gFcSaveStop = false;
    gFcSaveThread = CreateThread(nullptr, 0, FlashcardSaveWorker, nullptr, 0, nullptr);
    if (!gFcSaveThread) {
        logf("[fc][perf] save worker create FAILED - falling back to sync write\n");
    } else {
        logf("[fc][perf] save worker started\n");
    }
}

// Join the save worker at app exit with a bounded timeout (3s).
// Returns true if the worker stopped cleanly, false on timeout.
static bool FlashcardSaveWorkerJoinInternal() {
    if (!gFcSaveLockInit || !gFcSaveThread) {
        return true; // no worker to join
    }
    // Signal the worker to stop and drain the queue
    EnterCriticalSection(&gFcSaveLock);
    gFcSaveStop = true;
    LeaveCriticalSection(&gFcSaveLock);
    SetEvent(gFcSaveSignal); // wake up worker

    // Wait for the worker to finish current job, drain queue, and exit
    if (WaitForSingleObject(gFcSaveThread, 3000) == WAIT_TIMEOUT) {
        logf("[fc][perf] save worker did not stop in 3000ms - leaving it running\n");
        return false; // never close the handle of a live thread
    }
    CloseHandle(gFcSaveThread);
    gFcSaveThread = nullptr;
    logf("[fc][perf] save worker joined\n");
    return true;
}

// Non-static wrappers for Flashcard.cpp
void FlashcardStudySaveAsyncWorker(const Vec<FlashcardStudyDoc::StateEntry>& states, const char* resolvedPath,
                                   Str docName, Str docPath, int version) {
    FcSaveEnqueue(states, resolvedPath, docName, docPath, version);
}

bool FlashcardSaveWorkerJoinWorker() {
    return FlashcardSaveWorkerJoinInternal();
}

// Wait for the async save worker to finish all pending writes (bounded timeout).
// Returns true if all writes completed, false on timeout.
bool FlashcardWaitForSaveWorker() {
    u64 startTime = GetTickCount64();
    const u64 timeoutMs = 5000; // 5 seconds max wait

    while (true) {
        if (GetTickCount64() - startTime > timeoutMs) {
            return false;
        }
        bool queueEmpty = true;
        if (gFcSaveLockInit) {
            EnterCriticalSection(&gFcSaveLock);
            queueEmpty = (len(gFcSaveQueue) == 0);
            LeaveCriticalSection(&gFcSaveLock);
        }
        if (queueEmpty && gFcSaveActive == 0) {
            return true;
        }
        Sleep(50);
    }
}

static void FlashcardPrewarmEnqueue(MainWindow* win, int fromIdx) {
    auto& order = win->flashcard.studyOrder;
    if (fromIdx < 0 || fromIdx + 1 >= len(order)) {
        logf("[fc][perf] prewarm skipped: no next card (fromIdx=%d orderLen=%d)\n", fromIdx, len(order));
        return;
    }
    // idle gate: never enqueue while revealing / dragging / rendering paused
    if (win->flashcard.revealMode || win->mouseAction != MouseAction::None) {
        logf("[fc][perf] prewarm skipped: busy (reveal=%d mouseAction=%d)\n", (int)win->flashcard.revealMode,
             (int)win->mouseAction);
        return;
    }
    FlashcardPrewarmEnsureWorker();
    double ewma = win->flashcard.cardSwitchMsEwma;
    int n = FlashcardPrewarmBudget(win);
    if (n <= 0) {
        logf("[fc][perf] prewarm skipped: n=0 (budget=0 ewma=%.0f cap=%d)\n", ewma, FlashcardPrewarmTierCap());
        // still log the epoch line so the probe can confirm the mechanism fired
        logf("[fc][perf] prewarm epoch=%d n=0 ewma=%.0fms\n", (int)gFcWarmEpoch, ewma);
        return;
    }
    int n2 = n + 2; // d2 window: a couple of entries beyond d1
    logf("[fc][perf] prewarm epoch=%d n=%d ewma=%.0fms\n", (int)gFcWarmEpoch, n, ewma);
    int tileReqs = 0, nWarmed = 0;
    WindowTab* warmed[2] = {nullptr, nullptr};
    bool anyEnqueued = false; // slice A3: only mark prewarmed after a successful enqueue
    for (int i = fromIdx + 1; i < len(order) && i <= fromIdx + n2; i++) {
        bool isD1 = i <= fromIdx + n;
        FlashcardQueueEntry& e = order[i];
        if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
            continue;
        }
        DisplayModel* dm = e.tab->AsFixed();
        auto* engine = dm ? AsEngineMupdf(dm->GetEngine()) : nullptr;
        if (!engine) {
            continue;
        }
        bool sameTab = e.tab == win->CurrentTab();
        // d2 (beyond budget) = other tabs only; same-tab pages are covered
        // by the sync prefetch floor + d1
        if (!isD1 && sameTab) {
            continue;
        }
        if (!isD1) {
            bool known = false;
            for (int w = 0; w < nWarmed; w++) {
                if (warmed[w] == e.tab) {
                    known = true;
                }
            }
            if (!known) {
                if (nWarmed >= 2) {
                    continue; // cap: <=2 warm docs per batch
                }
                warmed[nWarmed++] = e.tab;
            }
        }
        Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
        FcWarmJob job;
        job.epoch = gFcWarmEpoch;
        job.tab = e.tab;
        job.dm = dm;
        job.engine = engine;
        job.pageNo = card.pageNo;
        int nExtra = len(card.extraPages);
        for (int k = 0; k < nExtra; k++) {
            job.extraPages.Append(card.extraPages[k].pageNo);
        }
        // Background scroll target (R1/R2): scroll the first upcoming card's tab
        // that lives in another tab to its page. Scanning forward from
        // fromIdx+1 finds the first other-tab card — this handles runs of
        // same-tab cards in the study order (typical multi-card decks).
        // The target is deterministic (study order is the source of truth).
        // The UI thread applies it later via FlashcardApplyPendingBgScroll
        // (never mutate dm from the worker).
        if (fromIdx + 1 < len(order)) {
            for (int j = fromIdx + 1; j < len(order); j++) {
                FlashcardQueueEntry& next = order[j];
                if (next.tab && next.tab != win->CurrentTab() && !win->flashcard.bgScrollTab) {
                    Flashcard& nextCard = next.tab->flashcard.cards[next.cardIdx];
                    DisplayModel* nextDm = next.tab->AsFixed();
                    job.wantBgScroll = true;
                    job.scrollYAtQueue = nextDm->yOffset();
                    win->flashcard.bgScrollTab = next.tab;
                    win->flashcard.bgScrollEpoch = gFcWarmEpoch;
                    win->flashcard.bgScrollPageNo = nextCard.pageNo;
                    win->flashcard.bgScrollAnchor = nextCard.bounds;
                    win->flashcard.bgScrollYAtQueue = nextDm->yOffset();
                    win->flashcard.bgScrollApplied = false;
                    logf("[fc][perf] prewarm bg-scroll queued for tab=%p page=%d (scan idx=%d)\n", (void*)next.tab,
                         nextCard.pageNo, j);
                    break; // first other-tab card wins
                }
            }
        } else if (!sameTab) {
            job.wantBgScroll = true;
            job.scrollYAtQueue = dm->yOffset();
            if (!win->flashcard.bgScrollTab) { // first other-tab card wins
                win->flashcard.bgScrollTab = e.tab;
                win->flashcard.bgScrollEpoch = gFcWarmEpoch;
                win->flashcard.bgScrollPageNo = card.pageNo;
                win->flashcard.bgScrollAnchor = card.bounds;
                win->flashcard.bgScrollYAtQueue = dm->yOffset();
                win->flashcard.bgScrollApplied = false;
            }
        }
        // Tile request (R5): same-tab d1 cards require PageVisibleNearby (their
        // page is in view). Other-tab cards also get a speculative tile —
        // RequestRenderingSpeculative attaches a valid renderFinishedCb
        // (RenderCache.cpp:714-715), so RenderCacheThread line 1116 does NOT
        // drop non-visible pages (drops only when NOT visible AND no callback).
        // Speculative tiles for background tabs are served after visible ones
        // (GetNextRequest prefers non-speculative). The render cache allows it
        // — do not hack around the visibility rule.
        if (tileReqs < 2) {
            int vPage = dm->PhysicalToVirtualPage(card.pageNo, card.bounds);
            if (dm->ValidPageNo(vPage)) {
                // slice A3: drop the requireNearby gate for same-tab d1 cards —
                // the speculative request carries a valid renderFinishedCb
                // (RenderCache.cpp) that protects the visible page, so we
                // no longer block the tile warm unless the page is nearby.
                bool requireNearby = false; // was (isD1 && sameTab)
                if (!requireNearby || dm->PageVisibleNearby(vPage)) {
                    job.wantTile = true;
                    job.vPage = vPage;
                    tileReqs++;
                }
            }
        }
        EnterCriticalSection(&gFcWarmLock);
        if (len(gFcWarmQueue) + gFcWarmActive >= 4) {
            LeaveCriticalSection(&gFcWarmLock);
            logf("[fc][perf] prewarm queue full (epoch=%d), job dropped\n", (int)gFcWarmEpoch);
            break;
        }
        gFcWarmQueue.Append(job);
        anyEnqueued = true; // slice A3: mark filled only after a successful enqueue
        LeaveCriticalSection(&gFcWarmLock);
        SetEvent(gFcWarmSignal);
    }
    if (anyEnqueued) {
        win->flashcard.prewarmFilledForIdx = fromIdx;
    }
}

// PA3: warm the BITMAP cache (not only the fz page info) for the cards that
// come next, so advancing is a blit instead of a first-touch tile render.
// Only the next two entries: RenderCache aborts in-flight renders whose page is
// not "visible nearby" (current page +-1), so a deeper prefetch would be thrown
// away, and MAX_PAGE_REQUESTS is 8 - flooding the queue would starve the page
// the user is actually looking at. Adjacent pages are usually already covered
// by predictive rendering (gPredictiveRender, +-1/+-2); this pays off for the
// multi-page jumps of a study session.
static void FlashcardPrefetchRenderUpcoming(MainWindow* win, int fromIdx) {
    if (!gRenderCache) {
        return;
    }
    auto& order = win->flashcard.studyOrder;
    int done = 0;
    for (int i = fromIdx + 1; i < len(order) && done < 2; i++) {
        FlashcardQueueEntry& e = order[i];
        if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
            continue;
        }
        DisplayModel* dm = e.tab->AsFixed();
        if (!dm) {
            continue;
        }
        Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
        int vPage = dm->PhysicalToVirtualPage(card.pageNo, card.bounds);
        if (!dm->ValidPageNo(vPage)) {
            continue;
        }
        float zoom = dm->GetZoomReal(vPage);
        if (zoom <= 0) {
            continue;
        }
        if (gRenderCache->Exists(dm, vPage, dm->GetRotation(), zoom)) {
            continue; // already blittable at this zoom
        }
        if (gRenderCache->IsRenderQueueFull()) {
            break;
        }
        // slice A2: request the REAL tile(s) so PaintTile finds the warmed bitmap
        gRenderCache->RequestRenderingSpeculativeTile(dm, vPage);
        done++;
    }
}

// FC prefetch (user request: "fila pré-carregada dos próximos cards"): parse
// the PAGES of the next study-queue cards so advancing never pays a
// first-touch fz_load_page on the UI thread. loadQuick=true = page dict +
// annotations only (no stext extraction, no render): sub-ms when the page is
// already cached, a few ms for a first-touch parse. Also warms cross-page
// cards' secondary pages (they scroll into view on reveal).
static void FlashcardPrefetchUpcoming(MainWindow* win, int fromIdx, int count) {
    auto& order = win->flashcard.studyOrder;
    if (fromIdx < 0) {
        return;
    }
    int end = fromIdx + count;
    if (end > len(order)) {
        end = len(order);
    }
    for (int i = fromIdx; i < end; i++) {
        FlashcardQueueEntry& e = order[i];
        if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
            continue;
        }
        DisplayModel* dm = e.tab->AsFixed();
        auto* engine = dm ? AsEngineMupdf(dm->GetEngine()) : nullptr;
        if (!engine) {
            continue;
        }
        Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
        u64 t0 = GetTickCount64();
        engine->GetFzPageInfo(card.pageNo, true);
        int nExtra = len(card.extraPages);
        for (int k = 0; k < nExtra; k++) {
            engine->GetFzPageInfo(card.extraPages[k].pageNo, true);
        }
        logf("[fc][perf] prefetch idx=%d card=%d page=%d extra=%d: %dms\n", i, e.cardIdx, card.pageNo, nExtra,
             (int)(GetTickCount64() - t0));
    }
    FlashcardPrefetchRenderUpcoming(win, fromIdx);
}

// Called after study-order settings changed (Order dialog), after the page
// filter changed (Filter dialog) or after the study scope toggled: rebuild
// the queue and restart from its first card (centered) when a session is
// active, so Next / advance / back stay coherent with the configuration
void FlashcardNavigateToEntry(MainWindow* win, const FlashcardQueueEntry& e, bool centerVertically);
void FlashcardApplyStudyOrder(MainWindow* win) {
    FlashcardPrewarmInvalidate(); // order/filter rebuild: stale queued jobs no-op
    if (win->flashcard.studyMode) {
        BuildFilteredStudyOrder(win);
        win->flashcard.revealMode = false;
        if (len(win->flashcard.studyOrder) > 0) {
            win->flashcard.currentCardIdx = 0;
            win->flashcard.studyTimeSec = 0.0f;
            win->flashcard.lastStudyTick = 0;
            FlashcardPrefetchUpcoming(win, 0, FlashcardPrefetchCount(win));
            FlashcardNavigateToEntry(win, win->flashcard.studyOrder[0], true);
            // Enqueue prewarm AFTER NavigateToEntry so win->CurrentTab() is the
            // card's tab — needed for correct sameTab vs other-tab classification
            // (R1: bg-scroll only for cards in other tabs).
            FlashcardPrewarmEnqueue(win, 0);
        } else {
            win->flashcard.currentCardIdx = -1;
            win->flashcard.studyTimeSec = 0.0f;
            win->flashcard.lastStudyTick = 0;
        }
        MainWindowRepaint(win);
    }
    FlashcardToolbarUpdateState(win);
}

// Navigate the view to a study queue entry. When the card belongs to another
// tab (global session), switch to that tab first (TabsSelect — synchronous);
// the entry's tab may have been closed or dragged to another window, in
// which case the jump is skipped (the caller's queue rebuild drops it).
// Under TC2 the display uses virtual pages, so route the physical card rect
// through PhysicalToVirtualForRect first. When centerVertically is set,
// scroll so the card sits in the middle of the viewport (instant).
// s64-R9p: body of FlashcardNavigateToEntry; the wrapper below times the
// switch and feeds the EWMA (adaptive prewarmer budget signal).
static void FlashcardNavigateToEntryInner(MainWindow* win, const FlashcardQueueEntry& e, bool centerVertically) {
    if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
        logf("[fc] NavigateToEntry - invalid entry (tab=%p cardIdx=%d)\n", (void*)e.tab, e.cardIdx);
        return;
    }
    if (win->CurrentTab() != e.tab) {
        int idx = FindTabIndex(win, e.tab);
        if (idx < 0) {
            logf("[fc] NavigateToEntry - entry tab no longer in this window, skipping\n");
            return;
        }
        logf("[fc] NavigateToEntry - global session: switching to tab %d ('%s')\n", idx, FlashcardTabLogName(e.tab));
        TabsSelect(win, idx);
    }
    DisplayModel* dm = e.tab->AsFixed();
    if (!dm) {
        return;
    }
    Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
    RectF vr;
    int vPage = dm->PhysicalToVirtualForRect(card.pageNo, card.bounds, &vr);
    if (!dm->ValidPageNo(vPage)) {
        return;
    }
    // PA3 measurement: a cached tile set means this advance is a blit; cached=0
    // means the page is about to pay a first-touch tile render.
    if (gRenderCache) {
        float zoomCached = dm->GetZoomReal(vPage);
        bool cached = zoomCached > 0 && gRenderCache->Exists(dm, vPage, dm->GetRotation(), zoomCached);
        logf("[fc][perf] navigate: card=%d page=%d (virtual %d) cached=%d\n", e.cardIdx, card.pageNo, vPage,
             (int)cached);
    }
    // CvtToScreen returns VIEWPORT-RELATIVE coords (it adds pageOnScreen,
    // which moves with the scroll). Same idiom as ScrollScreenToRect: compute
    // the delta from the current view and scroll by it (ScrollYBy clamps).
    // Switch to the card's virtual page first (GoToPage doesn't pollute nav
    // history with addNavPoint=false), then CvtToScreen only when the page is
    // laid out (pageInfo->zoomReal > 0): a non-displayed page has zoomReal == 0
    // and CvtToScreen would hit the getZoomSafe ReportIf in DEBUG builds.
    dm->GoToPage(vPage, false);
    PageInfo* cpi = dm->GetPageInfo(vPage);
    if (cpi && cpi->zoomReal > 0) {
        Rect screenRect = dm->CvtToScreen(vPage, vr);
        if (!centerVertically) {
            return;
        }
        int dy = screenRect.y + screenRect.dy / 2 - dm->viewPort.dy / 2;
        logf("[fc] NavigateToEntry - card %d '%s' vPage=%d screen=(%d,%d %dx%d) vpdy=%d dy=%d\n", e.cardIdx,
             FlashcardTabLogName(e.tab), vPage, screenRect.x, screenRect.y, screenRect.dx, screenRect.dy,
             dm->viewPort.dy, dy);
        if (dy != 0) {
            dm->ScrollYBy(dy, false);
        }
    }
}

void FlashcardNavigateToEntry(MainWindow* win, const FlashcardQueueEntry& e, bool centerVertically) {
    FlashcardNavigateToEntryInner(win, e, centerVertically);
}

// public wrapper for the Lista panel: navigate the CURRENT tab to one of its
// cards (tab switch is a no-op here — the list shows the current document)
void FlashcardNavigateToCardInCurrentTab(MainWindow* win, int cardIdx) {
    WindowTab* tab = win->CurrentTab();
    if (!tab) {
        return;
    }
    FlashcardQueueEntry e{tab, cardIdx};
    logf("[fc] Lista - navigating to card %d of '%s'\n", cardIdx, FlashcardTabLogName(tab));
    FlashcardNavigateToEntry(win, e, true);
}

// public helper: navigate to a specific card in a specific tab (used by
// cross-document Lista clicks). Handles tab switch + centering the card.
void FlashcardNavigateToCard(MainWindow* win, WindowTab* tab, int cardIdx) {
    if (!tab) {
        return;
    }
    // Verify the tab still belongs to this window
    int tabIdx = FindTabIndex(win, tab);
    if (tabIdx < 0) {
        logf("[fc] NavigateToCard - tab no longer in this window, skipping\n");
        return;
    }
    if (cardIdx < 0 || cardIdx >= len(tab->flashcard.cards)) {
        logf("[fc] NavigateToCard - invalid cardIdx %d for '%s'\n", cardIdx, FlashcardTabLogName(tab));
        return;
    }
    FlashcardQueueEntry e{tab, cardIdx};
    logf("[fc] NavigateToCard - card %d of '%s' (tab switch=%s)\n", cardIdx, FlashcardTabLogName(tab),
         win->CurrentTab() != tab ? StrL("yes") : StrL("no"));
    FlashcardNavigateToEntry(win, e, true);
}

// Forward declarations for deferred bookkeeping (Phase 1).
static void FlashcardRunDeferredBookkeeping(MainWindow* win);
void FlashcardFlushBookkeeping(MainWindow* win);

static void HandleFlashcardRate(MainWindow* win, int rating) {
    u64 tTotal0 = GetTickCount64();
    u64 t0, t1;
    int scanMs = 0, pruneMs = 0, saveMs = 0, statsMs = 0, toolbarMs = 0, sidebarMs = 0, navMs = 0, rerenderMs = 0;

    // Keypress->paint instrumentation: record rating start time and arm probe.
    win->flashcard.lastRateTick = GetTickCount64();
    win->flashcard.rateProbePending = true;

    int curIdx = win->flashcard.currentCardIdx;
    if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) {
        return; // defensive: no valid current card
    }
    FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
    if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
        return;
    }
    Flashcard& card = e.tab->flashcard.cards[e.cardIdx];

    // Phase 1: scan — state lookup (binary search), SM-2 update, state write-back.
    t0 = GetTickCount64();
    FlashcardStudyState state = {};
    int insertIdx = -1;
    int foundIdx = FlashcardStateFindIdx(e.tab->flashcard.studyDoc.states, card.key, &insertIdx);
    if (foundIdx >= 0) {
        state = e.tab->flashcard.studyDoc.states[foundIdx].state;
    }
    FlashcardSm2Update(state, rating, card.stars);

    // Relearn: rating 1 (Again) reinserts this card at the end of the session
    // queue so it is presented again (matching Anki's relearning behavior).
    if (rating == 1) {
        win->flashcard.studyOrder.Append(e);
        FlashcardPrewarmInvalidate();
    }

    // Save/update study state in the card's document (insert at sorted position)
    if (foundIdx >= 0) {
        e.tab->flashcard.studyDoc.states[foundIdx].state = state;
    } else {
        FlashcardStudyDoc::StateEntry entry;
        entry.key = card.key;
        entry.state = state;
        // Insert at the sorted position to maintain the invariant
        e.tab->flashcard.studyDoc.states.InsertAt(insertIdx >= 0 ? insertIdx : len(e.tab->flashcard.studyDoc.states),
                                                  entry);
    }
    // Verify the sorted invariant after insert/update (debug only)
    FlashcardStudyVerifySorted(e.tab->flashcard.studyDoc.states, "HandleFlashcardRate:insert");
    t1 = GetTickCount64();
    scanMs = (int)(t1 - t0);

    // Phase 2: prune — deferred. Remember the rated tab (owning tab of the card)
    // so the flush targets the right document. Suppress duplicates: two quick
    // ratings in the same tab produce one entry.
    win->flashcard.dirtyFlags |= MainWindow::kFcDirtyPrune;
    if (len(win->flashcard.pendingSaveTabs) == 0 ||
        win->flashcard.pendingSaveTabs[len(win->flashcard.pendingSaveTabs) - 1] != e.tab) {
        win->flashcard.pendingSaveTabs.Append(e.tab);
    }

    // Phase 3: save — deferred (same tab list as prune).
    win->flashcard.dirtyFlags |= MainWindow::kFcDirtySave;

    // Phase 4: stats — synchronous (in-memory, thresholded flush, not per-rating I/O).
    t0 = GetTickCount64();
    FlashcardStatsAddCard(e.tab);
    t1 = GetTickCount64();
    statsMs = (int)(t1 - t0);

    logf("[fc] HandleFlashcardRate - rated %d card %d of '%s'\n", rating, e.cardIdx, FlashcardTabLogName(e.tab));

    // Track the rated card for incremental sidebar update.
    // The card is at curIdx in studyOrder (before advance).
    win->flashcard.listaIncrementalCardIdx = curIdx;
    win->flashcard.listaIncrementalCardTab = e.tab;

    // Phase 5: toolbar — synchronous (cheap label update).
    t0 = GetTickCount64();
    FlashcardToolbarUpdateCount(win);
    t1 = GetTickCount64();
    toolbarMs = (int)(t1 - t0);

    // Phase 6: sidebar — deferred (set dirty flag).
    t0 = GetTickCount64();
    win->flashcard.dirtyFlags |= MainWindow::kFcDirtySidebar;
    t1 = GetTickCount64();
    sidebarMs = (int)(t1 - t0);

    // Advance to next card: it arrives masked (front / pre-reveal state) and
    // vertically centered in the viewport (switching tabs when the next card
    // lives in another document)
    win->flashcard.revealMode = false;
    FlashcardToolbarUpdateState(win);
    // Advance to next card: reset the per-card stats accumulator so the next
    // card gets its own 60s cap, and stop the timer when the session ends.
    win->flashcard.studyTimeSec = 0.0f;
    win->flashcard.lastStudyTick = 0;
    win->flashcard.currentCardIdx++;
    bool sessionEnded = false;
    if (win->flashcard.currentCardIdx >= len(win->flashcard.studyOrder)) {
        win->flashcard.studyMode = false;
        win->flashcard.currentCardIdx = -1;
        FlashcardStudyTimerStop(win);
        sessionEnded = true;
        // study ended -> autoscroll button enable state must be re-evaluated
        ToolbarUpdateStateForWindow(win, true);
        logf("[fc] HandleFlashcardRate - study session ended (all %d cards rated)\n", len(win->flashcard.studyOrder));
    } else {
        logf("[fc] HandleFlashcardRate - advancing to card %d/%d\n", win->flashcard.currentCardIdx + 1,
             len(win->flashcard.studyOrder));
        // Phase 7: nav — prefetch + navigate + prewarm (synchronous, critical path).
        t0 = GetTickCount64();
        // prefetch the upcoming cards BEFORE navigating (page-parse only) so
        // the jump itself is instant
        FlashcardPrefetchUpcoming(win, win->flashcard.currentCardIdx, FlashcardPrefetchCount(win));
        FlashcardNavigateToEntry(win, win->flashcard.studyOrder[win->flashcard.currentCardIdx], true);
        FlashcardPrewarmEnqueue(win, win->flashcard.currentCardIdx);
        t1 = GetTickCount64();
        navMs = (int)(t1 - t0);
    }

    // Phase 8: rerender — synchronous.
    t0 = GetTickCount64();
    MainWindowRepaint(win);
    t1 = GetTickCount64();
    rerenderMs = (int)(t1 - t0);

    // Total time.
    int totalMs = (int)(GetTickCount64() - tTotal0);

    // Log the per-phase timing (critical path only; deferred work logged separately).
    logf(
        "[fc][perf] rate: scan=%dms stats=%dms toolbar=%dms sidebarFlag=%dms nav=%dms rerender=%dms "
        "total=%dms cards=%d states=%d\n",
        scanMs, statsMs, toolbarMs, sidebarMs, navMs, rerenderMs, totalMs, len(e.tab->flashcard.cards),
        len(e.tab->flashcard.studyDoc.states));

    // TASK 2(c) / slice F4: EWMA measures the NAVIGATION cost (navMs from the
    // rate: log) rather than the whole rating duration. This keeps the adaptive
    // tile-prewarm budget reactive to the actual job cost (blit time) instead of
    // collapsing to n=1 because of a slow full-page render. Keep the 0.7/0.3
    // smoothing and the 2000 ms clamp.
    // No pathological feedback loop: EWMA feeds FlashcardPrewarmBudget (tile
    // prewarm gate only). The page-info PREFETCH has its own floor (count >= 1
    // via FlashcardPrefetchCount) and runs SYNCHRONOUSLY before Navigate, so it
    // is EWMA-independent. The tile prewarm only affects tile blit time, not
    // page parse. Bounded by: prefetch floor + 2000 ms clamp + tier cap (max 2).
    double ewmaDt = (double)navMs;
    if (ewmaDt > 2000.0) {
        ewmaDt = 2000.0;
    }
    win->flashcard.cardSwitchMsEwma = 0.7 * win->flashcard.cardSwitchMsEwma + 0.3 * ewmaDt;

    // If session ended, flush deferred work immediately.
    if (sessionEnded) {
        FlashcardFlushBookkeeping(win);
    }
}

// Run the deferred bookkeeping (prune -> save -> sidebar) for all tabs that
// have pending work. Logs its own timing line.
// Safe to call with no pending work (no-op). Handles tabs that no longer exist.
// The per-book JSON write is now async (worker thread). The UI thread:
// 1. Resolves the study file path (FlashcardStudyPath)
// 2. Copies the states vector (snapshot)
// 3. Enqueues to worker via FlashcardStudySaveAsync
// 4. Does the profile write (ProfileDataUpdateStudyDoc) on UI thread
// 5. Does the backup (FlashcardStudyMaybeBackup) on UI thread
// The 'save' timing in the log now measures only the snapshot+enqueue cost.
static void FlashcardRunDeferredBookkeeping(MainWindow* win) {
    if (!win || (win->flashcard.dirtyFlags == 0) || len(win->flashcard.pendingSaveTabs) == 0) {
        return;
    }
    u64 tDeferred0 = GetTickCount64();
    int totalPruneMs = 0, totalSaveMs = 0, sidebarMs = 0;
    int nTabs = 0;

    // Prune + Save: iterate remembered tabs, verify each is still in this window.
    for (int i = 0; i < len(win->flashcard.pendingSaveTabs); i++) {
        WindowTab* tab = win->flashcard.pendingSaveTabs[i];
        if (!tab || !tab->filePath) {
            continue;
        }
        // Verify the tab is still valid (exists in this window's tab list).
        bool tabValid = false;
        auto tabs = win->Tabs();
        for (WindowTab* t : tabs) {
            if (t == tab) {
                tabValid = true;
                break;
            }
        }
        if (!tabValid) {
            continue;
        }
        nTabs++;
        u64 t0 = GetTickCount64();
        if (win->flashcard.dirtyFlags & MainWindow::kFcDirtyPrune) {
            int pruned = FlashcardStudyPruneStates(tab->flashcard.studyDoc, tab->flashcard.cards);
            if (pruned > 0) {
                logf("[fc] DeferredPrune - pruned %d state(s) of deleted cards in '%s'\n", pruned,
                     FlashcardTabLogName(tab));
            }
        }
        u64 t1 = GetTickCount64();
        totalPruneMs += (int)(t1 - t0);

        if (win->flashcard.dirtyFlags & MainWindow::kFcDirtySave) {
            t0 = GetTickCount64();
            // Resolve path on UI thread (reads gGlobalPrefs->flashcardStudyDir)
            TempStr resolvedPath = FlashcardStudyPath(tab->filePath.s);
            if (resolvedPath) {
                // Snapshot the states vector (deep copy)
                Vec<FlashcardStudyDoc::StateEntry> statesSnapshot = tab->flashcard.studyDoc.states;
                // Resolve docName (base name) and docPath (full path) for the JSON
                Str docName = path::GetBaseNameTemp(tab->filePath);
                Str docPath = tab->filePath;
                // Enqueue to worker (async per-book JSON write)
                FlashcardStudySaveAsync(statesSnapshot, resolvedPath.s, docName, docPath,
                                        tab->flashcard.studyDoc.version);
            }
            // Profile write stays on UI thread (ProfileData is not thread-safe)
            ProfileDataUpdateStudyDoc(tab->filePath.s, tab->flashcard.studyDoc);
            // Backup on UI thread (periodic, stamp-guarded)
            FlashcardStudyMaybeBackup();
            t1 = GetTickCount64();
            totalSaveMs += (int)(t1 - t0);
        }
    }

    // Sidebar: try incremental update first; fall back to full rebuild if preconditions fail.
    u64 tSidebar0 = GetTickCount64();
    if (win->flashcard.dirtyFlags & MainWindow::kFcDirtySidebar) {
        bool incrementalDone = false;
        // Only attempt incremental if we have a valid tracked card
        if (win->flashcard.listaIncrementalCardIdx >= 0 && win->flashcard.listaIncrementalCardTab) {
            incrementalDone = FlashcardSidebarUpdateIncremental(win, win->flashcard.listaIncrementalCardIdx,
                                                                win->flashcard.listaIncrementalCardTab);
        }
        if (!incrementalDone) {
            logf("[fc][perf] sidebar: falling back to full rebuild\n");
            FlashcardSidebarPopulate(win);
        }
        // Clear the incremental tracking after use (whether incremental or full rebuild)
        win->flashcard.listaIncrementalCardIdx = -1;
        win->flashcard.listaIncrementalCardTab = nullptr;
    }
    u64 tSidebar1 = GetTickCount64();
    sidebarMs = (int)(tSidebar1 - tSidebar0);

    int totalDeferredMs = (int)(GetTickCount64() - tDeferred0);
    logf("[fc][perf] deferred: prune=%dms save=%dms sidebar=%dms tabs=%d total=%dms\n", totalPruneMs, totalSaveMs,
         sidebarMs, nTabs, totalDeferredMs);

    win->flashcard.pendingSaveTabs.Reset();
    win->flashcard.dirtyFlags = 0;
    win->flashcard.lastBookkeepingTick = GetTickCount64();
}

// Public flush: runs deferred work immediately and clears all flags (prune + save + sidebar).
// Idempotent: calling twice with no new ratings does nothing.
void FlashcardFlushBookkeeping(MainWindow* win) {
    if (!win || win->flashcard.dirtyFlags == 0) {
        return;
    }
    FlashcardRunDeferredBookkeeping(win);
}

// Flush ONLY the save part (kFcDirtySave) without pruning and without clearing kFcDirtyPrune.
// Used when we need to persist pending study states BEFORE a user-cancellable prompt
// (e.g., the "Save changes?" dialog in CloseTab). If the user cancels, the prune
// flag remains set so the states of potentially-deleted cards survive the cancellation.
// The full flush (prune + save + sidebar) runs later when the prompt succeeds.
// The per-book JSON write is now async (worker thread).
void FlashcardFlushBookkeepingSaveOnly(MainWindow* win) {
    if (!win || (win->flashcard.dirtyFlags & MainWindow::kFcDirtySave) == 0) {
        return;
    }
    if (len(win->flashcard.pendingSaveTabs) == 0) {
        // No pending tabs to save, just clear the save flag
        win->flashcard.dirtyFlags &= ~MainWindow::kFcDirtySave;
        return;
    }

    u64 tSave0 = GetTickCount64();
    int totalSaveMs = 0;
    int nTabs = 0;

    // Save only: iterate remembered tabs, verify each is still in this window.
    for (int i = 0; i < len(win->flashcard.pendingSaveTabs); i++) {
        WindowTab* tab = win->flashcard.pendingSaveTabs[i];
        if (!tab || !tab->filePath) {
            continue;
        }
        // Verify the tab is still valid (exists in this window's tab list).
        bool tabValid = false;
        auto tabs = win->Tabs();
        for (WindowTab* t : tabs) {
            if (t == tab) {
                tabValid = true;
                break;
            }
        }
        if (!tabValid) {
            continue;
        }
        nTabs++;
        u64 t0 = GetTickCount64();
        // Resolve path on UI thread
        TempStr resolvedPath = FlashcardStudyPath(tab->filePath.s);
        if (resolvedPath) {
            // Snapshot the states vector (deep copy)
            Vec<FlashcardStudyDoc::StateEntry> statesSnapshot = tab->flashcard.studyDoc.states;
            // Resolve docName (base name) and docPath (full path) for the JSON
            Str docName = path::GetBaseNameTemp(tab->filePath);
            Str docPath = tab->filePath;
            // Enqueue to worker (async per-book JSON write)
            FlashcardStudySaveAsync(statesSnapshot, resolvedPath.s, docName, docPath, tab->flashcard.studyDoc.version);
        }
        // Profile write stays on UI thread (ProfileData is not thread-safe)
        ProfileDataUpdateStudyDoc(tab->filePath.s, tab->flashcard.studyDoc);
        // Backup on UI thread
        FlashcardStudyMaybeBackup();
        u64 t1 = GetTickCount64();
        totalSaveMs += (int)(t1 - t0);
    }

    // Clear ONLY the save flag; keep prune and sidebar flags intact.
    win->flashcard.dirtyFlags &= ~MainWindow::kFcDirtySave;
    win->flashcard.lastBookkeepingTick = GetTickCount64();

    if (nTabs > 0) {
        logf("[fc][perf] deferred-save-only: save=%dms tabs=%d\n", totalSaveMs, nTabs);
    }
}

// Stop the active study session (queue, index, modes) — per-tab caches
// (cards/states/filter) are kept: they belong to the documents.
void FlashcardStopSession(MainWindow* win) {
    FlashcardFlushBookkeeping(win);
    FlashcardPrewarmInvalidate();
    FlashcardPrewarmShutdown();
    win->flashcard.studyMode = false;
    win->flashcard.revealMode = false;
    win->flashcard.currentCardIdx = -1;
    win->flashcard.studyTimeSec = 0;
    win->flashcard.lastStudyTick = 0;
    win->flashcard.studyOrder.Reset();
    FlashcardStudyTimerStop(win);
}

// Called from LoadModelIntoTab: after a tab switch, refresh flashcard state —
// lazy-load the new tab's cards if flashcard mode is on (fixes masks from the
// previous book being painted over the new document) and refresh count/list.
void FlashcardOnTabChanged(MainWindow* win) {
    FlashcardFlushBookkeeping(win); // flush pending saves from the previous tab
    FlashcardPrewarmInvalidate();   // tab switch / doc reload: drop stale warm jobs
    // Clear Lista-selected active card on tab switch (spec: cleared on tab change)
    win->flashcard.activeListCardIdx = -1;
    win->flashcard.activeListCardTab = nullptr;

    if (!win->flashcard.on) {
        return;
    }
    WindowTab* tab = win->CurrentTab();
    if (tab && FlashcardEnsureTabCards(tab)) {
        logf("[fc] OnTabChanged - '%s': cards ready (%d cards)\n", FlashcardTabLogName(tab), len(tab->flashcard.cards));
    } else if (tab) {
        logf("[fc] OnTabChanged - '%s': skipped (not a loaded PDF)\n", FlashcardTabLogName(tab));
    } else {
        logf("[fc] OnTabChanged - no current tab\n");
    }
    FlashcardToolbarUpdateCount(win);
    FlashcardToolbarUpdateState(win);
    FlashcardSidebarPopulate(win);
}

// Handle flashcard-related commands. Called from the main command dispatch;
// returns true if the command was handled.
bool HandleCommandFlashcard(MainWindow* win, int cmd) {
    switch (cmd) {
        case CmdFlashcardToggle: {
            logf("[fc] CmdFlashcardToggle - toggling flashcard mode\n");
            win->flashcard.on = !win->flashcard.on;
            // StrL only takes literals: wrap each branch separately, else the
            // ternary inside the macro computes the length from the wrong type
            logf("[fc] CmdFlashcardToggle - mode %s\n", win->flashcard.on ? StrL("ON") : StrL("OFF"));
            if (win->flashcard.on) {
                FlashcardToolbarCreate(win);
                RelayoutFrame(win, true, -1);
                // arch tools stay as they are: the toolbars are mutually
                // exclusive through DISABLED buttons / blocked commands (user
                // request - "inativar" beats auto-closing the other toolbar)
                // Lazy-load the current tab's cards + study states
                WindowTab* tab = win->CurrentTab();
                if (tab) {
                    FlashcardEnsureTabCards(tab);
                    FlashcardToolbarUpdateCount(win);
                }
            } else {
                FlashcardToolbarDestroy(win);
                // sidebar is owned by flashcard mode: destroy it too, or it
                // stays floating with a stale list (FC-R3)
                FlashcardSidebarDestroy(win);
                RelayoutFrame(win, true, -1);
                FlashcardStopSession(win);
                logf("[fc] CmdFlashcardToggle - flashcard OFF, session cleared (per-tab caches kept)\n");
            }
            MainWindowRepaint(win);
            ToolbarUpdateStateForWindow(win, true);
            return true;
        }
        case CmdFlashcardAdd: {
            logf("[fc] CmdFlashcardAdd - adding flashcard from selection\n");
            WindowTab* tab = win->CurrentTab();
            if (!tab) return true;
            DisplayModel* dm = tab->AsFixed();
            if (!dm) return true;
            EngineBase* engine = dm->GetEngine();
            if (!engine || !EngineSupportsAnnotations(engine)) return true;

            // Use Ctrl+Alt accumulated rectangles if available; otherwise use current selection
            Vec<SelectionOnPage>* s = nullptr;
            bool usingAccum = false;
            if (win->selection.ctrlAltAccum && len(*win->selection.ctrlAltAccum) > 0) {
                s = win->selection.ctrlAltAccum;
                usingAccum = true;
                logf("[fc] CmdFlashcardAdd - using %d accumulated rectangles\n", len(*s));
            } else if (win->selection.showSelection && tab->selectionOnPage) {
                s = tab->selectionOnPage;
            } else {
                logf("[fc] CmdFlashcardAdd - ERROR: no selection or accumulation\n");
                return true;
            }

            // Cloze is positional: the highlight rect is the mask over existing
            // PDF text. No duplicated content is stored in the annotation
            // (content empty). Creation lives in FlashcardCreateHighlightAnnot
            // (shared with the import merge).

            // Collect pages from selection/accumulation
            Vec<int> pageNos;
            for (auto& sel : *s) {
                if (!dm->ValidPageNo(sel.pageNo)) continue;
                AddUniquePageNo(pageNos, sel.pageNo);
            }

            if (FlashcardSelectionIsDuplicate(tab, s, pageNos)) {
                logf("[fc] CmdFlashcardAdd - duplicate selection, not creating a flashcard\n");
                ShowTemporaryNotification(win->hwndCanvas, StrL("Already a flashcard"), 2200);
                return true;
            }

            Annotation* annot = nullptr;
            // Cross-page cloze: one highlight per page, but every page of the
            // same selection shares a group token (hashed from the first page's
            // first mask rect) so the loader re-groups them into ONE card that
            // masks all pages at once. Single-page selection: token 0.
            u64 groupToken = 0;
            if (len(pageNos) > 1) {
                int firstPage = pageNos[0];
                for (auto pageNo : pageNos) {
                    if (pageNo < firstPage) firstPage = pageNo;
                }
                Vec<RectF> firstRects;
                for (auto& sel : *s) {
                    if (sel.pageNo == firstPage) firstRects.Append(sel.rect);
                }
                groupToken = FlashcardGroupToken(firstPage, firstRects);
            }
            for (auto pageNo : pageNos) {
                Vec<RectF> rects;
                for (auto& sel : *s) {
                    if (pageNo != sel.pageNo) continue;
                    rects.Append(sel.rect);
                }
                annot = FlashcardCreateHighlightAnnot(engine, pageNo, rects, groupToken, 2);
            }

            if (annot) {
                FlashcardPrewarmInvalidate(); // annot add: cards reload, warm jobs stale
                if (groupToken) {
                    logf("[fc] cross-page cloze: group token %08X spans %d page(s)\n", (u32)groupToken, len(pageNos));
                }
                // Clear the Ctrl+Alt accumulation after successfully creating the flashcard
                if (usingAccum) {
                    delete win->selection.ctrlAltAccum;
                    win->selection.ctrlAltAccum = nullptr;
                }
                DeleteOldSelectionInfo(win, true);
                // Reload cards so count/order reflect the new cloze immediately
                tab->flashcard.cards = FlashcardLoadFromDocument(AsEngineMupdf(engine));
                tab->flashcard.cardsLoaded = true;
                FlashcardBuildPageIndex(tab->flashcard);
                if (tab->filePath) {
                    tab->flashcard.studyDoc = FlashcardStudyLoad(tab->filePath.s);
                }
                FlashcardActiveListClearIfTab(win, tab);
                MainWindowRepaint(win);
                ToolbarUpdateStateForWindow(win, true);
                FlashcardToolbarUpdateCount(win);
                // keep an open sidebar's list in sync with the new card (FC-M2)
                FlashcardSidebarPopulate(win);
                logf("[fc] Cloze card added (positional mask, no duplicated content), %d page(s) covered\n",
                     len(pageNos));
            }
            return true;
        }
        case CmdFlashcardStudy: {
            // Bidirectional block: with Lista open, Study CANNOT be activated
            if (win->flashcard.hwndListaBox && win->uiState.fcListVisible) {
                logf("[fc] CmdFlashcardStudy - blocked: Lista panel is open\n");
                return true;
            }
            logf("[fc] CmdFlashcardStudy - toggling study mode\n");
            win->flashcard.studyMode = !win->flashcard.studyMode;
            win->flashcard.revealMode = false;
            win->flashcard.currentCardIdx = -1;
            win->flashcard.studyTimeSec = 0;
            win->flashcard.lastStudyTick = 0;
            if (win->flashcard.studyMode) {
                // study mode is incompatible with auto-scroll: stop it if
                // running (calling AutoScrollToggle blindly would start a
                // stopped autoscroll, so guard on the running state)
                if (win->autoScroll.active) {
                    AutoScrollToggle(win);
                }
                FlashcardPrewarmInvalidate(); // session (re)start: drop stale warm jobs
                FlashcardPrewarmEnsureWorker();
                if (gGlobalPrefs->flashcardPreloadSessionBooks) {
                    logf(
                        "[fc][perf] flashcardPreloadSessionBooks=on: lazy-tab background load not implemented - lazy "
                        "books load on first visit\n");
                }
                // Build filtered study order (respects scope + per-tab filters)
                BuildFilteredStudyOrder(win);
                // Navigate to first card: masked (front state), vertically centered
                if (len(win->flashcard.studyOrder) > 0) {
                    win->flashcard.currentCardIdx = 0;
                    FlashcardPrefetchUpcoming(win, 0, FlashcardPrefetchCount(win));
                    FlashcardNavigateToEntry(win, win->flashcard.studyOrder[0], true);
                    // Enqueue prewarm AFTER NavigateToEntry so win->CurrentTab() is
                    // the card's tab — needed for correct sameTab vs other-tab
                    // classification (R1: bg-scroll only for cards in other tabs).
                    FlashcardPrewarmEnqueue(win, 0);
                }
                FlashcardStudyTimerStart(win);
            } else {
                logf("[fc] CmdFlashcardStudy - study OFF\n");
                FlashcardFlushBookkeeping(win);
                FlashcardPrewarmInvalidate();
                FlashcardPrewarmShutdown();
                FlashcardStudyTimerStop(win);
            }
            FlashcardToolbarUpdateState(win);
            // refresh the MAIN toolbar so the autoscroll button enable state
            // (CmdAutoScrollToggle -> win->flashcard.studyMode) takes effect
            ToolbarUpdateStateForWindow(win, true);
            MainWindowRepaint(win);
            return true;
        }
        case CmdFlashcardFocus: {
            logf("[fc] CmdFlashcardFocus - recentering active card\n");
            if (!win->flashcard.studyMode) {
                logf("[fc] CmdFlashcardFocus - no study session active\n");
                return true;
            }
            int curIdx = win->flashcard.currentCardIdx;
            if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) {
                logf("[fc] CmdFlashcardFocus - no valid current card\n");
                return true;
            }
            FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
            if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
                logf("[fc] CmdFlashcardFocus - invalid queue entry\n");
                return true;
            }
            // Switch to the card's tab if needed (same as Navigate path)
            if (win->CurrentTab() != e.tab) {
                int idx = FindTabIndex(win, e.tab);
                if (idx < 0) {
                    logf("[fc] CmdFlashcardFocus - entry tab no longer in this window\n");
                    return true;
                }
                logf("[fc] CmdFlashcardFocus - switching to tab %d\n", idx);
                TabsSelect(win, idx);
            }
            DisplayModel* dm = e.tab->AsFixed();
            if (!dm) {
                return true;
            }
            Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
            RectF vr;
            int vPage = dm->PhysicalToVirtualForRect(card.pageNo, card.bounds, &vr);
            if (!dm->ValidPageNo(vPage)) {
                return true;
            }
            Rect screenRect = dm->CvtToScreen(vPage, vr);
            int dy = screenRect.y + screenRect.dy / 2 - dm->viewPort.dy / 2;
            if (dy != 0) {
                dm->ScrollYBy(dy, false);
                logf("[fc] CmdFlashcardFocus - centered card %d dy=%d\n", curIdx, dy);
            } else {
                logf("[fc] CmdFlashcardFocus - card %d already centered\n", curIdx);
            }
            MainWindowRepaint(win);
            return true;
        }
        case CmdFlashcardReveal: {
            logf("[fc] CmdFlashcardReveal - revealing answer for card %d\n", win->flashcard.currentCardIdx);
            if (win->flashcard.studyMode && !win->flashcard.revealMode) {
                win->flashcard.revealMode = true;
                FlashcardToolbarUpdateState(win);
                MainWindowRepaint(win);
            }
            return true;
        }
        case CmdFlashcardRate1: {
            logf("[fc] CmdFlashcardRate1 (Again) - card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            HandleFlashcardRate(win, 1);
            return true;
        }
        case CmdFlashcardRate2: {
            logf("[fc] CmdFlashcardRate2 (Hard) - card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            HandleFlashcardRate(win, 2);
            return true;
        }
        case CmdFlashcardRate3: {
            logf("[fc] CmdFlashcardRate3 (Good) - card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            HandleFlashcardRate(win, 3);
            return true;
        }
        case CmdFlashcardRate4: {
            logf("[fc] CmdFlashcardRate4 (Easy) - card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            HandleFlashcardRate(win, 4);
            return true;
        }
        case CmdFlashcardStars0: {
            logf("[fc] CmdFlashcardStars0 - setting level 0 on card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            {
                int curIdx = win->flashcard.currentCardIdx;
                if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) return true;
                FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
                if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) return true;
                Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
                EngineBase* engine = e.tab->GetEngine();
                EngineMupdf* mupdfEngine = AsEngineMupdf(engine);
                if (mupdfEngine) {
                    FlashcardSetCardStars(mupdfEngine, card, 0);
                }
                FlashcardSidebarPopulate(win);
                FlashcardToolbarUpdateState(win);
                MainWindowRepaint(win);
            }
            return true;
        }
        case CmdFlashcardStars1: {
            logf("[fc] CmdFlashcardStars1 - setting level 1 on card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            {
                int curIdx = win->flashcard.currentCardIdx;
                if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) return true;
                FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
                if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) return true;
                Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
                EngineBase* engine = e.tab->GetEngine();
                EngineMupdf* mupdfEngine = AsEngineMupdf(engine);
                if (mupdfEngine) {
                    FlashcardSetCardStars(mupdfEngine, card, 1);
                }
                FlashcardSidebarPopulate(win);
                FlashcardToolbarUpdateState(win);
                MainWindowRepaint(win);
            }
            return true;
        }
        case CmdFlashcardStars2: {
            logf("[fc] CmdFlashcardStars2 - setting level 2 on card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            {
                int curIdx = win->flashcard.currentCardIdx;
                if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) return true;
                FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
                if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) return true;
                Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
                EngineBase* engine = e.tab->GetEngine();
                EngineMupdf* mupdfEngine = AsEngineMupdf(engine);
                if (mupdfEngine) {
                    FlashcardSetCardStars(mupdfEngine, card, 2);
                }
                FlashcardSidebarPopulate(win);
                FlashcardToolbarUpdateState(win);
                MainWindowRepaint(win);
            }
            return true;
        }
        case CmdFlashcardStars3: {
            logf("[fc] CmdFlashcardStars3 - setting level 3 on card %d\n", win->flashcard.currentCardIdx);
            if (!win->flashcard.studyMode || win->flashcard.currentCardIdx < 0) return true;
            {
                int curIdx = win->flashcard.currentCardIdx;
                if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) return true;
                FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
                if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) return true;
                Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
                EngineBase* engine = e.tab->GetEngine();
                EngineMupdf* mupdfEngine = AsEngineMupdf(engine);
                if (mupdfEngine) {
                    FlashcardSetCardStars(mupdfEngine, card, 3);
                }
                FlashcardSidebarPopulate(win);
                FlashcardToolbarUpdateState(win);
                MainWindowRepaint(win);
            }
            return true;
        }
        case CmdFlashcardBack: {
            logf("[fc] CmdFlashcardBack - going back\n");
            if (win->flashcard.studyMode && win->flashcard.currentCardIdx > 0) {
                // Post-reveal back: the card arrives REVEALED (the answer was
                // already seen) and the scroll position is KEPT — no
                // auto-centering on the way back (still switches tabs when the
                // previous card lives in another document)
                win->flashcard.currentCardIdx--;
                win->flashcard.revealMode = true;
                FlashcardNavigateToEntry(win, win->flashcard.studyOrder[win->flashcard.currentCardIdx], false);
                FlashcardToolbarUpdateState(win);
                MainWindowRepaint(win);
            } else {
                logf("[fc] CmdFlashcardBack - no previous card\n");
            }
            return true;
        }
        case CmdFlashcardNext: {
            logf("[fc] CmdFlashcardNext - skipping to next card\n");
            if (!win->flashcard.studyMode) {
                return true;
            }
            int next = win->flashcard.currentCardIdx + 1;
            if (next >= len(win->flashcard.studyOrder)) {
                logf("[fc] CmdFlashcardNext - no next card\n");
                return true;
            }
            // skip WITHOUT revealing or rating: the next card arrives masked
            // (front state), vertically centered; no SM-2 update, no save
            win->flashcard.currentCardIdx = next;
            win->flashcard.studyTimeSec = 0.0f;
            win->flashcard.lastStudyTick = 0;
            win->flashcard.revealMode = false;
            FlashcardToolbarUpdateState(win);
            FlashcardNavigateToEntry(win, win->flashcard.studyOrder[next], true);
            FlashcardPrewarmEnqueue(win, next);
            MainWindowRepaint(win);
            return true;
        }
        case CmdFlashcardDeleteActive: {
            logf("[fc] CmdFlashcardDeleteActive - deleting active card\n");
            // LIST path (priority when Lista is accessible: studyMode is off)
            WindowTab* targetTab = nullptr;
            int targetCardIdx = -1;
            bool fromList = false;
            WindowTab* listTab = win->flashcard.activeListCardTab;
            if (listTab == win->CurrentTab() && win->flashcard.activeListCardIdx >= 0 &&
                win->flashcard.activeListCardIdx < len(listTab->flashcard.cards)) {
                targetTab = listTab;
                targetCardIdx = win->flashcard.activeListCardIdx;
                fromList = true;
            }
            if (fromList) {
                logf("[fc] CmdFlashcardDeleteActive - deleting from Lista (cardIdx=%d)\n", targetCardIdx);
                Flashcard& card = targetTab->flashcard.cards[targetCardIdx];
                FlashcardDeleteCardAnnotations(targetTab, card);
                // Shared refresh: reload cards, repopulate Lista, clear active selection
                FlashcardPrewarmInvalidate();
                FlashcardRefreshAfterDelete(win, targetTab);
                // SM-2 prune + persist (same as study path) — AFTER reload so deleted card's key is absent
                if (targetTab->filePath) {
                    int pruned = FlashcardStudyPruneStates(targetTab->flashcard.studyDoc, targetTab->flashcard.cards);
                    if (pruned > 0) {
                        logf("[fc] CmdFlashcardDeleteActive - pruned %d state(s) of deleted cards in '%s'\n", pruned,
                             FlashcardTabLogName(targetTab));
                    }
                    FlashcardStudySave(targetTab->filePath.s, targetTab->flashcard.studyDoc);
                }
                FlashcardToolbarUpdateState(win);
                MainWindowRepaint(win);
                return true;
            }
            // STUDY path (original behavior, unchanged)
            if (!win->flashcard.studyMode) {
                return true;
            }
            int curIdx = win->flashcard.currentCardIdx;
            if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) {
                return true;
            }
            FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
            if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
                logf("[fc] CmdFlashcardDeleteActive - invalid queue entry (tab=%p cardIdx=%d)\n", (void*)e.tab,
                     e.cardIdx);
                return true;
            }
            DisplayModel* dm = e.tab->AsFixed();
            if (!dm) {
                return true;
            }
            EngineBase* engine = dm->GetEngine();
            if (!engine || !EngineSupportsAnnotations(engine)) {
                return true;
            }
            Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
            int deletedIdx = e.cardIdx;
            // capture the page list before the cards vec is reloaded below
            Vec<int> pages;
            pages.Append(card.pageNo);
            for (const FlashcardPageGroup& g : card.extraPages) {
                pages.Append(g.pageNo);
            }

            // collect the card's flashcard annotations on the primary page and
            // every extraPage (cross-page group deleted as a unit)
            Vec<Annotation*> toDelete;
            for (int pageNo : pages) {
                Vec<Annotation*> annots;
                if (!EngineGetPageAnnotations(engine, pageNo, annots)) {
                    continue;
                }
                for (Annotation* a : annots) {
                    if (!a) {
                        continue;
                    }
                    Str author = Author(a);
                    if (!str::StartsWith(author, StrL("TumatraPDF-Flashcard"))) {
                        continue;
                    }
                    if (!FlashcardCardPageBoundsMatch(card, pageNo, a->bounds)) {
                        continue;
                    }
                    toDelete.Append(a);
                }
            }
            logf("[fc] CmdFlashcardDeleteActive - removing %d annotation(s) of card %d ('%s')\n", len(toDelete),
                 deletedIdx, FlashcardTabLogName(e.tab));
            for (Annotation* a : toDelete) {
                DeleteAnnotationAndUpdateUI(e.tab, a);
            }

            // Shared refresh: reload cards, repopulate Lista, clear active selection
            FlashcardPrewarmInvalidate();
            FlashcardRefreshAfterDelete(win, e.tab);

            // prune SM-2 states of cards that no longer exist (the deleted
            // card's key is gone from the reloaded vec) and persist, like the
            // rate flow does
            if (e.tab->filePath) {
                int pruned = FlashcardStudyPruneStates(e.tab->flashcard.studyDoc, e.tab->flashcard.cards);
                if (pruned > 0) {
                    logf("[fc] CmdFlashcardDeleteActive - pruned %d state(s) of deleted cards in '%s'\n", pruned,
                         FlashcardTabLogName(e.tab));
                }
                FlashcardStudySave(e.tab->filePath.s, e.tab->flashcard.studyDoc);
            }

            // the cards vec shifted by one: drop every queued entry of the
            // deleted card (the current one + any relearn re-appends) and
            // shift down every later entry of this tab. Entries removed
            // before the current position move the "next" entry up, so
            // account for them.
            int removedBefore = 0;
            for (int i = len(win->flashcard.studyOrder) - 1; i >= 0; i--) {
                const FlashcardQueueEntry& ent = win->flashcard.studyOrder[i];
                if (ent.tab == e.tab && ent.cardIdx == deletedIdx) {
                    win->flashcard.studyOrder.RemoveAt(i);
                    if (i < curIdx) {
                        removedBefore++;
                    }
                }
            }
            curIdx -= removedBefore;
            for (FlashcardQueueEntry& ent : win->flashcard.studyOrder) {
                if (ent.tab == e.tab && ent.cardIdx > deletedIdx) {
                    ent.cardIdx--;
                }
            }

            FlashcardToolbarUpdateCount(win);
            // the Lista panel's rows changed (card gone, indices shifted) -
            // use deferred path with dirty flag; full rebuild on flush.
            win->flashcard.dirtyFlags |= MainWindow::kFcDirtySidebar;
            // Deletion shifts all subsequent indices: mark as full rebuild needed
            // by not setting listaIncrementalCardIdx (stays -1).

            // same tail as HandleFlashcardRate: reset reveal/study time and
            // advance to the entry now at curIdx, or end the session
            win->flashcard.revealMode = false;
            win->flashcard.studyTimeSec = 0.0f;
            win->flashcard.lastStudyTick = 0;
            win->flashcard.currentCardIdx = curIdx;
            if (win->flashcard.currentCardIdx >= len(win->flashcard.studyOrder)) {
                win->flashcard.studyMode = false;
                win->flashcard.currentCardIdx = -1;
                FlashcardStudyTimerStop(win);
                // study ended -> autoscroll button enable state must be re-evaluated
                ToolbarUpdateStateForWindow(win, true);
                logf("[fc] CmdFlashcardDeleteActive - study session ended (queue empty)\n");
            } else {
                logf("[fc] CmdFlashcardDeleteActive - advancing to card %d/%d\n", win->flashcard.currentCardIdx + 1,
                     len(win->flashcard.studyOrder));
                // Arm keypress->paint probe for this advance (same as rating path).
                win->flashcard.lastRateTick = GetTickCount64();
                win->flashcard.rateProbePending = true;
                u64 tDel0 = GetTickCount64();
                FlashcardPrefetchUpcoming(win, win->flashcard.currentCardIdx, FlashcardPrefetchCount(win));
                FlashcardNavigateToEntry(win, win->flashcard.studyOrder[win->flashcard.currentCardIdx], true);
                FlashcardPrewarmEnqueue(win, win->flashcard.currentCardIdx);
                double delDt = (double)(GetTickCount64() - tDel0);
                if (delDt > 2000.0) {
                    delDt = 2000.0;
                }
                win->flashcard.cardSwitchMsEwma = 0.7 * win->flashcard.cardSwitchMsEwma + 0.3 * delDt;
            }
            FlashcardToolbarUpdateState(win);
            MainWindowRepaint(win);
            return true;
        }
        case CmdFlashcardOrderOptions: {
            logf("[fc] CmdFlashcardOrderOptions - opening order options dialog\n");
            FlashcardOrderOptionsDialog(win);
            return true;
        }
        case CmdFlashcardImport: {
            logf("[fc] CmdFlashcardImport - opening import window\n");
            FlashcardImportDialog(win);
            return true;
        }
        case CmdFlashcardSession: {
            logf("[fc] CmdFlashcardSession - opening session window\n");
            FlashcardSessionDialog(win);
            return true;
        }
        case CmdFlashcardLista:
            // Bidirectional block: with studyMode ON, Lista CANNOT be opened
            if (win->flashcard.studyMode) {
                logf("[fc] CmdFlashcardLista - blocked: study mode is active\n");
                return true;
            }
            logf("[fc] CmdFlashcardLista - toggling sidebar\n");
            FlashcardSidebarToggle(win);
            return true;
        case CmdFlashcardFilter: {
            logf("[fc] CmdFlashcardFilter - opening filter dialog\n");
            WindowTab* tab = win->CurrentTab();
            if (!tab || !tab->AsFixed()) {
                logf("[fc] CmdFlashcardFilter - ERROR: no PDF document loaded\n");
                return true;
            }
            FlashcardFilterOptionsDialog(win);
            return true;
        }
        case CmdFlashcardConfig:
            logf("[fc] CmdFlashcardConfig - opening config window\n");
            // the window owns its list + selection, so the clear actions and
            // the folder change execute inside it (see FlashcardToolbar.cpp)
            FlashcardConfigDialog(win);
            return true;
        case CmdFlashcardStudyTimerToggle: {
            // Session timer checkbox: handler owns the state (BS_CHECKBOX,
            // not BS_AUTOCHECKBOX — R6-left lesson)
            win->flashcard.studyTimerEnabled = !win->flashcard.studyTimerEnabled;
            CheckDlgButton(win->flashcard.hwndToolbarFlashcard, CmdFlashcardStudyTimerToggle,
                           win->flashcard.studyTimerEnabled ? BST_CHECKED : BST_UNCHECKED);
            logf("[fc] StudyTimerToggle - session timer %s\n",
                 // StrL each branch separately: bare ternary decays to const
                 // char* (deleted FmtArg ctor)
                 win->flashcard.studyTimerEnabled ? StrL("ON") : StrL("OFF"));
            return true;
        }
        case CmdFlashcardStudyTimerEdit:
            // Minutes are read from the edit when Study starts
            // (FlashcardStudyTimerStart); nothing to do on the command itself.
            return true;
        default:
            return false;
    }
}

// Start the flashcard study timer (kFlashcardStudyTimerID on hwndCanvas).
// Called when study mode becomes active. Arms the session timer (if enabled
// in the toolbar) and shows the progress bar.
void FlashcardStudyTimerStart(MainWindow* win) {
    if (!win || !win->hwndCanvas) {
        return;
    }
    // Read the configured minutes from the toolbar edit (keep the setting
    // current even if the user edited the box without pressing Enter)
    if (win->flashcard.hwndStudyTimerEdit) {
        WCHAR buf[16]{};
        GetWindowTextW(win->flashcard.hwndStudyTimerEdit, buf, (int)dimof(buf));
        int mins = _wtoi(buf);
        if (mins > 0 && mins <= 600) {
            win->flashcard.studyTimerMinutesSetting = (DWORD)mins;
        }
    }
    // USER_TIMER_MINIMUM = 10ms (100Hz) — same as auto-scroll continuous tick
    SetTimer(win->hwndCanvas, kFlashcardStudyTimerID, USER_TIMER_MINIMUM, nullptr);
    // Arm the session timer: effective countdown from the configured minutes
    win->flashcard.studyTimerMinutes = win->flashcard.studyTimerEnabled ? win->flashcard.studyTimerMinutesSetting : 0;
    win->flashcard.studyTimerStartTick = GetTickCount64();
    // Progress bar tracks the session timer (only when enabled)
    if (win->flashcard.studyTimerMinutes > 0) {
        FlashcardStudyTimerUIStart(win);
    }
    logf("[fc] StudyTimerStart - timer started (session timer %s, %u min)\n",
         // StrL only takes literals: wrap each branch separately, else the
         // ternary decays to const char* (deleted FmtArg ctor)
         win->flashcard.studyTimerMinutes > 0 ? StrL("ON") : StrL("OFF"), win->flashcard.studyTimerMinutes);
}

// Stop the flashcard study timer.
void FlashcardStudyTimerStop(MainWindow* win) {
    if (!win || !win->hwndCanvas) {
        return;
    }
    KillTimer(win->hwndCanvas, kFlashcardStudyTimerID);
    FlashcardStudyTimerUIStop(win);
    win->flashcard.studyTimerMinutes = 0;
    // flush any fractional seconds accumulated in FlashcardStats
    FlashcardStatsOnSessionEnd();
    logf("[fc] StudyTimerStop - timer stopped\n");
}

// Flashcard study timer tick: called from Canvas.cpp when kFlashcardStudyTimerID fires.
// Two independent concerns:
//  1. STATS capture — credit time to the current card, capped at maxPerCardSec
//     (60s) per card. The cap only stops crediting; no visual feedback, no
//     beep, the user keeps studying.
//  2. SESSION timer — like the autoscroll timer: a user-configured countdown
//     (minutes) that limits the study session. On expiry: stop study mode,
//     beep + "∴" overlay (same as autoscroll).
void FlashcardStudyTick(MainWindow* win, HWND hwnd) {
    if (!win || !win->flashcard.studyMode) {
        return;
    }

    // --- 2. Session timer check (autoscroll pattern: wall-clock vs startTick) ---
    if (win->flashcard.studyTimerMinutes > 0 && win->flashcard.studyTimerStartTick > 0) {
        u64 elapsedMs = GetTickCount64() - win->flashcard.studyTimerStartTick;
        u64 totalMs = (u64)win->flashcard.studyTimerMinutes * 60 * 1000;
        if (elapsedMs >= totalMs) {
            logf("[fc] StudyTick - session timer expired (%u min), ending study session\n",
                 win->flashcard.studyTimerMinutes);
            // End the session (same as the Study toggle OFF path)
            FlashcardFlushBookkeeping(win);
            FlashcardPrewarmInvalidate();
            FlashcardPrewarmShutdown();
            win->flashcard.studyMode = false;
            win->flashcard.revealMode = false;
            win->flashcard.currentCardIdx = -1;
            win->flashcard.studyTimeSec = 0.0f;
            win->flashcard.lastStudyTick = 0;
            win->flashcard.studyOrder.Reset();
            FlashcardStudyTimerStop(win);
            FlashcardToolbarUpdateState(win);
            // study ended -> autoscroll button enable state must be re-evaluated
            ToolbarUpdateStateForWindow(win, true);
            MainWindowRepaint(win);
            // Feedback: beep + "∴" overlay (same as autoscroll timer done)
            MessageBeep(MB_OK);
            FlashcardShowTimerDoneOverlay(win);
            return;
        }
    }

    // --- 1. Stats capture (per-card cap, NO visual feedback) ---
    // When revealMode is ON, the user is looking at the answer — pause capture
    if (win->flashcard.revealMode) {
        return;
    }
    int curIdx = win->flashcard.currentCardIdx;
    if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) {
        return; // no valid current card
    }
    FlashcardQueueEntry& e = win->flashcard.studyOrder[curIdx];
    if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
        return;
    }
    // Per-card cap: each card credits at most maxPerCardSec (60s) to the stats.
    // Past the cap we simply stop crediting — the session continues.
    // studyTimeSec is a WINDOW-level per-card accumulator (reset on advance/
    // rate), not per-doc attribution, so the cap stays window-level too.
    // Attribution: the owning tab is resolved from the queue entry `e`
    // (studyOrder[curIdx].tab) — correct even when the user Ctrl+Tab'd away
    // from the card's document mid-session. e.tab null/closed → skip the
    // tick entirely (no credit, no crash).
    //
    // Measure the real delta instead of assuming 10 ms: the timer is armed
    // with USER_TIMER_MINIMUM (~15.6 ms), so a fixed 0.01f credit under-reports
    // wall clock by ~36%. Same pattern as AutoScrollContinuousTick
    // (AutoScroll.cpp:577-582).
    u64 now = GetTickCount64();
    u64 prev = win->flashcard.lastStudyTick;
    win->flashcard.lastStudyTick = now;
    float dt = prev ? (float)(now - prev) / 1000.0f : 0.0f;
    if (dt <= 0.0f || dt > 1.5f) {
        dt = 0.0f; // first tick, clock went backwards, or a sleep/blocked gap
    }
    float room = win->flashcard.maxPerCardSec - win->flashcard.studyTimeSec;
    float credit = dt;
    if (credit > room) {
        credit = room;
    }
    if (credit > 0.0f) {
        win->flashcard.studyTimeSec += credit;
        FlashcardStatsAddSeconds(win, e.tab, credit);
    }
    // --- 3. Idle prewarm pump (s64-R9p): one-shot per advance; enqueue is
    // self-deduping via prewarmFilledForIdx ---
    if (win->flashcard.currentCardIdx != win->flashcard.prewarmFilledForIdx) {
        FlashcardPrewarmEnqueue(win, win->flashcard.currentCardIdx);
    }
    // --- 4. Deferred bookkeeping (Phase 1): coalesced prune/save/sidebar.
    // Runs at most every 50 ms while a study session is active.
    if (win->flashcard.dirtyFlags != 0) {
        u64 nowMs = GetTickCount64();
        if (nowMs - win->flashcard.lastBookkeepingTick >= 50) {
            FlashcardRunDeferredBookkeeping(win);
        }
    }
    // --- 5. Background scroll: apply pending bg-scroll target on UI thread ---
    FlashcardApplyPendingBgScroll(win);
}

// --- Study session-timer progress bar (bottom of screen) + "done" overlay ---

// Overlay window for the progress bar: a 2px silver line centered at the
// bottom that shrinks symmetrically toward the screen center over the
// session duration (totalMs), driven by the session startTick.
static HWND gFlashcardTimerUIHwnd = nullptr;
static constexpr UINT_PTR kFlashcardTimerUIPaintTimerId = 98;
static constexpr wchar_t kFlashcardTimerUIOverlayClass[] = L"TumatraFlashcardTimerUIOverlay";
// Session state shared with the paint callback (set at UIStart)
static u64 gFcSessTotalMs = 0;
static u64 gFcSessStartTick = 0;
// Position chosen at creation (fullscreen = bottom of screen; windowed = above taskbar)
static int gFcSessOverlayY = 0;

static LRESULT CALLBACK FlashcardTimerUIOverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: {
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
            int screenW = rc.right - rc.left;
            int lineY = rc.bottom - 2;
            int lineH = 2;
            // Remaining fraction of the session (1 -> 0)
            float remainingFrac = 1.0f;
            if (gFcSessTotalMs > 0) {
                u64 elapsedMs = GetTickCount64() - gFcSessStartTick;
                if (elapsedMs >= gFcSessTotalMs) {
                    remainingFrac = 0.0f;
                } else {
                    remainingFrac = 1.0f - (float)((double)elapsedMs / (double)gFcSessTotalMs);
                }
            }
            // ONE centered segment shrinking toward the center:
            // full width at start, nothing at expiry
            int centerX = (rc.left + rc.right) / 2;
            int currentHalfW = (int)(((float)screenW / 2.0f) * remainingFrac);
            if (currentHalfW < 0) {
                currentHalfW = 0;
            }
            COLORREF lineCol = ThemeWindowTextColor(); // TUMATRA-FORK(s64-R9l): was RGB(192,192,192)
            HBRUSH br = CreateSolidBrush(lineCol);
            RECT lineRect = {centerX - currentHalfW, lineY, centerX + currentHalfW, lineY + lineH};
            FillRect(hdc, &lineRect, br);
            DeleteObject(br);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == kFlashcardTimerUIPaintTimerId) {
                // Repaint ~10x/sec to animate the shrink
                InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        case WM_DESTROY:
            gFlashcardTimerUIHwnd = nullptr;
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void RegisterFlashcardTimerUIOverlayClass() {
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = FlashcardTimerUIOverlayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kFlashcardTimerUIOverlayClass;
    wc.hbrBackground = nullptr; // WM_ERASEBKGND paints the theme surface
    RegisterClassExW(&wc);
}

// Start the progress-bar overlay for the study session timer.
void FlashcardStudyTimerUIStart(MainWindow* win) {
    if (!win || !win->hwndFrame) {
        return;
    }
    RegisterFlashcardTimerUIOverlayClass();
    // Session window for the paint callback
    gFcSessTotalMs = (u64)win->flashcard.studyTimerMinutes * 60 * 1000;
    gFcSessStartTick = win->flashcard.studyTimerStartTick;

    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int overlayH = DpiScale(win->hwndFrame, 8); // thin bar at bottom

    // Fullscreen: bottom of the screen. Windowed: above the Windows taskbar
    // (~48px up) so the line is not covered by it.
    WINDOWPLACEMENT wpl = {sizeof(wpl)};
    GetWindowPlacement(win->hwndFrame, &wpl);
    bool isFullscreen =
        (wpl.showCmd == SW_MAXIMIZE) && (wpl.rcNormalPosition.bottom - wpl.rcNormalPosition.top) >= screenH - 100;
    gFcSessOverlayY = isFullscreen ? (screenH - overlayH) : (screenH - overlayH - DpiScale(win->hwndFrame, 48));

    HWND hwndOverlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                                       kFlashcardTimerUIOverlayClass, L"", WS_POPUP | WS_VISIBLE, 0, gFcSessOverlayY,
                                       screenW, overlayH, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwndOverlay) {
        logf("[fc] TimerUIStart - failed to create overlay window\n");
        return;
    }
    gFlashcardTimerUIHwnd = hwndOverlay;
    ShowWindow(hwndOverlay, SW_SHOW);
    UpdateWindow(hwndOverlay);
    // Repaint timer (100ms) — the progress derives from the session clock
    SetTimer(hwndOverlay, kFlashcardTimerUIPaintTimerId, 100, nullptr);
    logf("[fc] TimerUIStart - progress bar started (fullscreen=%d, y=%d, %u min)\n", isFullscreen, gFcSessOverlayY,
         win->flashcard.studyTimerMinutes);
}

// Stop the progress-bar overlay.
void FlashcardStudyTimerUIStop(MainWindow* win) {
    (void)win;
    if (gFlashcardTimerUIHwnd) {
        DestroyWindow(gFlashcardTimerUIHwnd);
        gFlashcardTimerUIHwnd = nullptr;
    }
    logf("[fc] TimerUIStop - progress bar stopped\n");
}

// --- "Timer done" overlay ("∴" glyph for 3s, same as autoscroll) ---

static HWND gFlashcardTimerDoneHwnd = nullptr;
static constexpr UINT_PTR kFlashcardTimerDoneOverlayTimerId = 97;
static constexpr wchar_t kFlashcardTimerDoneOverlayClass[] = L"TumatraFlashcardTimerDoneOverlay";

static LRESULT CALLBACK FlashcardTimerDoneOverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: {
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
            if (wp == kFlashcardTimerDoneOverlayTimerId) {
                KillTimer(hwnd, kFlashcardTimerDoneOverlayTimerId);
                DestroyWindow(hwnd);
                gFlashcardTimerDoneHwnd = nullptr;
            }
            return 0;
        case WM_LBUTTONDOWN:
            KillTimer(hwnd, kFlashcardTimerDoneOverlayTimerId);
            DestroyWindow(hwnd);
            gFlashcardTimerDoneHwnd = nullptr;
            return 0;
        case WM_DESTROY:
            gFlashcardTimerDoneHwnd = nullptr;
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void RegisterFlashcardTimerDoneOverlayClass() {
    static bool registered = false;
    if (registered) {
        return;
    }
    registered = true;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = FlashcardTimerDoneOverlayProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kFlashcardTimerDoneOverlayClass;
    wc.hbrBackground = nullptr; // WM_ERASEBKGND paints the theme surface
    RegisterClassExW(&wc);
}

// Show the "timer done" overlay (centered "∴" glyph for 3s) when the study
// session timer expires. Same visuals as the autoscroll timer-done overlay.
void FlashcardShowTimerDoneOverlay(MainWindow* win) {
    if (gFlashcardTimerDoneHwnd) {
        KillTimer(gFlashcardTimerDoneHwnd, kFlashcardTimerDoneOverlayTimerId);
        DestroyWindow(gFlashcardTimerDoneHwnd);
        gFlashcardTimerDoneHwnd = nullptr;
    }
    RegisterFlashcardTimerDoneOverlayClass();
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int overlayW = DpiScale(win->hwndFrame, 200);
    int overlayH = DpiScale(win->hwndFrame, 80);
    int x = (screenW - overlayW) / 2;
    int y = screenH - overlayH - DpiScale(win->hwndFrame, 40);
    HWND hwndPopup = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     kFlashcardTimerDoneOverlayClass, L"", WS_POPUP | WS_VISIBLE, x, y, overlayW,
                                     overlayH, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwndPopup) {
        return;
    }
    gFlashcardTimerDoneHwnd = hwndPopup;
    ShowWindow(hwndPopup, SW_SHOW);
    UpdateWindow(hwndPopup);
    SetTimer(hwndPopup, kFlashcardTimerDoneOverlayTimerId, 3000, nullptr);
}
