/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

struct DoubleBuffer;
struct Edit;
struct WebviewWnd;
struct LinkHandler;
struct StressTest;
struct SelectionOnPage;
class SumatraUIAutomationProvider;
struct FrameRateWnd;
struct ReadAloudPlaybackBar;
struct LabelWithCloseWnd;
struct Splitter;
struct Tooltip;
struct TreeView;
struct SelectionToolbar;
struct ILayout;
struct Spacer;
struct DropDown;
struct Checkbox;
struct Button;
struct TabsCtrl;
struct TocTree;
struct TocItem;
struct FindBarWnd;
struct FindWindowWnd;
struct ArchScaleDialogWnd;
struct FileState;
struct Flashcard;
struct FlashcardStudyState;
#include "Flashcard.h"

// one link numbered by keyboard link following (CmdToggleKeyboardLinkFollowing).
// stored in page coordinates so the badges stay glued to their links while
// scrolling, between the debounced recomputes
struct KeyboardLinkTarget {
    int pageNo = 0;
    RectF rect;
};

// one search match with a text snippet around it, for the floating results list
struct FindMatch {
    int startPage = 0;
    int startGlyph = 0;
    int endPage = 0;
    int endGlyph = 0;
    Str snippet; // UTF-8, owned (freed when findMatches is rebuilt)
};

// Arch Tools measurement record
struct ArchMeasurement {
    int pageNo = 0;                           // page number this measurement belongs to
    float p1x = 0, p1y = 0, p2x = 0, p2y = 0; // PAGE coords of the two points
    float p3x = 0, p3y = 0;                   // arc bulge point (kind 1 only)
    float x = 0, y = 0, len = 0;              // measured values in real units (or page units if no scale)
    int unit = 0;                             // 0=mm,1=cm,2=m,3=in,4=ft
    bool scaled = false;                      // true if values are in real units (scale applied)
    // 0 = measured segment (two points); 1 = radius arc (three points, len =
    // radius); 2 = reference guide line (two points, drawn across the page)
    int kind = 0;
};

// factor by how large the non-maximized caption should be in relation to the tabbar
#define kCaptionTabBarDyFactor 1.0f

// gap in pixels between top of caption and tabs; this area allows dragging the window
#define kCaptionTopPadding 8

enum CaptionButtons {
    CB_BTN_FIRST = 0,
    CB_MINIMIZE = CB_BTN_FIRST,
    CB_MAXIMIZE,
    CB_RESTORE,
    CB_CLOSE,
    CB_MENU,
    CB_SYSTEM_MENU,
    CB_BTN_COUNT
};

struct ButtonInfo {
    int id = -1; // CaptionButtons value
    Rect rect;
    bool highlighted = false;
    bool pressed = false;
    bool inactive = false;
    bool visible = true;
    ButtonInfo() = default;
};

struct IPageElement;
struct PageDestination;
struct TocItem;
struct DocController;
struct DocControllerCallback;
struct ChmModel;
struct MarkdownModel;
struct DisplayModel;
struct WindowTab;

struct Annotation;
struct ILinkHandler;
struct RefHoverState;

// Current action being performed with a mouse
enum class MouseAction {
    None = 0,
    Dragging,
    Selecting,
    Scrolling,
    SelectingText
};

// Edge / corner / interior of a rectangular selection for move/resize
// (mirrors crop handles in the save-crop-resize image dialog).
enum class SelectionDragEdge {
    None = 0,
    Left,
    Right,
    Top,
    Bottom,
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
    Move,
};

enum PresentationMode {
    PM_DISABLED = 0,
    PM_ENABLED,
    PM_BLACK_SCREEN,
    PM_WHITE_SCREEN
};

// WM_GESTURE handling
struct TouchState {
    bool panStarted = false;
    POINTS panPos{};
    int panScrollOrigX = 0;
    float zoomIntermediate = 0;

    // long-press detection (issue #538). A finger resting on the glass streams
    // GID_PAN at the same spot -- that, not WM_CONTEXTMENU, is what a hold
    // looks like to an app that has gestures enabled. The gesture engine
    // reports a jump of tens of pixels when it first decides the contact is a
    // pan, so what counts is that the finger has come to rest, not that it
    // never moved: restPos/restTime are pushed forward on every move and the
    // press fires once they stop changing for long enough.
    POINTS pressRestPos{};
    DWORD pressRestTime = 0;
    bool longPressFired = false;
};

// Which end of a touch text selection a finger is dragging (issue #538).
// A long press over a word selects it and shows a handle under each end;
// dragging a handle extends the selection from the other end.
enum class TouchSelHandle {
    None = 0,
    Start,
    End,
};

/* Describes position, the target (URL or file path) and infotip of a "hyperlink" */
/* Describes information related to one window with (optional) a document
   on the screen */
struct MainWindow {
    explicit MainWindow(HWND hwnd);
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;
    ~MainWindow();

    // Per-window-instance ID for session stats attribution (unique per window lifetime).
    // Assigned in constructor from gNextWindowInstanceId.
    int windowInstanceId = 0;

    // TODO: error windows currently have
    //       !IsAboutWindow() && !IsDocLoaded()
    //       which doesn't allow distinction between PDF, XPS, etc. errors
    bool IsCurrentTabAbout() const;
    bool IsDocLoaded() const;
    bool HasDocsLoaded() const;

    DisplayModel* AsFixed() const;
    ChmModel* AsChm() const;
    MarkdownModel* AsMarkdown() const;

    // TODO: use CurrentTab()->ctrl instead
    DocController* ctrl = nullptr; // owned by CurrentTab()

    WindowTab* currentTabTemp = nullptr; // points into tabs
    WindowTab* CurrentTab() const;
    int TabCount() const;
    Vec<WindowTab*> Tabs() const;
    WindowTab* GetTab(int idx) const;
    int GetTabIdx(WindowTab*) const;

    HWND hwndFrame = nullptr;
    HWND hwndCanvas = nullptr;

    HWND hwndReBar = nullptr;
    HWND hwndToolbar = nullptr;
    HWND hwndMenuReBar = nullptr;
    HWND hwndMenuToolbar = nullptr;
    // hwndFindEdit is the search input; it lives inside the floating findBar
    // (Chrome-style), not in the toolbar
    HWND hwndFindEdit = nullptr;
    FindBarWnd* findBar = nullptr;       // compact toolbar overlay
    FindWindowWnd* findWindow = nullptr; // floating window variant (SearchUIFloating)
    HWND hwndPageLabel = nullptr;
    HWND hwndPageEdit = nullptr;
    HWND hwndPageBg = nullptr;
    HWND hwndPageTotal = nullptr;

    // state related to table of contents (PDF bookmarks etc.)
    HWND hwndTocBox = nullptr;
    UINT_PTR tocBoxSubclassId = 0;
    // Tab system T3: dropdown button left of tabs (real child HWND, BS_OWNERDRAW)
    HWND hwndTabGroupBtn = nullptr;

    LabelWithCloseWnd* tocLabelWithClose = nullptr;
    Edit* tocFilterEdit = nullptr;
    TreeView* tocTreeView = nullptr;
    TocTree* tocFilteredTree = nullptr;
    // VBox(label, filter edit, tree); owns those three controls and lays them
    // out in hwndTocBox
    ILayout* tocLayout = nullptr;

    // whether the current tab's ToC has been loaded into the tree
    bool tocLoaded = false;
    // whether the ToC sidebar is currently visible
    // set to temporarily disable UpdateTocSelection
    bool tocKeepSelection = false;
    // debounced async reload flag (avoids sync reload storm after OutlineEdit)
    bool tocReloadPending = false;
    // guard: true while ReloadTocTree is rebuilding the tree (suppresses
    // TVN_SELCHANGED handling to prevent selection-restore loops)
    bool tocReloading = false;
    // Non-owning TOC items that match the current page (same page as best match
    // plus ancestors). Used when gShowAllMatchingTOC to multi-highlight; the
    // tree still has a single selection (the best match). Cleared with the TOC.
    Vec<TocItem*> tocMatchingItems;
    // TOC bookmark drag-reorder state (s43-b): item being dragged + guide line.
    TocItem* tocDragItem = nullptr;
    int tocDragGuideY = -1;      // tree-view client y of the horizontal drop guide, -1 = hidden
    Point tocDragStart{};        // drag start mouse pos, tree-view client coords
    bool tocDragFarLeft = false; // true = sibling drop (full line), false = child drop (half line)
    // TOC drag-reorder mode (s51-d): drag-reorder ONLY while ON (default OFF).
    // When OFF, left-click on a tree item passes through to normal TreeView
    // behavior (selection + click-nav); WndProcTocTree intercepts WM_LBUTTONDOWN
    // only while ON. The Reorder toolbar button's checked state mirrors
    // tocReorderMode (synced in TocReorderToggle).
    bool tocReorderMode = false;
    HWND hwndTocReBar = nullptr;   // native toolbar strip (child of hwndTocBox)
    HWND hwndTocToolbar = nullptr; // Add + Reorder text buttons
    UINT_PTR tocTreeSubclassId = 0;
    // width of the toc/favorites sidebar; the source of truth for layout
    // (the toc box window can be hidden and its rect stale, e.g. when only
    // favorites are showing). 0 = not laid out yet
    int sidebarDx = 0;

    // state related to favorites
    HWND hwndFavBox = nullptr;
    LabelWithCloseWnd* favLabelWithClose = nullptr;
    Edit* favFilterEdit = nullptr;
    TreeView* favTreeView = nullptr;
    // VBox(label, filter edit, tree); owns those controls and lays them out in hwndFavBox
    ILayout* favLayout = nullptr;
    Vec<FileState*> expandedFavorites;

    // AI chat sidebar (right side); a single set of controls shared by all
    // providers (Claude Code, Grok Build, OpenAI Codex), see AIChatPanel.cpp
    HWND hwndAiChatBox = nullptr;
    UINT_PTR aiChatBoxSubclassId = 0;
    LabelWithCloseWnd* aiChatLabel = nullptr;
    DropDown* aiChatSessionCombo = nullptr;
    DropDown* aiChatModelCombo = nullptr;
    DropDown* aiChatOptionCombo = nullptr; // effort / sandbox
    Checkbox* aiChatCheckbox = nullptr;    // skip permissions / always approve / skip sandbox
    Button* aiChatStopBtn = nullptr;
    Edit* aiChatInput = nullptr;
    WebviewWnd* aiChatWebView = nullptr;
    bool aiChatWebViewReady = false;
    Splitter* aiChatSplitter = nullptr;
    // VBox(label, session combo, webview slot, input row, options row);
    // owns those controls and lays them out in hwndAiChatBox
    ILayout* aiChatLayout = nullptr;
    // the webview is created lazily; this spacer reserves its area in the layout
    Spacer* aiChatWebViewSlot = nullptr;
    // provider (AIChatBackend value) the panel content is configured for; -1 = none
    int aiChatProvider = -1;

    // width of the AI chat sidebar
    int aiChatDx = 0;

    // vertical splitter for resizing left side panel
    Splitter* sidebarSplitter = nullptr;

    // horizontal splitter for resizing favorites and bookmars parts
    Splitter* favSplitter = nullptr;

    TabsCtrl* tabsCtrl = nullptr;
    bool tabsVisible = false;
    bool tabsInTitlebar = false;

    // per-monitor DPI of hwndFrame (from WM_DPICHANGED wParam). Used so UI
    // chrome can refresh at the destination scale even while GetDpiForWindow
    // still lags during a cross-monitor drag.
    int frameDpi = 0;
    // defer expensive chrome rebuild while the user is dragging/resizing;
    // finish on WM_EXITSIZEMOVE via a posted settle message
    bool deferDpiChromeRefresh = false;
    bool dpiChromeRefreshPending = false;
    // keeps the sequence of tab selection. This is needed for restoration
    // of the previous tab when the current one is closed. (Points into tabs.)
    Vec<WindowTab*>* tabSelectionHistory = nullptr;

    ButtonInfo captionBtn[CB_BTN_COUNT];
    bool isMenuOpen = false;
    Rect captionRect;

    Tooltip* infotip = nullptr;

    HMENU menu = nullptr;

    DoubleBuffer* buffer = nullptr;

    MouseAction mouseAction = MouseAction::None;
    bool dragRightClick = false; // if true, drag was initiated with right mouse click
    bool dragStartPending = false;
    bool textDragPending = false;  // true when mouse down on selected text, waiting for drag
    bool imageDragPending = false; // true when mouse down on image, waiting for drag
    IPageElement* imageDragElement = nullptr;
    int imageDragPageNo = -1; // page of imageDragElement for screen-rect / hotspot

    /* when dragging the document around, this is previous position of the
       cursor. A delta between previous and current is by how much we
       moved */
    Point dragPrevPos;
    /* when dragging, mouse x/y position when dragging was started */
    Point dragStart;

    Size annotationBeingMovedSize;
    Point annotationBeingMovedOffset;
    HBITMAP bmpMovePattern = nullptr;
    HBRUSH brMovePattern = nullptr;
    Annotation* annotationBeingDragged = nullptr;

    // Vars for resizing annotations
    int resizeHandle = 0; // ResizeHandle enum casted to int
    bool annotationBeingResized = false;
    RectF annotationOriginalRect;

    /* when moving the document by middle-click auto-scroll, this keeps track of
       the speed (in pixels per 20ms) at which we should scroll, which depends on
       the distance of the mouse from the point where the user middle clicked.
       xScrollAccum/yScrollAccum carry the fractional pixels between timer ticks
       so the movement is smooth (issue #2693). */
    float xScrollSpeed = 0;
    float yScrollSpeed = 0;
    float xScrollAccum = 0;
    float yScrollAccum = 0;

    // --- begin auto-scroll feature ---
    struct AutoScrollState {
        bool active = false;
        float speed = 2.0f; // nominal pixels per tick (at 100Hz); see AutoScrollPxPerSec
        float speedMultiplier = 0.008f;
        float accum = 0.0f;     // fractional pixels pending scroll
        u64 lastScrollTick = 0; // last tick timestamp (time-based scroll)
        int etaMinutes = 0;     // ETA (minutes) = remaining px / declared speed
        int etaLastShown = -1;  // last displayed minute (dedupe label updates)
        HWND hwndEtaLabel = nullptr;
        DWORD timerMinutes = 0;         // 0 = no timer (effective value used by tick)
        DWORD timerMinutesSetting = 30; // configured minutes from UI input (default 30)
        bool timerEnabled = false;      // timer checkbox state
        u64 startTick = 0;
        HWND hwndTimerCheck = nullptr;
        HWND hwndTimerLabel = nullptr;
        HWND hwndTimerEdit = nullptr;
        float webviewPxPerSec = 0;    // px/sec fed to the JS rAF autoscroll loop (markdown)
        bool webviewCtrlDown = false; // last Ctrl state seen by the webview guardian tick
        // true when auto-scroll was paused because the frame lost activation
        // (minimized / focus lost): re-activation resumes it automatically; a
        // manual toggle clears it (the user decided)
        bool autoPausedByFocus = false;
        // true when auto-scroll was paused because the trim-config dialog is
        // open (the red margin lines are being dragged; scrolling under the
        // pointer would move the target). Resumed when the dialog closes.
        bool autoPausedByTrimConfig = false;
        // Page Hold is currently active for this window (a fact about Hold,
        // not about scroll state). Set when Hold turns ON, cleared when Hold
        // turns OFF. The start guard reads this to refuse scrolling while Hold
        // is active.
        bool autoPausedByHold = false;
        // auto-scroll was running and Hold stopped it; it wants to resume when
        // Hold ends (an intent). Cleared by a manual toggle-off (the user
        // decided) and when the resume happens.
        bool autoSuspendedByHold = false;
        // --- begin autoroller feature ---
        bool autorollerMode = false;      // true when Autoroller mode is active (mutually exclusive with autoscroll)
        float autorollerLineY = 0.0f;     // current line Y in canvas-client space (0 to viewPort.dy)
        float autorollerLineSpeed = 0.0f; // px per second (shared with autoscroll speed)
        u64 autorollerLastTick = 0;       // time base for line animation
        int autorollerCycleCount = 0;     // completed cycles; each advances the reading position one viewport
        float autorollerWheelAccum =
            0.0f; // followup 134 item 3: fractional wheel-notch accumulator (|accum| < WHEEL_DELTA by construction)
        int autorollerDirection = 1; // +1 forward (line descends) / -1 reverse (line ascends); wheel-up/down sets it,
                                     // reset at start (item 1b)
        int autorollerLastVpDy = 0;  // previous tick's viewport height (resize fraction preserve)
        bool autorollerHadModeSwitch = false; // the preview switched the display mode to continuous
        int autorollerSavedMode = 0; // the saved DisplayMode (int — MainWindow.h has no DisplayMode), restored on stop
        // item 4: the blue lag line is being dragged (canvas DOWN sets it, UP clears it;
        // the MOVE branch reads it — tick/paint never do, O is read fresh from prefs)
        bool autorollerLagDragging = false;
        // --- render-path perf (#2 skip-repaint) ---
        // Snapshot of the last NON-SKIPPED tick's inputs. AutorollerContinuousTick skips the
        // band invalidate ONLY while every input below is unchanged AND the line's integer row
        // did not move: the band on screen is then provably identical to what a repaint would
        // produce. invalid=false (default) => a session's first tick always repaints. Epoch =
        // gPageLayoutEpoch (DisplayModel.cpp, bumped by every Relayout: zoom/rotation/mode/
        // trim/media-box/document changes); vp covers scroll/cycle-advance/resize; step covers
        // the lag pref; direction/cycleCount are the tick's own state. When in doubt: repaint.
        bool autorollerSkipValid = false;
        int autorollerSkipVpX = 0;
        int autorollerSkipVpY = 0;
        int autorollerSkipVpDx = 0;
        int autorollerSkipVpDy = 0;
        int autorollerSkipStep = -1;
        int autorollerSkipDir = 0;
        int autorollerSkipCycles = -1;
        int autorollerSkipEpoch = -1;
        // --- render-path perf (#4 cache shifted rects) ---
        // Cached result of the SHIFTED RecalcVisibleParts for the preview band paint
        // (Canvas.cpp OnPaintDocument). Key = (owner dm, viewport, anchor offset, page count,
        // layout epoch): a HIT only when every component matches; any scroll / cycle advance /
        // resize / zoom / relayout / document switch misses and recomputes. Stores the shifted
        // pageOnScreen + visibleRatio per page (1-based); the unshifted restore always
        // recomputes.
        struct PreviewRectsCache {
            DisplayModel* owner = nullptr;
            int vpX = 0;
            int vpY = 0;
            int vpDx = 0;
            int vpDy = 0;
            int offset = 0;
            int pageCount = 0;
            int epoch = -1;
            Vec<Rect> pageOnScreen;
            Vec<float> visibleRatio;
        };
        PreviewRectsCache previewRects;
        // --- end autoroller feature ---
    } autoScroll;
    // Reading-stats webview path: per-window wall-clock reference so two
    // windows don't compute dt from each other's timestamp (ReadingStats.cpp).
    u64 readingStatsLastTick = 0;
    // Per-window sub-second carry accumulators for stats attribution (one
    // accumulator per window so two windows' ticks don't interleave).
    float readingStatsAccumSec = 0.0f;
    float flashcardStatsAccumSec = 0.0f;
    // Track the active document tab's book path for Home page "last read" pin.
    // Updated when the active tab changes to a document tab and when reading/
    // study time is credited. Avoids 1-second timestamp granularity issues.
    Str lastActiveBookPath;
    // --- end auto-scroll feature ---

    // --- trim config dialog state ---
    int trimConfigMode = 0;     // 0 = dialog closed (no lines), 1 = dialog open (visible margin lines)
    int trimConfigDragLine = 0; // 0 = none, 1 = top line, 2 = bottom line
    int trimDragPageNo = 0;     // virtual page the dragged line belongs to (context lines, s28)
    int trimConfigTop = 0;      // pending top distance (page units)
    int trimConfigBottom = 0;   // pending bottom distance (page units)
    bool trimDragging = false;  // true while dragging a red line
    // --- end trim config dialog state ---

    // --- arch tools state ---
    // Ephemeral align result (toolMode 5): not persisted, recomputed per draw,
    // cleared on toggle-off / ESC / doc close. R2 reuses axis + cropRectPage.
    struct AlignLine {
        int pageNo = 0;
        float measuredAngleDeg = 0.0f; // angle vs nearer axis, degrees
        int axis = 0;                  // 0 = vertical, 1 = horizontal
        RectF cropRectPage{};          // page coords, axis-aligned, mediabox W:H preserved
        PointF p1{};
        PointF p2{};
        bool defined = false;
    };
    struct ArchToolsState {
        int toolMode =
            0; // 0=off, 1=scale, 2=measure, 3=radius (3 clicks), 4=reference line (2 clicks), 5=align, 6=page crop
        int unit = 2; // 0=mm,1=cm,2=m,3=in,4=ft

        // Per-page scale state
        struct ArchScaleState {
            int pageNo = 0;
            float scaleFactor = 0.0f;
            float scaleAnchorX = 0.0f;
            float scaleAnchorY = 0.0f;
            bool scaleSet = false;
            bool scaleLineDefined = false;
            float scaleLineP1x = 0.0f;
            float scaleLineP1y = 0.0f;
            float scaleLineP2x = 0.0f;
            float scaleLineP2y = 0.0f;
            int unit = 2;
        };
        Vec<ArchScaleState> scaleStates;

        ArchScaleState& GetScaleForPage(int pn) {
            for (int i = 0; i < len(scaleStates); i++) {
                if (scaleStates[i].pageNo == pn) return scaleStates[i];
            }
            ArchScaleState def;
            def.pageNo = pn;
            def.unit = unit;
            scaleStates.Append(def);
            return scaleStates[len(scaleStates) - 1];
        }

        float scaleFactor = 0.0f; // page units per real unit (legacy, for current page)
        float scaleAnchorX = 0.0f;
        float scaleAnchorY = 0.0f;
        bool scaleSet = false;
        bool scaleLineDefined = false; // true when a scale line has been drawn (for dialog ✅)
        PointF point1;                 // page coords during draw (survives pan/zoom between clicks)
        PointF point2;
        PointF point3;       // radius arc bulge point (mode 3)
        int dragLine = 0;    // 0 none, 1 first point placed, 2 done
        AlignLine alignLine; // ephemeral align result (toolMode 5)
        // Page-crop overlay state (toolMode 6): image-editor-style bounding box in
        // fitz page space (y-down). cropBboxPage is the live box; cleared on Apply /
        // tool switch; full-page mediabox is drawn on activation.
        RectF cropBboxPage{};         // current box, page coords (fitz page space)
        bool cropBboxDefined = false; // true when a box is being shown / edited
        float cropAngle = 0.0f; // crop rotation deg, screen/fitz convention (y-down). Box painted rotated by this;
                                // engine applies rotatedCrop when != 0.
        float cropRotateStartAngle = 0.0f; // angle at rotate-drag press (for delta computation)
        bool cropRotating = false;         // true while a rotate drag (started outside poly) is active
        int cropDragState = 0;             // 0 idle, 1 dragging (resize or move or rotate)
        int cropResizeHandle = 0;          // ResizeHandle cast to int while dragging
        Point cropDragStartScreen{};       // screen pt where the drag started
        RectF cropBboxStartPage{};         // box snapshot at drag start (for revert on ESC)
        bool snap = true;                  // default true
        // Idempotency guard for CmdArchAlign: a second dispatch within ~100ms
        // of the first, with no canvas interaction in between, is a rapid
        // double-post (Edit toolbar check button) and is ignored so a single
        // click leaves align ON (toolMode stays 5).
        u64 alignLastToggleMs = 0;     // GetTickCount64() of last CmdArchAlign dispatch
        u64 alignCanvasInteractMs = 0; // GetTickCount64() of last canvas interaction while align on
        Vec<ArchMeasurement> measurements;
        // Per-document measurements store (not persisted to disk, discarded on close)
        // NOTE: POD by design — the project's Vec<T> copies elements BITWISE
        // (Append/swap-remove), so this struct MUST NOT own anything through
        // ctor/dtor: a dtor on the caller-side local freed the dup'd path
        // right after Append bit-copied it, leaving every entry's path
        // dangling (startup AV in str::Eq, user crash 2026-10-26). Ownership
        // is manual: ArchSaveMeasurementsForCurrentTab dups, nothing frees
        // (strings leak on remove/teardown — negligible, per-doc state).
        struct ArchMeasurementsByDoc {
            Str path;
            Vec<ArchMeasurement> measurements;
        };
        Vec<ArchMeasurementsByDoc> measurementsByDoc;
        // Persistent scale line endpoints in PAGE coordinates (legacy, for current page)
        float scaleLineP1x = 0.0f;
        float scaleLineP1y = 0.0f;
        float scaleLineP2x = 0.0f;
        float scaleLineP2y = 0.0f;
        // Floating scale dialog
        HWND hwndArchScaleDialog = nullptr;
        ArchScaleDialogWnd* scaleDialog = nullptr;
        // Drag tracking for click-click vs click-drag
        Point dragStartPos;
        bool dragMoved = false;
        // New UI: second toolbar (below main toolbar)
        bool on = false;             // second toolbar open + lines visible
        bool eraseMode = false;      // transient: 'e' held + drawing on
        Point mousePos{0, 0};        // track mouse for red erase overlay
        HWND hwndReBar2 = nullptr;   // second toolbar rebar
        HWND hwndToolbar2 = nullptr; // second toolbar
    } archTools;
    // --- end arch tools state ---

    // --- capture tool state ---
    // pageRect is kept in PAGE coords of pageNo (captured at drag start).
    struct CaptureToolState {
        bool on = false;
        int pageNo = 0; // virtual pageNo the rect was captured on
        Point dragStart;
        RectF pageRect;
    } captureTool;
    // --- end capture tool state ---

    // --- flashcard state ---
    // Window/session-level state. Per-document data (cards, study states,
    // page filter) lives in WindowTab::flashcard (FlashcardTabState).
    struct FlashcardState {
        bool on = false;         // flashcard mode active
        bool studyMode = false;  // true when actively studying
        bool revealMode = false; // true when answer is revealed (Space/Enter)
        int currentCardIdx = -1; // index in studyOrder
        // Per-card stats accumulator (seconds, float because ticks are 10ms).
        // WINDOW-level per-card accumulator (reset on advance/rate) — it is a
        // cap, not a per-doc ledger; per-doc attribution happens inside
        // FlashcardStatsAddSeconds via the card's owning tab.
        // Capped at maxPerCardSec: each card contributes at most 60s to the
        // flashcard study-time stats (prevents one hard card inflating stats).
        float studyTimeSec = 0.0f;
        // Real per-tick delta base (GetTickCount64), so crediting matches the
        // USER_TIMER_MINIMUM ~15.6 ms tick instead of assuming 10 ms. Reset to
        // 0 wherever studyTimeSec is reset so a stale base never credits a gap.
        u64 lastStudyTick = 0;
        static constexpr float maxPerCardSec = 60.0f;
        // Keypress->paint instrumentation: timestamp when a rating starts.
        // Set at entry to HandleFlashcardRate and CmdFlashcardDeleteActive;
        // a Canvas.cpp probe (arm/consume) reads it exactly once per rating.
        u64 lastRateTick = 0;
        // Arm/consume flag: set to true when a rating starts; the Canvas.cpp
        // probe measures exactly once when this is true, then clears it.
        bool rateProbePending = false;
        // Deferred bookkeeping (Phase 1): dirty flags + coalesce tick.
        // Flags: kFcDirtyPrune=1, kFcDirtySave=2, kFcDirtySidebar=4.
        u32 dirtyFlags = 0;
        u64 lastBookkeepingTick = 0;
        // Tabs that have pending prune/save work (owned tab of each rated card).
        // Duplicates are suppressed: two quick ratings in the same tab produce one entry.
        Vec<WindowTab*> pendingSaveTabs;
        // session queue: {tab, cardIdx} entries; single-doc sessions carry
        // only the current tab, cross-document sessions carry all this
        // window's PDF tabs
        Vec<FlashcardQueueEntry> studyOrder;
        // study scope: false = current document only, true = all PDF tabs
        // of THIS window (the "global session" mode — tabs of other windows
        // never count)
        bool crossDocSession = false;
        // Documents selected for session study (file paths, same form as
        // tab->filePath). Empty = no restriction (crossDocSession decides
        // scope). Non-empty + crossDocSession off = only these documents;
        // crossDocSession on = all documents (selection ignored). Populated by
        // the filter dialog; honoured in BuildFilteredStudyOrder.
        Vec<Str> sessionDocSelection;
        // Pending background-scroll target: the prewarmer computes it (tab +
        // page + anchor + scrollY at queue time) and the UI thread applies it
        // via FlashcardApplyPendingBgScroll (R2: never mutate dm from the worker
        // thread). Non-null tab = a background scroll is pending. Invalidated by
        // gFcWarmEpoch bumps (tab close, order rebuild, session end — R6).
        WindowTab* bgScrollTab = nullptr;
        LONG bgScrollEpoch = 0;
        int bgScrollPageNo = -1;
        RectF bgScrollAnchor{};   // card bounds in page coords
        int bgScrollYAtQueue = 0; // dm->yOffset() when the target was queued
        bool bgScrollApplied = false;
        // s64-R9p adaptive prewarmer (see Commands_Flashcard.cpp): EWMA of
        // per-advance card-switch cost (ms), updated at the [fc][perf]
        // navigate point; drives the prefetch budget N.
        double cardSwitchMsEwma = 150.0;
        int prewarmFilledForIdx = -1; // idle-pump guard for FlashcardStudyTick
        // Secondary toolbar
        HWND hwndReBarFlashcard = nullptr;
        HWND hwndToolbarFlashcard = nullptr;
        // Lista sidebar (docked right panel, AI-chat pattern)
        HWND hwndListaBox = nullptr;
        LabelWithCloseWnd* listaLabel = nullptr; // title strip (owned)
        HWND hwndListaView = nullptr;            // owner-drawn listbox with 4 columns
        HWND hwndListaHeader = nullptr;          // column-title strip above the list
        Splitter* listaSplitter = nullptr;       // drags the panel width
        int listaDx = 0;                         // applied panel width (0 = default)
        Vec<FcListRow> listaRows;                // per-row state backing the listbox
        // Lista-selected card = the "active" card for the flashcard Delete button
        // (Peru outline on canvas). Cleared on tab switch, Lista close, cards reload.
        int activeListCardIdx = -1;
        WindowTab* activeListCardTab = nullptr;
        // Incremental sidebar update: index in studyOrder of the card whose state
        // changed (rating). -1 = no pending incremental update (full rebuild needed).
        // Set by HandleFlashcardRate / CmdFlashcardDeleteActive, consumed and
        // cleared by FlashcardRunDeferredBookkeeping when it flushes kFcDirtySidebar.
        int listaIncrementalCardIdx = -1;
        WindowTab* listaIncrementalCardTab = nullptr;
        // Floating chapter/bookmark label overlay — OWN window, separate from
        // autoScroll.hwndEtaLabel (the ETA overlay). Bottom-left of canvas so the
        // two overlays never overlap. Created by CreateChapterLabel, destroyed on
        // teardown (Toolbar.cpp ReCreateToolbar).
        HWND hwndChapterLabel = nullptr;
    } flashcard;
    // --- end flashcard state ---

    // Flashcard deferred bookkeeping flag bits (Phase 1).
    constexpr static u32 kFcDirtyPrune = 1;
    constexpr static u32 kFcDirtySave = 2;
    constexpr static u32 kFcDirtySidebar = 4;

    // --- edit tools state ---
    // "Edit" mode (toolbar toggle like Arch Tools / Flashcards). When on,
    // a second toolbar offers +Text / +Img / Crop / Apply; +Img (or Ctrl+V)
    // grabs the clipboard image and the next left-click on the page places it
    // as a Stamp annotation (click-to-place). Clicking an embedded image
    // selects it for in-page crop/resize (bbox overlay with handles); Apply
    // writes all pending image edits back into the PDF.
    struct EditToolsState {
        bool on = false;                       // edit mode active
        struct Pixmap* pendingImage = nullptr; // clipboard image armed for placement (owned)
        HWND hwndReBarEdit = nullptr;          // second toolbar rebar
        HWND hwndToolbarEdit = nullptr;        // second toolbar

        // in-page image editing: one pending edit per touched image
        struct PageImageEdit {
            int pageNo = 0;
            int imageIdx = 0;
            RectF imageRect{}; // original draw rect, page coords (fixed by the content stream)
            RectF content{};   // visible content region within imageRect (bbox of the last Apply)
            RectF bbox{};      // current edit bbox, page coords (always inside imageRect)
            bool changed = false;
            // crop edits are region selections; both crop and resize apply as
            // an image-data swap via ReplaceImageByIdx (page footprint fixed)
            bool crop = false;
            // lazily extracted source image (owned; preview + Apply)
            struct RenderedBitmap* preview = nullptr;
        };
        Vec<PageImageEdit> imageEdits; // pending edits; Apply writes them all
        int selEditIdx = -1;           // selected imageEdit index (or -1)
        // path of the document the edits belong to (owned; drop on tab switch)
        Str editsTabPath{};
        bool cropMode = false; // Crop toggle: darken outside the bbox
        // live drag state
        int dragEditIdx = -1;   // imageEdit index being dragged (or -1)
        int dragEdge = 0;       // 0 = move inside, 1..8 = edge/handle
        PointF dragStartPage{}; // mouse pos (page coords) when the drag began
        RectF dragStartBbox{};  // bbox when the drag began
        // TUMATRA-FORK(s64-R9g): temporary view constraints while edit mode is on.
        // suspended = we turned it off; restore on edit-off iff still off (user
        // re-enabling mid-edit is left alone). Bound to the tab suspended on.
        bool trimSuspended = false;    // marginTrimEnabled was on -> we toggled it off
        bool twoColsSuspended = false; // viewportCropV2Enabled was on -> we toggled it off
        Str suspendTabPath{};          // filePath of the tab suspension was applied to
    } editTools;
    // --- end edit tools state ---

    // --- selection & touch input state ---
    struct SelectionState {
        // true while selecting and when CurrentTab()->selectionOnPage != nullptr
        bool showSelection = false;
        // true while a text selection started by double-clicking a word is being
        // dragged, so the selection extends a word at a time instead of a glyph
        bool selectingByWord = false;
        // a long press with a finger selected a word and put a drag handle under
        // each end of the selection; moving the mouse takes them away again and
        // leaves the selection alone (issue #538)
        bool touchSelHandles = false;
        // the handle a finger currently has hold of, if any
        TouchSelHandle touchSelDragging = TouchSelHandle::None;
        // whether the input sequence in progress came from a finger. Recorded at
        // button-down, where GetMessageExtraInfo() is reliable, because
        // WM_CONTEXTMENU (what a long press turns into) doesn't carry it
        bool lastInputWasTouch = false;
        // where and when the finger went down, to tell a long press from a tap
        Point touchDownPos;
        DWORD touchDownTime = 0;
        // the contact being timed, -1 when no finger is down; a second finger
        // means a gesture, not a press
        int touchPointerId = -1;
        // when a finger was last heard from, to tell a real mouse move from the
        // ones Windows synthesizes around a touch
        DWORD touchLastActivityTime = 0;
        // the hold already selected a word, so the rest of this contact adjusts it
        bool touchLongPressDone = false;
        // Windows raises its own context menu for a held finger after we've acted
        // on the hold; this swallows exactly that one
        bool touchSuppressContextMenu = false;
        // selection rectangle in screen coordinates (only needed while selecting)
        Rect selectionRect;
        // size of the current rectangular selection in document units
        SizeF selectionMeasure;
        // move/resize of an existing rectangular selection (Ctrl+drag region)
        SelectionDragEdge selectionDragEdge = SelectionDragEdge::None;
        // screen rect when the move/resize started (normalized)
        Rect selectionEditOrig;
        // Alt+drag additive selection: regions accumulated from earlier
        // selections, parked here at drag start so each in-flight update can
        // merge them into selectionOnPage (disjoint selections render
        // together and S groups them into one flashcard)
        Vec<SelectionOnPage>* altAccum = nullptr;
        // true while the current drag is an Alt+drag (additive selection)
        bool altSelecting = false;
        // Ctrl+Alt+drag rectangle accumulation: each drag adds a drawn
        // rectangle to this list; previous rectangles stay. 's' creates one
        // flashcard from all accumulated rectangles (image-occlusion use case).
        Vec<SelectionOnPage>* ctrlAltAccum = nullptr;
        // true while the current drag is a Ctrl+Alt+drag (rectangle accumulation)
        bool ctrlAltSelecting = false;
        // true while the current selection is a plain Ctrl+drag rectangle
        // (explicit flag: text-selection glyphs in dm->textSelection->result
        // must not make IsRectangularSelection return false for a real rect sel)
        bool rectSelection = false;
    } selection;
    // --- end selection & touch input state ---

    // virtual controls of the home page (header, view buttons, links, ...)
    struct VirtWndRoot* homeRoot = nullptr;

    // home page thumbnail scrolling
    int homePageScrollY = 0;
    // keyboard-selected home page entry (index into the filtered list),
    // -1 when there's nothing to select. Enter opens it (issue #1136)
    int homePageSelIdx = 0;
    // grid column remembered when Up moves focus from the first thumbnail row
    // into the search box; Down restores it (clamped to the current column count)
    int homePageSearchReturnCol = 0;

    // home page search filter
    HWND hwndHomeSearch = nullptr;
    // remembers the search query while the edit control is destroyed
    // (e.g. when a document tab is active)
    Str homeSearchQuery;

    // Tab system T3: per-window active tab group (owning copy, freed in ~MainWindow)
    Str activeTabGroup;

    bool isToolbarVisible = false;
    // overlay toolbar mode: the toolbar floats over the page (doesn't reserve
    // space) and is only revealed when the mouse is near the top
    bool isToolbarOverlay = false;
    bool toolbarOverlayShown = false;
    // a hide of the overlay toolbar is scheduled (after kDelayToolbarHide)
    bool toolbarOverlayHidePending = false;
    bool isFullScreen = false;
    PresentationMode presentation = PM_DISABLED;
    int windowStateBeforePresentation = 0;

    // --- contrast overlay ---
    HWND hwndContrastOverlay = nullptr;
    bool contrastEnabled = false;
    int contrastOpacity = 50; // 0-100, percentage
    // --- end contrast overlay ---
    bool suppressFrameRedraw = false;
    // whether BeginFrameRedrawSuppression sent WM_SETREDRAW FALSE (it doesn't
    // for a hidden frame: WM_SETREDRAW TRUE would show the window)
    bool frameRedrawSuppressSent = false;

    bool showHomeOverlay = false;

    long nonFullScreenWindowStyle = 0;
    Rect nonFullScreenFrameRect;

    Rect canvasRc; // size of the canvas (excluding any scroll bars)

    // deferred, coalesced UI update (WM_UPDATE_UI; see ScheduleUiUpdate):
    // multiple relayout/repaint requests before the message pump runs are
    // handled in one pass. `layout` is a snapshot of everything that affects
    // frame layout; RelayoutFrame skips when it's unchanged (force a relayout
    // by resetting it to {})
    struct UIState {
        struct Layout {
            Rect rc;
            int presentation = 0;
            bool tabsInTitlebar = false;
            bool isFullScreen = false;
            bool tabsVisible = false;
            bool isToolbarVisible = false;
            bool tocVisible = false;
            bool showFavorites = false;
            // full-window Favorites tab vs. sidebar panel: different geometry
            bool favoritesAsTab = false;
            bool showMenuBarRebar = false;
            bool aiChatVisible = false;
            int aiChatDx = 0;
            bool archToolsOn = false;
            bool flashcardOn = false;
            bool editToolsOn = false;
            bool homeOverlay = false;
            bool fcListVisible = false;
            int fcListDx = 0;
        };
        Layout layout; // last applied layout state
        // desired visibility of the sidebar / AI chat panels; applied
        // (HwndSetVisible) by RelayoutFrame
        bool tocVisible = false;
        bool favVisible = false;
        bool aiChatVisible = false;
        // desired visibility of the flashcard Lista panel (applied by
        // RelayoutFrame; the panel only exists while flashcard mode is on)
        bool fcListVisible = false;
        bool updatePending = false; // a WM_UPDATE_UI is queued
        bool toolbarDirty = false;  // repaint the toolbar on the next update
        bool tabsDirty = false;     // repaint the tab bar on the next update
        bool sidebarDirty = false;  // repaint toc/favorites boxes on the next update
        // RelayoutFrame args for the pending update: updateToolbars is the OR
        // of all pending requests, sidebarDx is last-request-wins (-1 = keep
        // the current sidebar width)
        bool updateToolbars = false;
        int sidebarDx = -1;
    };
    UIState uiState;

    int currPageNo = 0; // cached value, needed to determine when to auto-update the ToC selection

    // User wants the page-info tip (I key / CmdTogglePageInfo). Survives tab
    // switches and visits to Home/About where the notification cannot show
    // (issue #4454); restored when a document tab is active again.
    bool pageInfoWanted = false;

    // overlay scrollbars (used when scrollbars mode is "smart" or "overlay")
    struct OverlayScrollbar* overlayScrollV = nullptr;
    struct OverlayScrollbar* overlayScrollH = nullptr;

    int wheelAccumDelta = 0;
    UINT_PTR delayedRepaintTimer = 0;

    ThreadHandle printThread = nullptr;
    bool printCanceled = false;

    ThreadHandle findThread = nullptr;
    bool findCancelled = false;
    bool findMatchCase = false;
    bool findMatchWholeWord = false;
    // find-as-you-type is debounced: a WM_TIMER on hwndFrame fires the actual
    // search a short while after the last keystroke (see SearchAndDDE.cpp).
    // true while that timer is armed and hasn't fired yet.
    bool findDebouncePending = false;

    // find bar "n / m" match counter (see SearchAndDDE.cpp). The positions of all
    // matches for findCountText are cached so prev/next is instant; a background
    // thread (re)builds the cache when the search term or match-case changes.
    ThreadHandle findCountThread = nullptr;
    AtomicInt findCountEpoch = 0;
    Str findCountText;
    bool findCountMatchCase = false;
    bool findCountMatchWholeWord = false;
    bool findCountValid = false;
    // the scan stopped at kMaxFindCount matches; the real total is higher
    // (shown as "n / m+")
    bool findCountCapped = false;
    void* findCountEngine = nullptr; // engine the cache was built for (compared, never deref'd)
    // (page<<32 | startOffset) of each match, in scan order (the scan starts
    // at the page current at the time and wraps around)
    Vec<u64> findCountPositions;
    // a newer count request that arrived while a scan was running; the running
    // worker picks it up when it finishes (coalesces rapid typing to one scan)
    Str findCountPendingText;
    bool findCountPendingMatchCase = false;
    bool findCountPendingMatchWholeWord = false;
    // per-match positions (and optional snippets for the floating results list);
    // also used by PaintAllFindMatches to highlight every find hit (see SearchAndDDE.cpp)
    Vec<FindMatch> findMatches;
    bool findCountHasSnippets = false;

    // state of in-page find in a browser-hosted (chm / markdown) webview (see
    // SearchAndDDE.cpp BrowserFind* functions); findMatches then holds (page,
    // in-page match index, snippet) built from the webview's all-pages sweep
    int browserFindGen = 0;         // generation; JS echoes it so stale async results are dropped
    int browserFindPageCurrent = 0; // 1-based current match on the current page (0: none)
    int browserFindCurrent = -1;    // index into findMatches of the current match (-1: none)
    int browserFindTotal = -1;      // total matches across all pages (-1: sweep not done)
    Str browserFindTerm;            // owned; the term the current md find ran with

    ILinkHandler* linkHandler = nullptr;
    // keyboard link following: when on, visible links are numbered 1..9 and
    // pressing a digit follows that link (see LinkFollow.cpp)
    bool linkFollowActive = false;
    Vec<KeyboardLinkTarget> linkFollowTargets;

    // keyboard text selection: a caret you move with the arrow keys to select
    // text without the mouse (see SelectTextKeyboard.cpp)
    bool textSelectModeActive = false;
    // in visual mode plain movement extends the selection (like Shift+arrows)
    bool textSelectModeVisual = false;
    bool textSelectCaretVisible = true; // toggled by the blink timer
    int textSelectPage = 0;             // caret position, 0 if not set yet
    int textSelectGlyph = 0;
    int textSelectAnchorPage = 0; // where the selection started
    int textSelectAnchorGlyph = 0;

    IPageElement* linkOnLastButtonDown = nullptr;
    Str urlOnLastButtonDown;
    Annotation* annotationUnderCursor = nullptr;
    RefHoverState* refHover = nullptr;
    // highlight rectangle for element under cursor during context menu (in page coordinates)
    RectF contextMenuHighlightRect;
    int contextMenuHighlightPageNo = 0;
    Point contextMenuPt;
    bool contextMenuPtValid = false;
    HBRUSH brControlBgColor = nullptr;

    DocControllerCallback* cbHandler = nullptr;

    // Smooth mouse-wheel scrolling: exponential chase of scrollTargetY.
    // scrollAnimY is sub-pixel; only integer steps are applied to the view.
    int scrollTargetY = 0;
    double scrollAnimY = 0;
    LARGE_INTEGER scrollAnimLastTime{};
    bool scrollAnimActive = false;
    bool scrollAnimHiResTimer = false; // timeBeginPeriod(1) while animating
    int scrollAnimLastAppliedY = 0;    // track last applied integer Y position

    // suppress Read Aloud user-scroll detection during programmatic follow scrolling
    mutable bool readAloudScrollFromCode = false;

    /* when doing a forward search, the result location is highlighted with
     * rectangular marks in the document. These variables indicate the position of the markers
     * and whether they should be shown. */
    struct {
        bool show = false; // are the markers visible?
        Vec<Rect> rects;   // location of the markers in user coordinates
        int page = 0;
        int hideStep = 0; // value used to gradually hide the markers
    } fwdSearchMark;

    StressTest* stressTest = nullptr;

    TouchState touchState;

    FrameRateWnd* frameRateWnd = nullptr;

    ReadAloudPlaybackBar* readAloudPlaybackBar = nullptr;

    // small floating toolbar shown after a text selection in fixed-page
    // floating selection actions bar (controlled by the SelectionToolbar setting)
    SelectionToolbar* selectionToolbar = nullptr;
    // a debounced show of the selection toolbar is waiting on its timer
    bool selectionToolbarShowPending = false;

    // set at the beginning of CloseWindow() to prevent
    // processing commands while closing (e.g. reentrancy
    // via modal dialogs pumping messages)
    bool isBeingClosed = false;

    SumatraUIAutomationProvider* uiaProvider = nullptr;

    void UpdateCanvasSize();
    Size GetViewPortSize() const;
    void RedrawAll(bool update = false) const;
    void RedrawAllIncludingNonClient() const;

    void ChangePresentationMode(PresentationMode mode);
    bool InPresentation() const;

    void Focus() const;

    void ToggleZoom() const;
    void MoveDocBy(int dx, int dy) const;

    void ShowToolTip(Str text, Rect& rc, bool multiline = false) const;
    void ShowToolTipAt(Str text, const Rect& rc, Point screenPos, bool multiline = false, int maxRightScreen = 0) const;
    void DeleteToolTip() const;

    bool CreateUIAProvider();

    // Arch Tools per-document measurements
    void ArchSaveMeasurementsForCurrentTab();
    void ArchRestoreMeasurementsForTab(WindowTab* tab);
    void ArchClearMeasurementsForPath(Str path);
};
// Flashcard bookkeeping flush (called from tab close / app exit / tab switch).
void FlashcardFlushBookkeeping(MainWindow* win);

// Flush ONLY the save part (kFcDirtySave) without pruning and without clearing kFcDirtyPrune.
// Used before user-cancellable prompts (e.g., "Save changes?" in CloseTab).
void FlashcardFlushBookkeepingSaveOnly(MainWindow* win);

void SetWebviewsHiddenForHomeOverlay(MainWindow* win);

bool HasOpenedDocuments(MainWindow*);
void UpdateControlsColors(MainWindow*);
void ScheduleRepaint(MainWindow*, int delay);
// Scroll strip repaint (PA2): after a pure viewPort scroll, shift the previous
// frame with ScrollWindowEx and invalidate only the exposed strip instead of
// the whole canvas. Falls back to ScheduleRepaint when anything screen-anchored
// is drawn on the canvas. See MainWindow.cpp.
void ScrollStripRepaint(MainWindow* win, int dx, int dy);
void CreateMovePatternLazy(MainWindow*);
void ClearMouseState(MainWindow*);
bool IsRightDragging(MainWindow*);
MainWindow* FindMainWindowByTab(WindowTab*);
MainWindow* FindMainWindowByHwnd(HWND);
bool IsMainWindowValid(MainWindow*);
bool IsWindowTabValid(WindowTab*);
extern Vec<MainWindow*> gWindows;
void HighlightTab(MainWindow*, WindowTab*);
HWND GetHwndForNotification();

void RelayoutCaption(MainWindow* win);
void OpenSystemMenu(MainWindow* win);

Str CleanRemoteDestName(Str destName);
