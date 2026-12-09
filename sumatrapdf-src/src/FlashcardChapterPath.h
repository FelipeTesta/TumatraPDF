#ifndef FlashcardChapterPath_h
#define FlashcardChapterPath_h

struct MainWindow;
struct TocItem;
struct TocTree;

// Result of FlashcardChapterPathForPage: the ancestor chain (root->...->item)
// of the TOC item that contains the given physical page. Empty when no TOC
// or the page is before the first bookmark. Owned by the caller (Vec<Str>).
struct FlashcardChapterPath {
    // titles from root-level item down to the containing item (inclusive)
    Vec<Str> levels;
    // titles from root-level item down to the PREVIOUS chapter's containing
    // item (inclusive), empty when there is no previous chapter (e.g. first
    // item in document order). Same truncation rules as `levels`.
    Vec<Str> prevLevels;
};

// Pure: find the last TOC item (document order) whose pageNo <= physPageNo,
// then walk up via parent pointers to build the ancestor chain.
// Returns empty levels when no TOC or page before first bookmark.
FlashcardChapterPath FlashcardChapterPathForPage(TocTree* toc, int physPageNo);

// Pure: format the chapter path with per-level budget distribution.
// Rules:
//   - N = total max chars (INCLUDING separators '/' and ellipsis '…').
//   - One level: keep END of title, cut excess at BEGINNING, prefix '…'.
//   - Multiple levels: join with '/', distribute budget equally per level,
//     cut each level's excess at BEGINNING with '…', redistribute unused
//     budget from short levels to longer ones.
//   - Ellipsis '…' (U+2026) counts as 1 char within the level budget.
//   - Separator '/' counts as 1 char within the total budget N (not per level).
// Returns a Str (temp arena).
Str FormatChapterPath(const Vec<Str>& levels, int maxChars);

// ---- overlay (own window, separate from ETA overlay) -----------------------

// Creates the chapter label overlay as a bottom-left canvas child window.
// Reuses the ETA overlay's window class for painting but has its OWN HWND
// (win->flashcard.hwndChapterLabel) — never touches the ETA overlay's window.
void CreateChapterLabel(MainWindow* win);

// Positions the chapter overlay at the bottom-left corner of the canvas.
void PositionChapterLabel(MainWindow* win);

// Update-if-changed helper for the floating chapter overlay.
// Recomputes the chapter path for the current page and updates the overlay
// text only when the text actually changed. Hides the overlay when there is
// no TOC path or flashcard mode is off.
// NEVER touches win->autoScroll.hwndEtaLabel — the ETA overlay is independent.
void UpdateChapterOverlayText(MainWindow* win);

// Returns the current chapter label text (empty if none). For the control pipe.
Str GetChapterLabelText();

// Returns the previous chapter label text (empty if none). For testing.
Str GetPreviousChapterLabelText();

// Call when the overlay window is destroyed (e.g. toolbar re-create) to clear
// the cached page/text state.
void ClearChapterOverlayState();

#endif
