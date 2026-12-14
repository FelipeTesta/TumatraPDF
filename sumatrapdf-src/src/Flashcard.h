/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#ifndef Flashcard_h
#define Flashcard_h

// Forward declarations
class EngineMupdf;
class EngineBase;
struct Annotation;
struct MainWindow;
struct WindowTab;
struct DisplayModel;

// FlashcardPageGroup — one page's part of a cross-page cloze. A cloze that
// spans a page break is stored as one Highlight per page (a PDF annotation
// can't live on two pages); the pages are re-grouped into ONE Flashcard at
// load via a shared token in the annotation author (see Flashcard.h note).
struct FlashcardPageGroup {
    int pageNo = -1;  // 1-based PHYSICAL page number
    RectF bounds;     // union bbox of this page's mask rects, PAGE coords
    Vec<RectF> rects; // per quad-point subrects, PAGE coords
    int annotId = -1; // MuPDF annotation object number for this page's annot
};

// Flashcard — represents a card saved as a PDF Highlight annotation.
// Cards are occlusion masks over existing PDF text (cloze): the highlight rect
// hides the text underneath in study mode. No content is duplicated in the PDF.
struct Flashcard {
    u64 key = 0;      // stable id: hash(pageNo + bounds) — survives PDF save (annotId is not stable)
    int annotId = -1; // MuPDF annotation object number (unstable across save; display only)
    int pageNo = -1;  // 1-based page number of the PRIMARY (lowest) page
    RectF bounds;     // selection rect in PAGE coordinates (PDF points) = the cloze mask
    // Per quad-point subrects (PAGE coords): a multi-line selection has one quad per
    // line, so the mask covers exactly the highlighted text, not the union bbox.
    Vec<RectF> rects;
    // Additional pages of a cross-page cloze, in ascending page order (empty
    // for the common single-page card). pageNo/bounds/rects above always
    // describe the PRIMARY page; study masks every page here at once.
    Vec<FlashcardPageGroup> extraPages;
    int stars = 2;    // importance level: 0=dash/lowest, 1/2/3=stars; default 2 (absent suffix)
};

// FlashcardStudyState — per-card study progress (stored in external JSON)
struct FlashcardStudyState {
    int rating = 0;          // last rating 1-4 (0 = new/unseen)
    int interval = 0;        // days until next review
    float easeFactor = 2.5f; // SM-2 ease factor
    i64 lastReviewedAt = 0;  // timestamp (ms since epoch)
    i64 nextReviewAt = 0;    // timestamp
    int reviewCount = 0;     // total reviews
};

// FlashcardStudyDoc — study states for all cards in a document
struct FlashcardStudyDoc {
    int version = 1;
    struct StateEntry {
        u64 key = 0; // matches Flashcard::key
        FlashcardStudyState state;
    };
    Vec<StateEntry> states;
};

// One card in the study session queue: the tab (document) it comes from +
// the card's index in that tab's cards vec. Cross-document sessions carry
// entries from several tabs; single-doc sessions carry only the current tab.
struct FlashcardQueueEntry {
    WindowTab* tab = nullptr;
    int cardIdx = -1;
};

// FlashcardTabState — per-document flashcard data (lives in WindowTab).
// Cards/study states/filter belong to the document, so they must follow the
// tab: switching tabs must not keep the previous book's cards painted over
// the new document, and a cross-document session needs each book's data
// separately.
struct FlashcardTabState {
    Vec<Flashcard> cards;       // cards of this document
    FlashcardStudyDoc studyDoc; // review states of this document
    // page filter expression, e.g. "1-15;20-25;-22-23;" (add/remove ranges);
    // empty = no filter (all pages)
    Str filterExpr;
    bool filterEnabled = true; // ON/OFF switch (keeps the expression)
    bool cardsLoaded = false;  // lazy: true once FlashcardLoadFromDocument ran
    // Star level filter: which importance levels (0..3) are included in the study queue.
    // Bit 0 = level 0 (dash), Bit 1 = level 1, Bit 2 = level 2 (default), Bit 3 = level 3.
    // Default: all included (0xF). A card with no level (stars=2) uses level 2.
    uint8_t starFilterMask = 0xF;
    // Per-page card index: physical page number (1-based) -> list of card indices
    // that have a mask on that page (primary or extraPages). Built by
    // FlashcardBuildPageIndex() when cards are loaded. Invalidated when
    // tab->flashcard.cards is reassigned.
    Vec<Vec<int>> cardIndicesByPage;
};

// FcListRow — backing data for one row of the Lista panel (the label string
// itself lives in the listbox item; this carries the numeric per-card state)
struct FcListRow {
    int cardIdx = -1;
    int pageNo = -1;
    int pageNoEnd = -1;   // last page for a cross-page card (== pageNo otherwise)
    int rating = 0;       // last rating 1-4 (0 = new)
    int interval = 0;     // SM-2 interval in days
    i64 nextReviewAt = 0; // timestamp (ms)
    int stars = 2;        // importance level: 0=dash/lowest, 1/2/3=stars; default 2
    WindowTab* tab = nullptr; // source tab (for session List tab-switch)
};

// Load flashcards from PDF annotations in the current document
Vec<Flashcard> FlashcardLoadFromDocument(EngineMupdf* engine);

// Count-only scan: how many flashcards a document holds WITHOUT materialising
// card objects or writing any state (the Filter dialog uses it for tabs whose
// cards were never lazy-loaded). Same author-prefix + group-token grouping as
// FlashcardLoadFromDocument, so a cross-page cloze counts as ONE card.
// Runs under the engine's doc lock; 0 for a null/non-PDF engine.
int FlashcardCountInDocument(EngineMupdf* engine);

// Build per-page card index (physical page -> card indices) for fast visible-page
// iteration in PaintFlashcardMasks. Must be called after tab->flashcard.cards is
// assigned. Clears and rebuilds tab->flashcard.cardIndicesByPage.
void FlashcardBuildPageIndex(FlashcardTabState& tabState);

// Compute which card indices are candidates for painting based on visible pages.
// Returns a Vec<int> of card indices that would be painted (includes active card
// and Lista-selected card even if their pages are not visible). Pure helper for
// testing and for PaintFlashcardMasks to share logic.
Vec<int> FlashcardVisibleCardIndices(const DisplayModel* dm, const Vec<Flashcard>& cards,
                                     const Vec<Vec<int>>& pageIndex, int studyCardIdx, int listCardIdx);

// Create a flashcard Highlight annotation for the given PAGE-space rects
// (author/color/opacity per the flashcard recipe). groupToken != 0 tags the
// annotation as part of a cross-page cloze (encoded in the author) so all of
// its pages re-group into one card. Used by CmdFlashcardAdd and the import
// merge. stars: importance level 0..3; default 2 = omit suffix (backward compat).
Annotation* FlashcardCreateHighlightAnnot(EngineBase* engine, int pageNo, Vec<RectF>& rects, u64 groupToken = 0, int stars = 2);

// Set the star level (0..3) of a flashcard by rewriting the annotation author
// on ALL pages of the card (primary + extraPages for cross-page clozes).
// The author format: PREFIX + optional #<8 hex> group token + optional |<digit>.
// Level 2 (default) is omitted from the author for backward compatibility.
// Marks the document as modified (via EngineMupdf::modifiedAnnotations).
// The annotation content stays empty (per flashcard convention).
// Returns true on success, false on failure (e.g., invalid level, engine error).
bool FlashcardSetCardStars(EngineMupdf* engine, Flashcard& card, int stars);

// Stable card key: FNV-1a hash of page + quantized bounds. Matches the key
// computed during FlashcardLoadFromDocument (used to find the card for an
// annotation under the cursor).
u64 FlashcardKey(int pageNo, const RectF& bounds);

// Deterministic token shared by every annotation of a cross-page cloze: hash
// of the FIRST page's first mask rect. Never returns 0 (0 means "single page").
u64 FlashcardGroupToken(int firstPageNo, Vec<RectF>& firstPageRects);

// True when `card` covers page `pageNo` with bounds within 1pt on x/y/dx/dy
// (checks the primary page and all extraPages cross-page groups).
bool FlashcardCardPageBoundsMatch(const Flashcard& card, int pageNo, const RectF& bounds);

// Import the NEW flashcards (Highlight annots) from another copy of the SAME
// document into ours, merging with existing cards (duplicate = same page +
// same mask within 1pt). Study history is NOT imported — new cards are "new".
// Returns the number of cards created.
int FlashcardImportFromPdf(EngineMupdf* dstEngine, Vec<Flashcard>& existing, const char* srcPath);

// Dry-run count for the Import window: how many of the source PDF's
// flashcard-tagged highlights we don't have yet (same dedupe rule), without
// creating anything. *srcCountOut (optional) gets the source's total cards.
// Returns -1 when the source can't be opened.
int FlashcardImportDiffCount(Vec<Flashcard>& existing, const char* srcPath, int* srcCountOut);

// Save flashcard study state to external JSON file (synchronous, used for
// adopt/resync/load paths where the caller needs to wait for the write)
void FlashcardStudySave(const char* filePath, const FlashcardStudyDoc& doc);

// Save flashcard study state to external JSON file asynchronously (worker thread).
// The caller provides a snapshot of the states (copied from studyDoc.states), the
// resolved file path, docName (base name of PDF), and docPath (full PDF path).
// The profile write (ProfileDataUpdateStudyDoc) is NOT included — the caller
// must do that separately on the UI thread.
// The backup (FlashcardStudyMaybeBackup) is also NOT included — caller must call it.
void FlashcardStudySaveAsync(const Vec<FlashcardStudyDoc::StateEntry>& states, const char* resolvedPath, Str docName,
                             Str docPath, int version);

// Join the save worker at app exit with a bounded timeout (3s).
// Returns true if the worker stopped cleanly, false on timeout.
bool FlashcardSaveWorkerJoin();

// Drop study states whose card no longer exists in the document
int FlashcardStudyPruneStates(FlashcardStudyDoc& doc, const Vec<Flashcard>& cards);

// Binary search in a SORTED Vec<StateEntry>. Returns index if found, else -1.
// If not found and outInsertIdx is non-null, sets it to the insert position.
int FlashcardStateFindIdx(const Vec<FlashcardStudyDoc::StateEntry>& states, u64 key, int* outInsertIdx);

// Load flashcard study state from external JSON file
FlashcardStudyDoc FlashcardStudyLoad(const char* filePath);

// Verify the study states vector is sorted by key (ascending) and has no
// duplicate keys. Debug builds only (compiled out in release via gIsDebugBuild).
// On violation: logs an unmistakable error line with the offending keys and
// caller location. Returns true if sorted, false if violated.
bool FlashcardStudyVerifySorted(const Vec<FlashcardStudyDoc::StateEntry>& states, const char* where);

// Manual RESYNC: re-point an existing study JSON (old md5 file) at a new PDF
// path (book renamed on disk). Returns false when the JSON can't be read.
bool FlashcardStudyResync(const char* jsonPath, const char* newPdfPath);

// Restore the newest study-history backup slot over the study dir; returns
// the number of restored files (0 = no backup found)
int FlashcardStudyRecoverBackup();

// SM-2 algorithm: compute next interval and ease factor
void FlashcardSm2Update(FlashcardStudyState& state, int rating, int stars = 2);

// Get the JSON file path for a document's flashcard study state
TempStr FlashcardStudyPath(const char* filePath);

// Rolling local backups of the study dir (1d / 3d / 7d slots).
// Cheap stamp guard inside — called after each successful save.
void FlashcardStudyMaybeBackup();

// Directory where the study-history JSONs live: the flashcardSettings.studyDir
// setting when set (e.g. a cloud-synced folder for backup), else the per-exe
// portable app-data "FlashcardStudy" dir. Never empty.
TempStr FlashcardStudyDir();

// One document's study-history summary as listed in the Config window
struct FlashcardStudyDocInfo {
    char* fileName = nullptr; // owned (str::Dup): JSON file name inside the study dir
    char* docName = nullptr;  // owned (str::Dup): display name saved in the JSON ("" for legacy files)
    char* docPath = nullptr;  // owned (str::Dup): full PDF path saved in the JSON (null/empty = legacy file)
    int syncStatus = 0;       // 0 = unknown (legacy), 1 = synced (PDF exists at docPath), 2 = missing (moved/renamed)
    int totalCards = 0;       // entries in the JSON (cards that have study state)
    int dueCount = 0;         // entries with nextReviewAt <= now
    i64 lastReviewedAt = 0;   // most recent review timestamp (ms), 0 = never
};

// Scan the study dir and summarize every *.json into out (sorted by
// lastReviewedAt, most recent first). Returns the number of entries.
int FlashcardStudyListDocs(Vec<FlashcardStudyDocInfo>& out);

// ---- shared JSON helpers (also used by ProfileData.cpp for the profile file,
// so both storages keep the exact same escaping / parsing behavior) ----
// write a state object (legacy "<key>": {...} shape)
void FlashcardStudyWriteJsonValue(FILE* f, const FlashcardStudyState& state);
// write s as a JSON string literal (escapes backslash / quote / control chars)
void FlashcardStudyWriteJsonStringLit(FILE* f, Str s);
// Shared JSON writer: writes the per-book study JSON to an already-open FILE*.
// Used by both the synchronous FlashcardStudySave and the async worker.
// Returns true on success, false on failure (I/O error during write).
bool FlashcardStudyWriteJsonToFile(FILE* f, int version, Str docName, Str docPath,
                                   const Vec<FlashcardStudyDoc::StateEntry>& states);
// parse the union of the study-state entries of a JSON blob into the doc
// (finds the "states" section; works on any wrapper JSON holding that shape)
void FlashcardStudyParseJsonInto(Str json, FlashcardStudyDoc& doc);
// value of "\"name\": \"...\"" into an owned string (nullptr when absent)
char* FlashcardStudyParseJsonStringFieldDup(Str json, Str fieldName);

// Evaluate a page-filter expression into a per-page membership vector
// (pages[i-1] = 1 when page i is included). Returns false when the
// expression is empty/garbage (caller treats that as "all pages").
bool FlashcardFilterEval(Str expr, int pageCount, Vec<u8>& pages);

// Lazy-load a tab's cards + study states; true when the tab is a loaded PDF
bool FlashcardEnsureTabCards(WindowTab* tab);

// Stable per-tab name for [fc] logs: displayName is empty for cmdline-loaded
// docs until the UI assigns it — falls back to the file's base name
TempStr FlashcardTabLogName(WindowTab* tab);

// Called from LoadModelIntoTab: refresh flashcard state after a tab switch
void FlashcardOnTabChanged(MainWindow* win);

// FlashcardToolbar (in FlashcardToolbar.cpp)
void FlashcardToolbarCreate(MainWindow* win);
void FlashcardToolbarDestroy(MainWindow* win);
void FlashcardToolbarUpdateCount(MainWindow* win);
void FlashcardToolbarUpdateState(MainWindow* win);
// Config window (Config toolbar button): study-history folder picker (📂 —
// e.g. a Google Drive folder so histories stay backed up), per-book history
// list (|PDF|cards|due|last review|) and the clear actions — "clear the
// SELECTED book" (2s hold) and "clear ALL books" (5s hold). Actions execute
// inside the dialog (it owns the selection). X/Esc closes.
void FlashcardConfigDialog(MainWindow* win);
// Study Order options dialog (sequential/random + new-cards position);
// applies instantly on each option click
void FlashcardOrderOptionsDialog(MainWindow* win);
// Study Filter dialog: page-set expression input + bookmark mirror with
// checkboxes (chapter ranges inject into the expression) + Filters ON/OFF +
// Clear (2s hold) + cross-document session checkbox
void FlashcardFilterOptionsDialog(MainWindow* win);
// Import window (toolbar Import button): compare the current document's cards
// with a picked source PDF — dry-run diff count first, then create the new
// cards on confirm. Table |document|cards| + "New cards: N".
void FlashcardImportDialog(MainWindow* win);
// Session window (toolbar Session button): search field + multi-select list of
// every book in the study history (|PDF|cards|due|last reviewed|tags|) —
// Open Session launches a NEW app window with all checked books.
void FlashcardSessionDialog(MainWindow* win);
// Delete every study-history JSON in the study dir (ALL books' review
// histories). Returns the number of files deleted.
int FlashcardDeleteAllStudyFiles();

// Move every study-history JSON from one study dir to another (called when the
// user changes the study folder in the Config window). Files already present
// in the target are KEPT (not overwritten — e.g. a cloud-synced folder may
// hold a copy from another machine); MOVEFILE_COPY_ALLOWED makes the move
// work across volumes (local disk → cloud drive). Returns the number of files
// moved.
int FlashcardStudyMigrateFiles(Str fromDir, Str toDir);

// Commands_Flashcard.cpp: rebuild the study order after order/position
// settings changed (restarts from the first card when a session is active)
void FlashcardApplyStudyOrder(MainWindow* win);
// Commands_Flashcard.cpp: stop the active study session (queue, index,
// modes); per-tab caches are kept
void FlashcardStopSession(MainWindow* win);
// Commands_Flashcard.cpp: s64-R9p adaptive prewarmer — bump the warm-job
// epoch and drain in-flight worker jobs (tab close / relayout / order rebuild
// / annot edits / session end)
void FlashcardPrewarmInvalidate();

// FlashcardSidebar (in FlashcardSidebar.cpp)
void FlashcardSidebarCreate(MainWindow* win);
void FlashcardSidebarDestroy(MainWindow* win);
void FlashcardSidebarToggle(MainWindow* win);
// ensure the Lista panel is open (never hides it)
void FlashcardSidebarShow(MainWindow* win);
void FlashcardSidebarPopulate(MainWindow* win);
// re-lay out + repaint the Lista panel after RelayoutFrame moved it
void RelayoutFlashcardListPanel(MainWindow* win);
// scroll the current tab to a card (used by the Lista panel's click)
void FlashcardNavigateToCardInCurrentTab(MainWindow* win, int cardIdx);
// navigate to a specific card in a specific tab (handles tab switch + centering)
void FlashcardNavigateToCard(MainWindow* win, WindowTab* tab, int cardIdx);
// navigate to a study queue entry (handles tab switch + centering; used by
// cross-document Lista clicks and study session navigation)
void FlashcardNavigateToEntry(MainWindow* win, const FlashcardQueueEntry& e, bool centerVertically);
// check if a tab is included in the current session's document selection
bool FlashcardTabInSelection(MainWindow* win, WindowTab* tab);
// Select and scroll to a card in the Lista panel (used by Canvas ctrl+click)
// Returns true if the card was found and selected.
bool FlashcardSidebarSelectAndScrollToCard(MainWindow* win, int cardIdx);

#endif