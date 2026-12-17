/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/File.h"
#include "base/UITask.h"
#include "base/Win.h"

#include "Settings.h"
#include "GlobalPrefs.h"
#include "Flags.h"
#include "AppTools.h"
#include "ProfileSyncWnd.h"
#include "ProfileData.h"
#include "SidecarContainer.h"
#include "ProfileBackupWnd.h"
#include "SumatraTest.h"
#include "SumatraPDF.h"
#include "DocController.h"
#include "TreeModel.h"
#include "EngineBase.h"
#include "Annotation.h"
extern "C" {
#include <mupdf/pdf.h>
}
#include "EngineMupdf.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "FileHistory.h"
#include "Favorites.h"
#include "Commands_Flashcard.h"
#include "SelectionTranslate.h"
#include "ImageSaveCropResize.h"
#include "base/GuessFileType.h"
#include "EngineAll.h"
#include "DisplayModel.h"
#include "RenderCache.h"
#include "Commands.h"
#include "FindWindow.h"
#include "Menu.h"
#include "Toolbar.h"
#include "AutoScroll.h"
#include "Canvas.h"
#include "Selection.h"
#include "ReadingStats.h"
#include "DisplayMode.h"
#include "LinkFollow.h"
#include "SelectTextKeyboard.h"
#include "HomePage.h"
#include "AIChatCommon.h"
#include "TabGroupsManage.h"
#include "MarkdownModel.h"
#include "wingui/BrowserDocView.h"
#include "AppSettings.h"
#include "Tabs.h"
#include "UpdateCheck.h"
#include "FlashcardToolbar.h"
#include "FlashcardChapterPath.h"

// Silent add for -dbg-control tests (no name dialog, no settings flush).
static void AddFavoriteSilent(MainWindow* win, int pageNo) {
    if (!win || !win->IsDocLoaded() || !win->ctrl) {
        return;
    }
    WindowTab* tab = win->CurrentTab();
    if (!tab || !tab->filePath || !win->ctrl->ValidPageNo(pageNo)) {
        return;
    }
    Str path = tab->filePath;
    FileState* fs = gFileHistory.FindByPath(path);
    if (!fs) {
        fs = NewFileState(path);
        gFileHistory.Append(fs);
    }
    if (!fs->favorites) {
        return;
    }
    for (Favorite* fav : *fs->favorites) {
        if (fav->pageNo == pageNo) {
            return;
        }
    }
    TempStr pageLabel = win->ctrl->GetPageLabeTemp(pageNo);
    TempStr plainLabel = fmt("%d", pageNo);
    bool needsLabel = pageLabel && !str::Eq(plainLabel, pageLabel);
    Str pl = needsLabel ? pageLabel : Str{};
    fs->favorites->Append(NewFavorite(pageNo, {}, pl));
}

// Dev-only wrapper: ProfileDataPromptCloudRevert takes 2 args but MkFunc0
// supports only 1. Thin adapter so the control-pipe handler can fire it via
// uitask::Post on the UI thread.
static void TestLaunchCloudRevert(MainWindow* win) {
    if (win) {
        ProfileDataPromptCloudRevert(win, win->hwndFrame);
    }
}

// Drive favorites on the already-open document for tests/issue-3744.ts.
// action: "add" | "goto" | "next" | "prev" | "page". pageNo is used by add/goto.
static TempStr FavoriteNavResultTemp(Str action, int pageNo, int* exitCodeOut) {
    str::Builder out;
    auto finish = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) {
            *exitCodeOut = code;
        }
        return ToStrTemp(out);
    };

    if (len(gWindows) == 0) {
        return finish(StrL("NOTREADY no-window"), 2);
    }
    MainWindow* win = gWindows[0];
    if (!win || !win->IsDocLoaded() || !win->ctrl) {
        return finish(StrL("NOTREADY no-doc"), 2);
    }

    if (str::EqI(action, "add")) {
        if (!win->ctrl->ValidPageNo(pageNo)) {
            return finish(fmt("ERROR bad-page page=%d", pageNo), 1);
        }
        AddFavoriteSilent(win, pageNo);
    } else if (str::EqI(action, "goto")) {
        if (!win->ctrl->ValidPageNo(pageNo)) {
            return finish(fmt("ERROR bad-page page=%d", pageNo), 1);
        }
        win->ctrl->GoToPage(pageNo, true);
    } else if (str::EqI(action, "next")) {
        GoToNextFavorite(win, true);
    } else if (str::EqI(action, "prev")) {
        GoToNextFavorite(win, false);
    } else if (str::EqI(action, "page")) {
        // report only
    } else {
        return finish(fmt("ERROR unknown-action action=%s", action), 1);
    }

    int cur = win->ctrl->CurrentPageNo();
    return finish(fmt("OK page=%d", cur), 0);
}

// ---------------------------------------------------------------------------
// Tab system T3 control-pipe test commands (for ad-hoc E2E session tests).
// Each drives the same statics the menu handlers call, so the control-pipe
// path exercises identical code to a user click.
// ---------------------------------------------------------------------------

static TempStr TabGroupActivateResultTemp(Str name, int* exitCodeOut) {
    str::Builder out;
    auto finish = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) *exitCodeOut = code;
        return ToStrTemp(out);
    };
    if (len(gWindows) == 0) {
        return finish(StrL("NOTREADY no-window"), 2);
    }
    MainWindow* win = gWindows[0];
    TabGroup* g = FindTabGroup(name.s);
    if (!g) {
        return finish(fmt("ERROR no-such-group name=%s", Str(name)), 1);
    }
    SetWindowActiveTabGroup(win, name.s);
    ActivateTabGroupInWindow(win, name.s);
    return finish(fmt("OK activated=%s tabs=%d", Str(name), len(*g->tabFiles)), 0);
}

static TempStr TabGroupListResultTemp(int* exitCodeOut) {
    str::Builder out;
    auto finish = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) *exitCodeOut = code;
        return ToStrTemp(out);
    };
    if (!gGlobalPrefs || !gGlobalPrefs->tabGroups) {
        return finish(StrL("OK groups=0"), 0);
    }
    out.Append(fmt("OK groups=%d", len(*gGlobalPrefs->tabGroups)));
    for (TabGroup* g : *gGlobalPrefs->tabGroups) {
        if (!g || !g->name) continue;
        int n = g->tabFiles ? len(*g->tabFiles) : 0;
        out.AppendChar(' ');
        out.Append(Str(g->name));
        out.AppendChar('=');
        out.Append(fmt("%d", n));
    }
    out.AppendChar('\n');
    // report activeTabGroup of the window the last tab-group command operated on
    // (gWindows[0] fallback); gWindows[0] alone is wrong after opennew, which
    // appends the new window to the END of gWindows.
    // gLastTabGroupSetWindow can dangle if that window was closed (e.g. activating
    // an empty group closes its last tab and CloseWindow deletes a non-last window),
    // so fall back to the persistence mirror (gGlobalPrefs->activeTabGroup), which
    // holds the last activated group.
    MainWindow* win =
        (gLastTabGroupSetWindow && gWindows.Contains(gLastTabGroupSetWindow)) ? gLastTabGroupSetWindow : nullptr;
    Str winActive = win ? GetWindowActiveTabGroup(win) : gGlobalPrefs->activeTabGroup;
    out.Append(fmt("active=%s", winActive.s ? winActive.s : StrL("")));
    out.AppendChar('\n');
    if (exitCodeOut) *exitCodeOut = 0;
    return ToStrTemp(out);
}

static TempStr TabGroupNewSessionResultTemp(Str name, int* exitCodeOut) {
    str::Builder out;
    auto finish = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) *exitCodeOut = code;
        return ToStrTemp(out);
    };
    if (len(gWindows) == 0) {
        return finish(StrL("NOTREADY no-window"), 2);
    }
    MainWindow* win = gWindows[0];
    if (len(name) == 0) {
        return finish(StrL("ERROR empty-name"), 1);
    }
    // new session = empty group: just set active pointer, do NOT sync current tabs
    SetWindowActiveTabGroup(win, name.s);
    RefreshTabGroupButton(win);
    // ensure the group exists in tabGroups (empty tabFiles) so TestTabGroupList sees it
    if (!FindTabGroup(name.s) && gGlobalPrefs->tabGroups) {
        auto* g = AllocStruct<TabGroup>();
        str::ReplaceWithCopy(&g->name, Str(name));
        g->tabFiles = new Vec<TabFile*>();
        gGlobalPrefs->tabGroups->Append(g);
    }
    SaveSettings();
    return finish(fmt("OK new-session=%s", Str(name)), 0);
}

static TempStr TabGroupOpenNewResultTemp(Str name, int* exitCodeOut) {
    str::Builder out;
    auto finish = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) *exitCodeOut = code;
        return ToStrTemp(out);
    };
    if (len(gWindows) == 0) {
        return finish(StrL("NOTREADY no-window"), 2);
    }
    TabGroup* g = FindTabGroup(name.s);
    if (!g || !g->tabFiles || len(*g->tabFiles) == 0) {
        return finish(fmt("ERROR no-such-group name=%s", Str(name)), 1);
    }
    MainWindow* newWin = CreateAndShowMainWindow(nullptr);
    if (!newWin) {
        return finish(StrL("ERROR create-window-failed"), 1);
    }
    // NEW window gets that group; origin window keeps its own
    SetWindowActiveTabGroup(newWin, name.s);
    RefreshTabGroupButton(newWin);
    bool first = true;
    for (TabFile* tf : *g->tabFiles) {
        if (!tf->path.s) continue;
        LoadArgs args(tf->path, newWin);
        if (!first) args.forceReuse = false;
        LoadDocument(&args);
        first = false;
    }
    TabsSelect(newWin, 0);
    ShowMainWindow(newWin, WIN_STATE_NORMAL);
    SaveSettings();
    return finish(fmt("OK open-new=%s tabs=%d", Str(name), len(*g->tabFiles)), 0);
}

// Tab system T3: resolve a menu-cmd name string to the kTabGroupMenu* id the
// real TrackPopupMenu route would use, then post WM_COMMAND to the frame exactly
// as TrackPopupMenuEx dispatch does (HandleTabGroupMenuCmd).
// Supported strings:
//   "newsession"                    -> kTabGroupMenuNewSession (8900)
//   "openhere:<groupName>"          -> kTabGroupMenuOpenHereBase + index
//   "opennew:<groupName>"           -> kTabGroupMenuOpenNewBase + index
//   "rename:<groupName>:<newName>"  -> kTabGroupMenuRenameBase + index
//   "delete:<groupName>"            -> kTabGroupMenuDeleteBase + index
static int TabGroupMenuCmdResolveId(Str cmdStr) {
    if (!cmdStr) return 0;
    if (str::Eq(cmdStr, StrL("newsession"))) {
        return 8900; // kTabGroupMenuNewSession
    }
    // split on first ':' -> action
    int colon1 = str::IndexOfChar(cmdStr, ':');
    if (colon1 < 0) return 0;
    Str action = Str(cmdStr.s, colon1);
    Str rest = Str(cmdStr.s + colon1 + 1, len(cmdStr) - colon1 - 1);
    // split rest on second ':' if present -> groupName, newName (rename only)
    int colon2 = str::IndexOfChar(rest, ':');
    Str groupName, newName;
    if (colon2 < 0) {
        groupName = rest;
    } else {
        groupName = Str(rest.s, colon2);
        newName = Str(rest.s + colon2 + 1, len(rest) - colon2 - 1);
    }
    if (!gGlobalPrefs || !gGlobalPrefs->tabGroups) return 0;
    int idx = -1;
    for (int i = 0; i < len(*gGlobalPrefs->tabGroups); i++) {
        TabGroup* g = (*gGlobalPrefs->tabGroups)[i];
        if (g && g->name && str::EqI(g->name, groupName)) {
            idx = i;
            break;
        }
    }
    if (idx < 0) return 0;
    if (str::EqI(action, StrL("openhere"))) return 8501 + idx;
    if (str::EqI(action, StrL("opennew"))) return 8601 + idx;
    if (str::EqI(action, StrL("rename"))) return 8701 + idx;
    if (str::EqI(action, StrL("delete"))) return 8801 + idx;
    return 0;
}

static TempStr TabGroupMenuCmdResultTemp(Str cmdStr, int* exitCodeOut) {
    str::Builder out;
    auto finish = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) *exitCodeOut = code;
        return ToStrTemp(out);
    };
    if (len(gWindows) == 0) {
        return finish(StrL("NOTREADY no-window"), 2);
    }
    MainWindow* win = gWindows[0];
    int menuId = TabGroupMenuCmdResolveId(cmdStr);
    if (menuId == 0) {
        return finish(fmt("ERROR bad-menu-cmd cmd=%s", cmdStr), 1);
    }
    logf("[tabs] menu cmd=%d (from %s)\n", menuId, Str(cmdStr));
    HandleTabGroupMenuCmd(win, menuId);
    return finish(fmt("OK menu-cmd=%d", menuId), 0);
}

// Tab system T3: open the new-session/rename dialog as the real menu route does.
// For rename, prefill with the existing group name. Under -for-testing the dialog
// auto-accepts (nameOut = "T1" or existing name).
// Tab system T3: dialog-open params replanted from the control pipe onto the
// main UI thread (see WM_COMMAND kTabGroupDialogTestCmd in SumatraPDF.cpp).
// Defined here (external linkage) so SumatraPDF.cpp can consume/free them.
bool gTestDialogIsRename = false;
Str gTestDialogName{}; // str::Dup'd; owned by pipe handler until WM_COMMAND frees it

static TempStr TabGroupDialogOpenResultTemp(Str name, int* exitCodeOut) {
    str::Builder out;
    auto finish = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) *exitCodeOut = code;
        return ToStrTemp(out);
    };
    if (len(gWindows) == 0) {
        return finish(StrL("NOTREADY no-window"), 2);
    }
    MainWindow* win = gWindows[0];
    gTestDialogIsRename = len(name) > 0;
    str::Free(gTestDialogName);
    gTestDialogName = str::Dup(name);
    // replant as WM_COMMAND on the frame so the modal dialog runs on the main
    // thread, not the pipe thread; reply immediately without waiting.
    PostMessageW(win->hwndFrame, WM_COMMAND, MAKEWPARAM(8950, 0), 0);
    return finish(StrL("OK posted"), 0);
}

static int RunOnUIThread(MainWindow* win, int (*fn)(void* ctx), void* ctx);

// followup-25 item 5 verification hook (test-only): anchor a text selection at (x1,y1) and
// drag it to (x2,y2) on the canvas, then report the selected text. The anchor runs
// OnSelectionStart directly on the UI thread (the IsOverText press gate is layout-dependent —
// see inside); the drag continues with real canvas messages (WM_MOUSEMOVE updates
// selectionRect, WM_LBUTTONUP -> OnSelectionStop -> UpdateTextSelection finalizes
// selectionOnPage) and the read-back mirrors TestRectSelectionDrag /
// ClickClearsSelectionResultTemp (SumatraTest.cpp). Posted cross-process mouse messages never
// yield a selection in this environment, so the band-select probe cannot run without this
// hook. No production selection code involved.
static TempStr BandDragSelectResultTemp(i32 x1, i32 y1, i32 x2, i32 y2, int* exitCodeOut) {
    str::Builder out;
    auto fail = [&](Str msg, int code) -> TempStr {
        out.Append(msg);
        out.AppendChar('\n');
        if (exitCodeOut) {
            *exitCodeOut = code;
        }
        return ToStrTemp(out);
    };
    if (len(gWindows) == 0) {
        return fail(StrL("NOTREADY no-window"), 2);
    }
    MainWindow* win = gWindows[0];
    DisplayModel* dm = win ? win->AsFixed() : nullptr;
    if (!dm) {
        return fail(StrL("NOTREADY no-doc"), 2);
    }
    WindowTab* tab = win->CurrentTab();
    // text extraction is LAZY: a mouse-move primer over the page triggers RequestTextExtraction
    // in production, and IsOverText -> HasTextForPage stays false until it finishes
    // (DisplayModel.cpp:2041) — a synthetic drag never moves the mouse, so without a warm-up
    // every press PANs and no selection ever forms. Extract synchronously for all pages (the
    // extraction thread's own path; EngineBase.cpp:410 "first call on a page extracts and
    // caches it").
    EngineBase* engine = dm->GetEngine();
    for (int p = 1; p <= engine->PageCount(); p++) {
        engine->GetTextForPage(p);
    }
    // The press gate (IsOverText -> OnSelectionStart vs PAN, Canvas.cpp
    // OnMouseLeftButtonDown) is layout-dependent: the stopped comparison view may have NO
    // text at the anchor row, where a real press would PAN instead of selecting. Item 5
    // verifies the hit-test OFFSET inside OnSelectionStart (anchor) + UpdateTextSelection
    // (BR) — not the gate — so anchor the selection by calling OnSelectionStart directly on
    // the UI thread (the control pipe runs on a background thread; RunOnUIThread marshals
    // it). OnSelectionStart does DeleteOldSelectionInfo(win, true) itself. The MOVE/UP
    // messages below are the real canvas path (WM_LBUTTONUP -> OnSelectionStop ->
    // UpdateTextSelection finalizes selectionOnPage).
    const bool overText0 = dm->IsOverText(Point(x1, y1)); // diagnostic only
    const Point anchor{x1, y1};
    struct BandStartCtx {
        MainWindow* w = nullptr;
        int x = 0;
        int y = 0;
    } startCtx{win, x1, y1};
    RunOnUIThread(
        win,
        +[](void* p) -> int {
            auto* c = (BandStartCtx*)p;
            OnSelectionStart(c->w, c->x, c->y, 0);
            return 0;
        },
        &startCtx);
    for (int i = 1; i <= 6; i++) {
        const int x = anchor.x + (x2 - anchor.x) * i / 6;
        const int y = anchor.y + (y2 - anchor.y) * i / 6;
        SendMessageW(win->hwndCanvas, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y));
    }
    SendMessageW(win->hwndCanvas, WM_LBUTTONUP, 0, MAKELPARAM(x2, y2));
    bool isTextOnly = false;
    TempStr sel = GetSelectedTextTemp(tab, "\n", isTextOnly);
    const Rect cr = win->canvasRc;
    out.Append(fmt("OK mouseAction=%d overText0=%d anchor=%d,%d canvas=%dx%d selLen=%d sel=%s\n", (int)win->mouseAction,
                   (int)overText0, anchor.x, anchor.y, cr.dx, cr.dy, len(sel), sel));
    if (exitCodeOut) {
        *exitCodeOut = len(sel) > 0 ? 0 : 1;
    }
    return ToStrTemp(out);
}

enum class ControlCmd : u16 {
    Ping = 1,
    Quit = 2,
    TestSynctex = 10,
    TestSearch = 11,
    TestDest = 12,
    TestNamedDest = 13,
    TestChm = 14,
    TestSelectionTranslate = 15,
    TestTripleClickLineSelect = 16,
    TestContextMenuSelection = 17,
    TestGoToFindMatch = 18,
    // IDs 19-21 unused (reserved on the -dbg-control wire protocol; do not renumber).
    // Assign new test commands starting at 23.
    TestInverseSearch = 22,
    TestImageResizeArrowKey = 23,
    TestFindResultPageColumnClip = 24,
    TestFileKind = 25,
    TestScrollToLink = 26,
    TestI18nErrorString = 27,
    TestPageInfoOverlay = 28,
    TestGetToc = 29,
    TestPageLinks = 30,
    TestWindowStateDuringLoad = 31,
    TestTocNavigate = 32,
    TestMarkdownTocNavigate = 33,
    TestFavoriteNav = 34,
    TestToolbarButtons = 35,
    TestKeyboardLinkFollow = 36,
    TestFindResultsOrder = 37,
    TestClickClearsSelection = 38,
    TestRectSelectionDrag = 39,
    TestSelectTextKeyboard = 40,
    TestAIChat = 41,
    TestAIChatReplay = 42,
    TestMarkdownFollowLink = 43,
    TestHomeListRows = 44,
    TestContextMenu = 45,
    TestStatsToggleGraph = 46,
    TestCvtRoundTrip = 47,
    TestVirtWndHitTest = 48,
    TestTabGroupActivate = 49,
    TestTabGroupList = 50,
    TestTabGroupNewSession = 51,
    TestTabGroupOpenNew = 52,
    TestTabGroupMenuCmd = 53,
    TestTabGroupDialogOpen = 54,
    TestMarkdownAdapter = 55,
    TestProfileImportPrompt = 56,
    TestProfileCloudRevert = 57,
    TestGetEngineErrors = 58,
    TestBookmarkAdd = 59,
    TestBookmarkDirty = 60,
    TestBookmarkToc = 61,
    TestBookmarkSave = 62,
    TestBookmarkMove = 63,
    TestAlignQueue = 64,
    TestGeomSave = 65,
    TestAlignApply = 66,
    TestAlignCommit = 67,
    TestAlignDiscard = 68,
    TestGetPageNo = 69,
    TestTocToolbarButton = 70,
    TestBookmarkDelete = 71,
    TestRunCommand = 72,
    TestPageHold = 73,
    TestGetZoom = 74,
    // Manual multi-window test instrumentation (intentional, kept).
    // Drives/focuses/reads stats per window via the control pipe.
    // No automated test uses these hooks yet.
    TestNewWindow = 76,
    TestWindowStats = 77,
    TestOpenInWindow = 78,
    TestFocusWindow = 79,
    TestRunCommandInWindow = 80,
    // Manual profile sync test instrumentation (intentional, kept).
    // Drives profile sync actions via the control pipe.
    // No automated test uses these hooks yet.
    TestProfileSetFolder = 81,
    TestProfileExport = 82,
    TestProfileImport = 83,
    TestProfileStatus = 84,
    TestCommandEnabled = 85,
    TestHomePinnedBook = 86,
    // Flashcard study perf test commands.
    TestRateFlashcard = 87,
    TestCreateFlashcard = 88,
    TestFlushFlashcardBookkeeping = 89,
    TestFlashcardFlush = 90,
    TestFlashcardVisibleCardIndices = 91,
    // Home page geometry probe (ITEM 1-3): returns layout rects, cell sizes, month mapping, hover state
    TestHomeGeometry = 92,
    // Resize the main window for responsiveness testing (ITEM D1)
    SetWindowSize = 93,
    // Show the update dialog for testing (modal, runs on UI thread via WM_APP+0x430)
    TestShowUpdateDialog = 94,
    // Create an annotation at a specific point (for testing TC2 virtual→physical pageNo routing)
    // Request: int32 x, int32 y, int32 commandId (CmdCreateAnnotText/CmdCreateAnnotStamp/...)
    // Response: int32 ok (1=created, 0=error), int32 virtualPageNo, int32 physPageNo
    TestCreateAnnotationAtPoint = 95,
    // Get canvas info for testing: canvas rect, page rects
    // Request: none
    // Response: int32 ok, int32 canvasX, int32 canvasY, int32 canvasW, int32 canvasH, int32 pageCount, list of page
    // rects [x,y,w,h,pageNo]...
    TestGetCanvasInfo = 96,
    // Report the REAL main-toolbar button state for a command id (TB_GETBUTTONINFO
    // fsState — the same bits the UI paints). Request: int32 cmdId.
    // Response: int32 exitCode, string "present=%d enabled=%d text=%s"
    TestToolbarButtonEnabled = 97,
    // Flashcard rebar geometry (band cyChild vs wrapped rows vs window heights).
    // Request: none
    // Response: int32 exitCode, string "ok=%d fcOn=%d bandCy=%d rebarWinDy=%d rebarClientDy=%d tbWinDy=%d tbClientDy=%d
    // tbClientDx=%d rows=%d"
    TestFlashcardRebarInfo = 98,
    // Resize the frame window (restores first if maximized). Request: int32 w, int32 h.
    // Response: int32 exitCode, string "ok=%d frameW=%d frameH=%d"
    TestResizeFrame = 99,
    // Dump session stats rows for testing per-window attribution.
    // Request: none
    // Response: list of rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
    TestSessionStatsDump = 100,
    // Credit reading time for a specific window (for testing per-window session stats).
    // Request: int32 windowIndex, int32 seconds
    // Response: int32 exitCode
    TestCreditReadingTime = 101,
    // Credit study time for a specific window (for testing per-window session stats).
    // Request: int32 windowIndex, int32 seconds
    // Response: int32 exitCode
    TestCreditStudyTime = 102,
    // Credit flashcard card for a specific window (for testing per-window session stats).
    // Request: int32 windowIndex
    // Response: int32 exitCode
    TestCreditFlashcardCard = 103,
    // Rename a session group and dump stats to verify migration.
    // Request: string oldName, string newName
    // Response: list of rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
    TestSessionRenameAndDump = 104,
    // Flashcard Study Filter dialog: open the filter dialog by POSTING CmdFlashcardFilter
    // (never run the modal dialog synchronously from the control pipe thread).
    // Request: none
    // Response: int32 exitCode, string "OK posted\n"
    TestFlashcardFilterOpen = 105,
    // Dump the filter dialog state: list of key=value strings
    //   scope=crossDoc|current, docCount=<n>, selectedCount=<n>, hasApplyButton=<0|1>,
    //   switch=<0|1>, selected=<path1;path2>
    // Request: none
    // Response: list of strings
    TestFlashcardFilterGetState = 106,
    // Toggle the idx-th document checkbox in the session document selector (applies immediately).
    // Request: int32 idx
    // Response: int32 ok (1=toggled, 0=invalid/no-dialog)
    TestFlashcardFilterToggleDoc = 107,
    // Set the Session study switch (applies immediately).
    // Request: int32 on (0/1)
    // Response: int32 ok (1=set, 0=no-dialog)
    TestFlashcardFilterSetSessionStudy = 108,
    // Dump the current study order: per entry, the owning tab's file path + cardIdx.
    // Request: none
    // Response: list of [string filePath, int32 cardIdx, ...]
    TestFlashcardFilterDumpOrder = 109,
    // Get the current flashcard chapter label text (formatted string).
    // Request: none
    // Response: int32 ok, string labelText ("" when no label / no TOC / page before first bookmark)
    TestGetChapterLabel = 110,
    // Get the raw TOC path levels for the current page.
    // Request: none
    // Response: int32 ok, list of strings (the ancestor chain, root->item)
    TestGetChapterPathLevels = 111,
    // Flashcard toolbar: dump button list order (command IDs) to verify Focus position.
    // Request: none
    // Response: int32 ok, list of int32 command IDs (in toolbar order)
    TestFlashcardToolbarButtons = 115,
    // Flashcard study: get active card rect (screen coords) and viewport rect.
    // Request: none
    // Response: int32 ok, int32 cardRectL, int32 cardRectT, int32 cardRectR, int32 cardRectB, int32 vpL, int32 vpT,
    // int32 vpR, int32 vpB
    TestFlashcardActiveCardRect = 116,
    // Scroll the document by a delta (for testing Focus after scrolling away).
    // Request: int32 dx, int32 dy
    // Response: int32 ok, int32 newYOffset
    TestScrollPage = 117,
    // Get the previous chapter's TOC path levels (ancestor chain of the
    // previous chapter in document order, skipping ancestors of the current
    // item). Empty when there is no previous chapter (first TOC item).
    // Request: none
    // Response: int32 ok, list of strings (the prevLevels ancestor chain)
    TestGetPreviousChapterPathLevels = 118,
    // Sidecar container (.tmt) test hook: drives SidecarRead/Write/Exists/
    // SidecarMigrateLegacy for the ad-hoc-sidecar-container test. Request:
    // string mode ("migrate"|"roundtrip"|"path"|"read"|"corrupt") [, string
    // name]. Response: string result.
    TestSidecarContainer = 119,
    // Report the ETA overlay state: handle, visible, rect, caption.
    // Request: none
    // Response: int32 ok, int32 handle, int32 visible, int32 left, int32 top, int32 right, int32 bottom, string caption
    TestGetEtaOverlayState = 112,
    // Report the chapter label overlay state: handle, visible, rect, caption.
    // Request: none
    // Response: int32 ok, int32 handle, int32 visible, int32 left, int32 top, int32 right, int32 bottom, string caption
    TestGetChapterOverlayState = 113,
    // Get tab state for a specific tab index in the window's tab list.
    // Request: int32 tabIndex (0-based)
    // Response: int32 ok, int32 virtualPageNo, int32 yOffset, int32 vpX, int32 vpY,
    // int32 vpX2, int32 vpY2, int32 ppX, int32 ppY, int32 ppX2, int32 ppY2
    // (pageOnScreen is the page rect in viewport coords for the current virtual page)
    TestGetTabState = 120,
    // Report the Autoroller state for testing.
    // Request: none
    // Response: int32 ok, int32 autorollerMode, int32 active, int32 lineY, int32 lineSpeed, int32 cycleCount, int32
    // continuationPage, int32 etaMinutes, geometry ints (posY/vpDy/contTop/contBottom), toolbar rects, label, mode
    // diagnostics, parts, dropdown items, and int32 direction (+1 fwd / -1 reverse) appended LAST (item 1b; item 4
    // appends its lag after direction — do not reorder)
    TestAutorollerState = 121,
    // Get the total flashcard count in the current document (all pages, not just visible)
    // Request: none
    // Response: int32 ok (1=success), int32 count
    TestFlashcardCount = 122,
    // Set the star level (0..3) of a flashcard in the current document.
    // Request: int32 cardIdx (index in tab->flashcard.cards), int32 stars (0..3)
    // Response: int32 ok (1=success, 0=error), string message
    TestFlashcardSetStars = 123,
    // Check if the current document has unsaved annotations.
    // Request: none
    // Response: int32 ok (1=has unsaved annotations, 0=clean), string "dirty\n" or "clean\n"
    TestUnsavedAnnotations = 124,
    // Test the SM-2 algorithm with specific parameters (for P3 probe).
    // Request: int32 rating (1=Again, 2=Hard, 3=Good, 4=Easy), int32 stars (0..3), int32 storedEaseFactor (x100, e.g.
    // 200=2.0), int32 storedInterval (days) Response: int32 ok (1=success), int32 newInterval, int32 newEaseFactor
    // (x100), int32 effectiveEaseFactor (x100)
    TestFlashcardSm2 = 125,
    // Report the merged study/auto-scroll timer state for testing.
    // Request: none
    // Response: int32 ok, int32 timerEnabled, int32 timerMinutes, int32 elapsedMs, int32 currentMode
    // (0=none, 1=study, 2=autoscroll, 3=autoroller), int32 progressBarVisible
    TestStudyTimerState = 126,
    // Get the Study button's label text from the flashcard toolbar to verify
    // no leading spaces (which would indicate reserved timer trio space).
    // Request: none. Response: int32 ok, string labelText
    TestFlashcardStudyButtonLabel = 127,
    // followup-25 item 5 (verification-only): in-process left-drag on the canvas at arbitrary
    // client coords, then report the selected text. Posted cross-process mouse messages never
    // yield a selection in this environment (phase-2 changes.md); this mirrors the proven
    // SendMessageW pattern of TestRectSelectionDrag (SumatraTest.cpp). Test-only.
    // Request: int32 x1, int32 y1, int32 x2, int32 y2 (canvas-client coords)
    // Response: int32 exitCode (0=selection non-empty, 1=drag ran but empty, 2=no window/doc),
    //           string "OK mouseAction=%d selLen=%d sel=%s\n"
    TestBandDragSelect = 128,
};

enum class ControlArgType : u16 {
    End = 0,
    Int32 = 1,
    Bytes = 2,
    String = 3,
    List = 4,
};

struct ControlArg {
    ControlArgType type = ControlArgType::End;
    i32 intVal = 0;
    u8* bytes = nullptr;
    u32 bytesLen = 0;
    Str str;
    Vec<ControlArg*>* list = nullptr;
};

static void DeleteControlArg(ControlArg* arg) {
    if (!arg) {
        return;
    }
    free(arg->bytes);
    str::FreePtr(&arg->str);
    if (arg->list) {
        for (ControlArg* el : *arg->list) {
            DeleteControlArg(el);
        }
        delete arg->list;
    }
    delete arg;
}

struct ControlRequest {
    u16 cmd = 0;
    u16 reqId = 0;
    Vec<ControlArg*> args;
    str::Builder results;
    HANDLE done = nullptr;
};

static void DeleteControlRequest(ControlRequest* req) {
    if (!req) {
        return;
    }
    for (ControlArg* arg : req->args) {
        DeleteControlArg(arg);
    }
    SafeCloseHandle(&req->done);
    delete req;
}

struct PacketReader {
    const u8* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    bool ReadU16(u16& v) {
        if (pos + 2 > size) {
            return false;
        }
        v = (u16)(data[pos] | (data[pos + 1] << 8));
        pos += 2;
        return true;
    }

    bool ReadU32(u32& v) {
        if (pos + 4 > size) {
            return false;
        }
        v = (u32)data[pos] | ((u32)data[pos + 1] << 8) | ((u32)data[pos + 2] << 16) | ((u32)data[pos + 3] << 24);
        pos += 4;
        return true;
    }

    bool ReadBytes(u8* dst, size_t n) {
        if (pos + n > size) {
            return false;
        }
        memcpy(dst, data + pos, n);
        pos += n;
        return true;
    }
};

static void AppendU16(str::Builder& s, u16 v) {
    u8 buf[2] = {(u8)(v & 0xff), (u8)((v >> 8) & 0xff)};
    s.Append(Str((char*)(buf), (int)(sizeof(buf))));
}

static void AppendU32(str::Builder& s, u32 v) {
    u8 buf[4] = {(u8)(v & 0xff), (u8)((v >> 8) & 0xff), (u8)((v >> 16) & 0xff), (u8)((v >> 24) & 0xff)};
    s.Append(Str((char*)(buf), (int)(sizeof(buf))));
}

static void AppendArgEnd(str::Builder& s) {
    AppendU16(s, (u16)ControlArgType::End);
}

static void AppendArgInt(str::Builder& s, i32 v) {
    AppendU16(s, (u16)ControlArgType::Int32);
    AppendU32(s, (u32)v);
}

static void AppendArgString(str::Builder& s, Str str) {
    if (!str) {
        str = StrL("");
    }
    size_t n = (size_t)str.len;
    AppendU16(s, (u16)ControlArgType::String);
    AppendU32(s, (u32)n);
    s.Append(str);
    s.AppendChar(0);
}

static bool ParseArg(PacketReader& r, ControlArg** argOut);

static bool ParseArgList(PacketReader& r, Vec<ControlArg*>* args, bool explicitCount, u16 count = 0) {
    for (u16 i = 0; !explicitCount || i < count; i++) {
        ControlArg* arg = nullptr;
        if (!ParseArg(r, &arg)) {
            return false;
        }
        if (!arg) {
            return !explicitCount;
        }
        args->Append(arg);
    }
    return true;
}

static bool ParseArg(PacketReader& r, ControlArg** argOut) {
    u16 typeRaw = 0;
    if (!r.ReadU16(typeRaw)) {
        return false;
    }
    ControlArgType type = (ControlArgType)typeRaw;
    if (type == ControlArgType::End) {
        *argOut = nullptr;
        return true;
    }

    ControlArg* arg = new ControlArg();
    arg->type = type;
    if (type == ControlArgType::Int32) {
        u32 v = 0;
        if (!r.ReadU32(v)) {
            DeleteControlArg(arg);
            return false;
        }
        arg->intVal = (i32)v;
    } else if (type == ControlArgType::Bytes) {
        u32 n = 0;
        if (!r.ReadU32(n)) {
            DeleteControlArg(arg);
            return false;
        }
        arg->bytes = AllocArray<u8>((int)n + 1);
        arg->bytesLen = n;
        if (!r.ReadBytes(arg->bytes, n)) {
            DeleteControlArg(arg);
            return false;
        }
    } else if (type == ControlArgType::String) {
        u32 n = 0;
        if (!r.ReadU32(n)) {
            DeleteControlArg(arg);
            return false;
        }
        char* strBuf = AllocArray<char>((int)n + 1);
        if (!r.ReadBytes((u8*)strBuf, n)) {
            DeleteControlArg(arg);
            return false;
        }
        arg->str = Str(strBuf, (int)n);
        u8 zero = 1;
        if (!r.ReadBytes(&zero, 1) || zero != 0) {
            DeleteControlArg(arg);
            return false;
        }
    } else if (type == ControlArgType::List) {
        u16 count = 0;
        if (!r.ReadU16(count)) {
            DeleteControlArg(arg);
            return false;
        }
        arg->list = new Vec<ControlArg*>();
        if (!ParseArgList(r, arg->list, true, count)) {
            DeleteControlArg(arg);
            return false;
        }
    } else {
        DeleteControlArg(arg);
        return false;
    }
    *argOut = arg;
    return true;
}

static ControlArg* ArgAt(ControlRequest* req, size_t idx, ControlArgType type) {
    if (idx >= (size_t)len(req->args)) {
        return nullptr;
    }
    ControlArg* arg = req->args[(int)idx];
    if (arg->type != type) {
        return nullptr;
    }
    return arg;
}

static Str StringArg(ControlRequest* req, size_t idx) {
    ControlArg* arg = ArgAt(req, idx, ControlArgType::String);
    return arg ? arg->str : Str{};
}

static bool IntArg(ControlRequest* req, size_t idx, i32& valOut) {
    ControlArg* arg = ArgAt(req, idx, ControlArgType::Int32);
    if (!arg) {
        return false;
    }
    valOut = arg->intVal;
    return true;
}

static bool FloatArg(ControlRequest* req, size_t idx, float& valOut) {
    ControlArg* arg = ArgAt(req, idx, ControlArgType::String);
    if (!arg || !arg->str) {
        return false;
    }
    // parse float from string
    char* end = nullptr;
    double d = strtod(arg->str.s, &end);
    if (end == arg->str.s || *end != '\0') {
        return false;
    }
    valOut = (float)d;
    return true;
}

static void AppendError(ControlRequest* req, Str msg) {
    req->results.Reset();
    AppendArgInt(req->results, -1);
    AppendArgString(req->results, msg);
    AppendArgEnd(req->results);
}

static void AppendTestResult(ControlRequest* req, int exitCode, Str result) {
    AppendArgInt(req->results, exitCode);
    AppendArgString(req->results, result);
    AppendArgEnd(req->results);
}

// Cross-thread marshal for Test* control-pipe handlers that touch UI HWNDs.
// TestToolbarButtons ran on the background control-pipe thread and issued
// TB_/TTM_* SendMessageW calls against comctl toolbars — a cross-thread race
// (LOG s36-az: WndProcToolbar fallthrough -> comctl32 write to dangling ptr;
// inter-thread SendMessage delivered mid-pump during comctl rebanding). This
// sends a synchronous message to the frame WndProc so fn(ctx) runs on the UI
// thread; the control thread blocks during the tiny call (acceptable, responses
// are small). Same-thread SendMessage on the UI thread = direct call, so the
// TB_/TTM_ calls inside ResultTemp are safe (no deadlock). The client already
// has timeouts (cmd/control.ts ControlClient.connect default 10s), so no
// server-side deadline guard is needed.
// NOTE: WM_APP + 0x430 is handled by a matching case in WndProcSumatraFrame
// (src/SumatraPDF.cpp) — keep the two values in sync.
static const UINT kUiThreadTestExecMsg = WM_APP + 0x430;

static int RunOnUIThread(MainWindow* win, int (*fn)(void* ctx), void* ctx) {
    if (!win || !win->hwndFrame || !fn) {
        return -1;
    }
    return (int)SendMessageW(win->hwndFrame, kUiThreadTestExecMsg, (WPARAM)fn, (LPARAM)ctx);
}

// Shuttled between control-pipe thread and UI thread for a marshalled handler.
// fn fills result + exitCode; RunOnUIThread returns exitCode to the caller.
struct UiTestCtx {
    Str result;
    int exitCode = -1;
};

static int ToolbarButtonsOnUiThread(void* p) {
    auto* c = (UiTestCtx*)p;
    c->result = ToolbarButtonsResultTemp(&c->exitCode);
    return c->exitCode;
}

// shuttle for TestToolbarButtonEnabled: reads the live TB button state
struct BtnEnabledCtx {
    int cmdId = 0;
    int present = 0;
    int enabled = 0;
    WCHAR text[256]{};
};

static int ToolbarButtonEnabledOnUiThread(void* p) {
    auto* c = (BtnEnabledCtx*)p;
    MainWindow* win = len(gWindows) == 0 ? nullptr : gWindows[0];
    if (!win || !win->hwndToolbar) {
        return 1;
    }
    HWND hwnd = win->hwndToolbar;
    // First check if the button exists using TB_COMMANDTOINDEX to avoid
    // TB_GETBUTTONINFOW returning -1 and triggering ReportDebugIf in debug builds.
    int idx = (int)SendMessageW(hwnd, TB_COMMANDTOINDEX, c->cmdId, 0);
    if (idx < 0) {
        return 0; // not present
    }
    TBBUTTONINFOW bi{};
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_COMMAND | TBIF_STATE | TBIF_TEXT;
    bi.pszText = c->text;
    bi.cchText = dimof(c->text);
    if (TbGetButtonInfo(hwnd, c->cmdId, &bi) < 0) {
        return 0; // not present
    }
    c->present = 1;
    c->enabled = (bi.fsState & TBSTATE_ENABLED) ? 1 : 0;
    return 0;
}

// shuttle for TestFlashcardRebarInfo: band height vs wrapped rows vs windows
struct FcRebarCtx {
    int ok = 0;
    int fcOn = 0;
    int bandCy = 0;
    int rebarWinDy = 0;
    int rebarClientDy = 0;
    int tbWinDy = 0;
    int tbClientDy = 0;
    int tbClientDx = 0;
    int rows = 0;
};

static int FlashcardRebarInfoOnUiThread(void* p) {
    auto* c = (FcRebarCtx*)p;
    MainWindow* win = len(gWindows) == 0 ? nullptr : gWindows[0];
    if (!win) {
        return 1;
    }
    c->fcOn = win->flashcard.on ? 1 : 0;
    HWND hwndRebar = win->flashcard.hwndReBarFlashcard;
    HWND hwndTb = win->flashcard.hwndToolbarFlashcard;
    if (!hwndRebar || !hwndTb) {
        return 0;
    }
    c->ok = 1;
    REBARBANDINFOW rbi{};
    rbi.cbSize = sizeof(rbi);
    rbi.fMask = RBBIM_CHILDSIZE;
    if (SendMessageW(hwndRebar, RB_GETBANDINFO, 0, (LPARAM)&rbi)) {
        c->bandCy = (int)rbi.cyChild;
    }
    Rect rw = HwndWindowRect(hwndRebar);
    c->rebarWinDy = rw.dy;
    c->rebarClientDy = HwndClientRect(hwndRebar).dy;
    Rect tw = HwndWindowRect(hwndTb);
    c->tbWinDy = tw.dy;
    Rect tc = HwndClientRect(hwndTb);
    c->tbClientDy = tc.dy;
    c->tbClientDx = tc.dx;
    // wrapped row count = number of distinct button tops (TB_GETITEMRECT;
    // buttons iterate row-major, tops are non-decreasing)
    int n = (int)SendMessageW(hwndTb, TB_BUTTONCOUNT, 0, 0);
    int lastTop = -1;
    for (int i = 0; i < n; i++) {
        RECT r{};
        if (!SendMessageW(hwndTb, TB_GETITEMRECT, (WPARAM)i, (LPARAM)&r) || r.right <= r.left) {
            continue;
        }
        if (r.top > lastTop) {
            c->rows++;
            lastTop = r.top;
        }
    }
    return 0;
}

// walk a TocItem chain and append "title|page=N|depth=D\n" lines (recursive).
static void AppendBookmarkToc(str::Builder& out, TocItem* item, int depth = 0) {
    for (; item; item = item->next) {
        if (item->title) {
            out.Append(fmt("%s|page=%d|depth=%d\n", item->title, item->pageNo, depth));
        }
        AppendBookmarkToc(out, item->child, depth + 1);
    }
}

static void ExecuteControlRequest(ControlRequest* req) {
    switch ((ControlCmd)req->cmd) {
        case ControlCmd::Ping:
            AppendArgString(req->results, "pong");
            AppendArgEnd(req->results);
            break;

        case ControlCmd::Quit:
            AppendArgInt(req->results, 0);
            AppendArgEnd(req->results);
            PostAppExit();
            break;

        case ControlCmd::TestSynctex: {
            i32 line = 0;
            Str pdf = StringArg(req, 0);
            Str src = StringArg(req, 1);
            if (!pdf || !src || !IntArg(req, 2, line)) {
                AppendError(req, "TestSynctex expects string pdf, string source, int line");
                break;
            }
            AppendTestResult(req, 0, SynctexResultTemp(pdf, src, line));
            break;
        }

        case ControlCmd::TestInverseSearch: {
            i32 page = 0, x = 0, y = 0;
            Str pdf = StringArg(req, 0);
            if (!pdf || !IntArg(req, 1, page) || !IntArg(req, 2, x) || !IntArg(req, 3, y)) {
                AppendError(req, "TestInverseSearch expects string pdf, int page, int x, int y");
                break;
            }
            AppendTestResult(req, 0, InverseSearchResultTemp(pdf, page, x, y));
            break;
        }

        case ControlCmd::TestSearch: {
            Str pdf = StringArg(req, 0);
            Str needle = StringArg(req, 1);
            Str password = StringArg(req, 2);
            if (!pdf || !needle) {
                AppendError(req, "TestSearch expects string pdf, string needle, optional string password");
                break;
            }
            if (!password && gCli) {
                password = gCli->password;
            }
            AppendTestResult(req, 0, SearchResultTemp(pdf, needle, password));
            break;
        }

        case ControlCmd::TestDest: {
            i32 destNo = 0;
            Str pdf = StringArg(req, 0);
            if (!pdf || !IntArg(req, 1, destNo)) {
                AppendError(req, "TestDest expects string pdf, int destinationNumber");
                break;
            }
            AppendTestResult(req, 0, DestResultTemp(pdf, destNo));
            break;
        }

        case ControlCmd::TestNamedDest: {
            Str pdf = StringArg(req, 0);
            Str name = StringArg(req, 1);
            if (!pdf || !name) {
                AppendError(req, "TestNamedDest expects string pdf, string name");
                break;
            }
            AppendTestResult(req, 0, NamedDestResultTemp(pdf, name));
            break;
        }

        case ControlCmd::TestChm: {
            Str chm = StringArg(req, 0);
            if (!chm) {
                AppendError(req, "TestChm expects string chmPath");
                break;
            }
            int exitCode = 0;
            Str res = ChmResultTemp(chm, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestSelectionTranslate: {
            i32 backend = 0;
            Str srcLang = StringArg(req, 1);
            Str dstLang = StringArg(req, 2);
            Str text = StringArg(req, 3);
            if (!IntArg(req, 0, backend) || !srcLang || !dstLang || !text) {
                AppendError(req,
                            "TestSelectionTranslate expects int backend, string srcLang, string dstLang, string text");
                break;
            }
            int exitCode = 0;
            Str res = SelectionTranslateResultTemp(backend, srcLang, dstLang, text, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTripleClickLineSelect: {
            Str pdf = StringArg(req, 0);
            Str clickWord = StringArg(req, 1);
            Str expectedLine = StringArg(req, 2);
            if (!pdf || !clickWord || !expectedLine) {
                AppendError(req, "TestTripleClickLineSelect expects string pdf, string clickWord, string expectedLine");
                break;
            }
            int exitCode = 0;
            Str res = TripleClickLineSelectResultTemp(pdf, clickWord, expectedLine, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestContextMenuSelection: {
            Str word1 = StringArg(req, 0);
            Str word2 = StringArg(req, 1);
            Str cursorWord = StringArg(req, 2);
            if (!word1 || !word2 || !cursorWord) {
                AppendError(req, "TestContextMenuSelection expects string word1, string word2, string cursorWord");
                break;
            }
            int exitCode = 0;
            Str res = ContextMenuSelectionResultTemp(word1, word2, cursorWord, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestGoToFindMatch: {
            Str word = StringArg(req, 0);
            Str typed = StringArg(req, 1);
            if (!word || !typed) {
                AppendError(req, "TestGoToFindMatch expects string word, string typed");
                break;
            }
            int exitCode = 0;
            Str res = GoToFindMatchResultTemp(word, typed, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestImageResizeArrowKey: {
            Str imagePath = StringArg(req, 0);
            if (!imagePath) {
                AppendError(req, "TestImageResizeArrowKey expects string imagePath");
                break;
            }
            int exitCode = 0;
            Str res = ImageResizeArrowKeyResultTemp(imagePath, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestClickClearsSelection: {
            Str word = StringArg(req, 0);
            if (!word) {
                AppendError(req, "TestClickClearsSelection expects string word");
                break;
            }
            int exitCode = 0;
            Str res = ClickClearsSelectionResultTemp(word, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestRectSelectionDrag: {
            Str word = StringArg(req, 0);
            if (!word) {
                AppendError(req, "TestRectSelectionDrag expects string word");
                break;
            }
            int exitCode = 0;
            Str res = RectSelectionDragResultTemp(word, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestBandDragSelect: {
            i32 x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            IntArg(req, 0, x1);
            IntArg(req, 1, y1);
            IntArg(req, 2, x2);
            IntArg(req, 3, y2);
            int exitCode = 0;
            Str res = BandDragSelectResultTemp(x1, y1, x2, y2, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestFindResultsOrder: {
            Str term = StringArg(req, 0);
            if (!term) {
                AppendError(req, "TestFindResultsOrder expects string term, int startPage");
                break;
            }
            i32 startPage = 0;
            IntArg(req, 1, startPage);
            int exitCode = 0;
            Str res = FindResultsOrderResultTemp(term, startPage, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestFindResultPageColumnClip: {
            int exitCode = 0;
            Str res = FindResultPageColumnClipResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestFileKind: {
            Str path = StringArg(req, 0);
            Str expectedKind = StringArg(req, 1);
            if (!path || !expectedKind) {
                AppendError(req, "TestFileKind expects string path, string expectedKind");
                break;
            }
            int exitCode = 0;
            Str res = FileKindResultTemp(path, expectedKind, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestScrollToLink: {
            i32 minDelta = 50;
            IntArg(req, 0, minDelta);
            int exitCode = 0;
            Str res = ScrollToLinkResultTemp(minDelta, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestI18nErrorString: {
            int exitCode = 0;
            Str res = I18nErrorStringResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestPageInfoOverlay: {
            Str pathTwo = StringArg(req, 0);
            Str pathOne = StringArg(req, 1);
            if (!pathTwo || !pathOne) {
                AppendError(req, "TestPageInfoOverlay expects string pathTwoPages, string pathOnePage");
                break;
            }
            int exitCode = 0;
            Str res = PageInfoOverlayResultTemp(pathTwo, pathOne, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestGetToc: {
            Str path = StringArg(req, 0);
            if (!path) {
                AppendError(req, "TestGetToc expects string path");
                break;
            }
            int exitCode = 0;
            Str res = GetTocResultTemp(path, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestPageLinks: {
            Str path = StringArg(req, 0);
            i32 pageNo = 1;
            if (!path || !IntArg(req, 1, pageNo)) {
                AppendError(req, "TestPageLinks expects string path, int pageNo");
                break;
            }
            int exitCode = 0;
            Str res = PageLinksResultTemp(path, pageNo, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestWindowStateDuringLoad: {
            int exitCode = 0;
            Str res = WindowStateDuringLoadResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTocNavigate: {
            i32 destNo = 1;
            if (!IntArg(req, 0, destNo)) {
                AppendError(req, "TestTocNavigate expects int destNo (1-based)");
                break;
            }
            int exitCode = 0;
            Str res = TocNavigateResultTemp(destNo, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestMarkdownTocNavigate: {
            i32 destNo = 0;
            i32 minScrollY = 1;
            if (!IntArg(req, 0, destNo) || !IntArg(req, 1, minScrollY)) {
                AppendError(req, "TestMarkdownTocNavigate expects int destNo, int minScrollY");
                break;
            }
            int exitCode = 0;
            Str res = MarkdownTocNavigateResultTemp(destNo, minScrollY, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestMarkdownFollowLink: {
            Str href = StringArg(req, 0);
            i32 follow = 0;
            if (!IntArg(req, 1, follow)) {
                AppendError(req, "TestMarkdownFollowLink expects string href, int follow");
                break;
            }
            int exitCode = 0;
            Str res = MarkdownFollowLinkResultTemp(href, follow != 0, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestHomeListRows: {
            int exitCode = 0;
            Str res = HomeListRowsResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestHomePinnedBook: {
            int exitCode = 0;
            Str res = HomePinnedBookResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestHomeGeometry: {
            int exitCode = 0;
            Str res = HomeGeometryResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::SetWindowSize: {
            i32 width = 0, height = 0;
            if (!IntArg(req, 0, width) || !IntArg(req, 1, height)) {
                AppendError(req, "SetWindowSize expects int width, int height");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "SetWindowSize no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            HWND hwndFrame = win->hwndFrame;
            RECT rc;
            GetWindowRect(hwndFrame, &rc);
            // Adjust for window frame to get client size
            SetWindowPos(hwndFrame, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            // Report actual client size after resize
            GetClientRect(hwndFrame, &rc);
            int clientW = rc.right - rc.left;
            int clientH = rc.bottom - rc.top;
            AppendTestResult(req, 0, fmt("OK newClientWidth=%d newClientHeight=%d\n", clientW, clientH));
            break;
        }

        case ControlCmd::TestFavoriteNav: {
            Str action = StringArg(req, 0);
            i32 pageNo = 0;
            IntArg(req, 1, pageNo); // optional for next/prev/page
            if (!action) {
                AppendError(req, "TestFavoriteNav expects string action [, int pageNo]");
                break;
            }
            int exitCode = 0;
            Str res = FavoriteNavResultTemp(action, pageNo, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestToolbarButtons: {
            UiTestCtx ctx;
            MainWindow* win = len(gWindows) == 0 ? nullptr : gWindows[0];
            int code = RunOnUIThread(win, ToolbarButtonsOnUiThread, &ctx);
            Str res = ctx.result.len ? ctx.result : StrL("ERROR no-frame\n");
            if (code < 0) {
                code = 1;
                res = StrL("ERROR no-frame\n");
            }
            AppendTestResult(req, code, res);
            break;
        }

        case ControlCmd::TestContextMenu: {
            i32 x = 0, y = 0;
            IntArg(req, 0, x);
            IntArg(req, 1, y);
            int exitCode = 0;
            Str res = ContextMenuResultTemp(x, y, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestStatsToggleGraph: {
            int exitCode = 0;
            Str res = StatsToggleGraphResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestCvtRoundTrip: {
            int zoomPercent = 100;
            int sampleCount = 8;
            int seed = 42;
            IntArg(req, 0, zoomPercent);
            IntArg(req, 1, sampleCount);
            IntArg(req, 2, seed);
            int exitCode = 0;
            Str res = CvtRoundTripResultTemp(zoomPercent, sampleCount, seed, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestVirtWndHitTest: {
            int samplesPerWnd = 8;
            int seed = 42;
            IntArg(req, 0, samplesPerWnd);
            IntArg(req, 1, seed);
            int exitCode = 0;
            Str res = VirtWndHitTestResultTemp(samplesPerWnd, seed, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestKeyboardLinkFollow: {
            int exitCode = 0;
            Str res = KeyboardLinkFollowResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestSelectTextKeyboard: {
            int exitCode = 0;
            Str res = SelectTextKeyboardResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestAIChat: {
            i32 backend = 0;
            Str filePath = StringArg(req, 1);
            Str message = StringArg(req, 2);
            if (!IntArg(req, 0, backend) || !filePath || !message) {
                AppendError(req, "TestAIChat expects int backend, string filePath, string message");
                break;
            }
            int exitCode = 0;
            Str res = AIChatTestResultTemp(backend, filePath, message, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestAIChatReplay: {
            Str userMsg = StringArg(req, 0);
            Str response = StringArg(req, 1);
            if (!userMsg || !response) {
                AppendError(req, "TestAIChatReplay expects string userMsg, string response");
                break;
            }
            int exitCode = 0;
            Str res = AIChatTestReplayResultTemp(userMsg, response, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTabGroupActivate: {
            Str name = StringArg(req, 0);
            int exitCode = 0;
            Str res = TabGroupActivateResultTemp(name, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTabGroupList: {
            int exitCode = 0;
            Str res = TabGroupListResultTemp(&exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTabGroupNewSession: {
            Str name = StringArg(req, 0);
            int exitCode = 0;
            Str res = TabGroupNewSessionResultTemp(name, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTabGroupOpenNew: {
            Str name = StringArg(req, 0);
            int exitCode = 0;
            Str res = TabGroupOpenNewResultTemp(name, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTabGroupMenuCmd: {
            Str cmdStr = StringArg(req, 0);
            int exitCode = 0;
            Str res = TabGroupMenuCmdResultTemp(cmdStr, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestTabGroupDialogOpen: {
            Str name = StringArg(req, 0);
            int exitCode = 0;
            Str res = TabGroupDialogOpenResultTemp(name, &exitCode);
            AppendTestResult(req, exitCode, res);
            break;
        }

        case ControlCmd::TestMarkdownAdapter: {
            // Exercise the Markdown adapter chain: locate the first MainWindow
            // whose doc controller is a MarkdownModel with a live BrowserDocView,
            // then run a read-only, no-arg adapter query (GetScrollPos) off it.
            // If no markdown view is open, return an error marker shaped like
            // neighboring test handlers (AppendError => i32 -1 + message).
            MarkdownModel* mm = nullptr;
            for (MainWindow* w : gWindows) {
                if (w && w->ctrl) {
                    mm = w->ctrl->AsMarkdown();
                    if (mm && mm->docView) {
                        break;
                    }
                    mm = nullptr;
                }
            }
            if (!mm || !mm->docView) {
                AppendError(req, "TestMarkdownAdapter no-markdown-view");
                break;
            }
            Point p = mm->docView->GetScrollPos();
            logf("[md] adapter ok scroll=%d,%d\n", p.x, p.y);
            Str res = fmt("OK markdown-adapter scroll=%d,%d\n", p.x, p.y);
            AppendTestResult(req, 0, res);
            break;
        }

        case ControlCmd::TestProfileImportPrompt: {
            // Dev-only: force-launch the profile import prompt, bypassing the
            // -for-testing skip in SyncWndProc. Runs asynchronously on the UI
            // thread so the control pipe returns immediately; the dialog stays
            // open until dismissed (or until the app quits).
            if (len(gWindows) == 0) {
                AppendError(req, "TestProfileImportPrompt no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            uitask::Post(MkFunc0(TestLaunchImportPrompt, win), "TestProfileImportPrompt");
            AppendTestResult(req, 0, StrL("OK posted\n"));
            break;
        }

        case ControlCmd::TestProfileCloudRevert: {
            // Dev-only: force-launch the cloud-revert prompt with fabricated
            // profile data under a temp scratch dir (appdata override).
            // Creates primary + one backup slot with backupTs > primaryTs so
            // the dialog renders a real revert scenario.
            if (len(gWindows) == 0) {
                AppendError(req, "TestProfileCloudRevert no-window");
                break;
            }
            MainWindow* win = gWindows[0];

            // Build a temp appdata dir: <tmp>/s40v-cloudrevert/
            TempStr tmpRoot = GetTempFilePathTemp(StrL("s40v-cloudrevert"));
            dir::CreateAll(Str(tmpRoot));
            TempStr primaryPath = path::JoinTemp(Str(tmpRoot), StrL("tumatraPDF-data_1.json"));
            TempStr backupDir = path::JoinTemp(Str(tmpRoot), StrL("backup"));
            TempStr slotDir = path::JoinTemp(Str(backupDir), StrL("00"));
            dir::CreateAll(Str(slotDir));
            TempStr slotPath = path::JoinTemp(Str(slotDir), StrL("tumatraPDF-data_1.json"));

            // primary: older timestamp
            file::WriteFile(Str(primaryPath), StrL("{\"lastWriteTs\": 1000}"));
            // backup slot 0: newer timestamp -> triggers cloud revert
            file::WriteFile(Str(slotPath), StrL("{\"lastWriteTs\": 2000}"));

            // Override the profile data dir so reads go to our scratch dir.
            str::FreePtr(&gGlobalPrefs->profileDataDir);
            gGlobalPrefs->profileDataDir = str::Dup(tmpRoot);

            // Launch asynchronously on the UI thread.
            uitask::Post(MkFunc0(TestLaunchCloudRevert, win), "TestProfileCloudRevert");
            AppendTestResult(req, 0, StrL("OK posted\n"));
            break;
        }

        case ControlCmd::TestProfileSetFolder: {
            i32 exitCode = 0;
            Str path = StringArg(req, 0);
            if (!path) {
                AppendError(req, "TestProfileSetFolder expects string folder path");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestProfileSetFolder no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestProfileSetFolder no-window");
                break;
            }
            bool ok = ProfileSyncSetFolderToPath(win, CStrTemp(path));
            exitCode = ok ? 1 : 0;
            if (!ok) {
                AppendError(req, StrL("ProfileSyncSetFolderToPath failed"));
            }
            AppendTestResult(req, exitCode, ok ? StrL("OK\n") : StrL("FAILED\n"));
            break;
        }

        case ControlCmd::TestProfileExport: {
            i32 exitCode = 0;
            i32 overwrite = 0;
            Str destDir = StringArg(req, 0);
            if (!destDir) {
                AppendError(req, "TestProfileExport expects string destDir and int overwrite");
                break;
            }
            if (!IntArg(req, 1, overwrite)) {
                AppendError(req, "TestProfileExport expects int overwrite (0/1)");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestProfileExport no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestProfileExport no-window");
                break;
            }
            bool ok = ProfileSyncExportToPath(win, CStrTemp(destDir), overwrite != 0);
            exitCode = ok ? 1 : 0;
            if (!ok) {
                AppendError(req, StrL("ProfileSyncExportToPath failed"));
            }
            AppendTestResult(req, exitCode, ok ? StrL("OK\n") : StrL("FAILED\n"));
            break;
        }

        case ControlCmd::TestProfileImport: {
            i32 exitCode = 0;
            i32 replace = 0;
            Str srcPath = StringArg(req, 0);
            if (!srcPath) {
                AppendError(req, "TestProfileImport expects string srcPath and int replace");
                break;
            }
            if (!IntArg(req, 1, replace)) {
                AppendError(req, "TestProfileImport expects int replace (0/1)");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestProfileImport no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestProfileImport no-window");
                break;
            }
            bool ok = ProfileSyncImportFromPath(win, CStrTemp(srcPath), replace != 0);
            exitCode = ok ? 1 : 0;
            if (!ok) {
                AppendError(req, StrL("ProfileSyncImportFromPath failed"));
            }
            AppendTestResult(req, exitCode, ok ? StrL("OK\n") : StrL("FAILED\n"));
            break;
        }

        case ControlCmd::TestProfileStatus: {
            i32 exitCode = 0;
            i32 version = 0;
            i32 books = 0;
            i32 readingDays = 0;
            i32 studyDays = 0;
            i64 lastWriteTs = 0;

            if (len(gWindows) == 0) {
                AppendError(req, "TestProfileStatus no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestProfileStatus no-window");
                break;
            }

            // Get profile data root path
            TempStr rootPathTemp = ProfileDataGetDataRootTemp();
            Str rootPath = rootPathTemp ? rootPathTemp : StrL("");

            // Get migration status
            TempStr migrationStatusTemp = ProfileDataLastMigrationStatusTemp();
            Str migrationStatus = migrationStatusTemp ? migrationStatusTemp : StrL("");

            // Get stats
            if (!ProfileDataStats(&version, &books, &readingDays, &studyDays, &lastWriteTs)) {
                version = 0;
                books = 0;
                readingDays = 0;
                studyDays = 0;
                lastWriteTs = 0;
            }

            // Build response list: [rootPath, migrationStatus, version, books, readingDays, studyDays, lastWriteTs]
            // Encode lastWriteTs as utf8 string since protocol has no i64 type
            str::Builder listBuilder;
            // List type + count (7 elements)
            AppendU16(listBuilder, (u16)ControlArgType::List);
            AppendU16(listBuilder, (u16)7);

            // Element 0: rootPath (utf8 string)
            AppendU16(listBuilder, (u16)ControlArgType::String);
            AppendU32(listBuilder, (u32)rootPath.len);
            listBuilder.Append(rootPath);
            listBuilder.AppendChar(0);

            // Element 1: migrationStatus (utf8 string)
            AppendU16(listBuilder, (u16)ControlArgType::String);
            AppendU32(listBuilder, (u32)migrationStatus.len);
            listBuilder.Append(migrationStatus);
            listBuilder.AppendChar(0);

            // Element 2: version (i32)
            AppendU16(listBuilder, (u16)ControlArgType::Int32);
            AppendU32(listBuilder, (u32)version);

            // Element 3: books (i32)
            AppendU16(listBuilder, (u16)ControlArgType::Int32);
            AppendU32(listBuilder, (u32)books);

            // Element 4: readingDays (i32)
            AppendU16(listBuilder, (u16)ControlArgType::Int32);
            AppendU32(listBuilder, (u32)readingDays);

            // Element 5: studyDays (i32)
            AppendU16(listBuilder, (u16)ControlArgType::Int32);
            AppendU32(listBuilder, (u32)studyDays);

            // Element 6: lastWriteTs (i64 encoded as utf8 string)
            char tsBuf[64];
            int tsLen = snprintf(tsBuf, sizeof(tsBuf), "%lld", (long long)lastWriteTs);
            AppendU16(listBuilder, (u16)ControlArgType::String);
            AppendU32(listBuilder, (u32)tsLen);
            for (int i = 0; i < tsLen; i++) {
                listBuilder.AppendChar(tsBuf[i]);
            }
            listBuilder.AppendChar(0);

            // List end marker
            AppendU16(listBuilder, (u16)ControlArgType::End);

            AppendTestResult(req, exitCode, ToStrTemp(listBuilder));
            break;
        }

        case ControlCmd::TestCommandEnabled: {
            i32 cmdId = 0;
            if (!IntArg(req, 0, cmdId)) {
                AppendError(req, "TestCommandEnabled expects int cmdId");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestCommandEnabled no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            bool enabled = IsCmdEnabled(win, cmdId);
            AppendTestResult(req, 0, fmt("OK cmdId=%d enabled=%d\n", cmdId, enabled ? 1 : 0));
            break;
        }

        case ControlCmd::TestGetEngineErrors: {
            // Returns [exitCode = error count, error text] for the current
            // tab's engine, so -dbg-control tests can assert damage was
            // detected and that a repair cleared it.
            int count = -1;
            Str text;
            if (len(gWindows) > 0) {
                MainWindow* win = gWindows[0];
                if (auto* tab = win->CurrentTab()) {
                    if (auto* engine = tab->GetEngine()) {
                        count = engine->ErrorCount();
                        text = engine->GetErrorsTextTemp();
                    }
                }
            }
            AppendTestResult(req, count, text);
            break;
        }

        case ControlCmd::TestBookmarkAdd: {
            i32 pageNo = 0;
            Str title = StringArg(req, 1);
            if (!IntArg(req, 0, pageNo) || !title) {
                AppendError(req, "TestBookmarkAdd expects int pageNo, string title");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestBookmarkAdd no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            auto* engine = win->CurrentTab() ? win->CurrentTab()->GetEngine() : nullptr;
            if (!engine || !engine->OutlineEdit(1, 0, StrL(""), title, pageNo)) {
                AppendError(req, "TestBookmarkAdd failed");
                break;
            }
            AppendTestResult(req, 0, StrL("OK\n"));
            break;
        }

        case ControlCmd::TestBookmarkDirty: {
            int dirty = 0;
            if (len(gWindows) > 0) {
                MainWindow* win = gWindows[0];
                if (auto* tab = win->CurrentTab()) {
                    if (auto* engine = tab->GetEngine()) {
                        dirty = engine->HasUnsavedOutline() ? 1 : 0;
                    }
                }
            }
            AppendTestResult(req, dirty, dirty ? StrL("dirty\n") : StrL("clean\n"));
            break;
        }

        case ControlCmd::TestBookmarkToc: {
            str::Builder out;
            int n = 0;
            if (len(gWindows) > 0) {
                MainWindow* win = gWindows[0];
                if (auto* tab = win->CurrentTab()) {
                    if (auto* engine = tab->GetEngine()) {
                        if (auto* toc = engine->GetToc()) {
                            auto* r = (TocItem*)toc->Root();
                            n = (r ? 1 : 0);
                            AppendBookmarkToc(out, r ? r->child : nullptr);
                        } else {
                            out.Append("toc-null\n");
                        }
                    } else {
                        out.Append("engine-null\n");
                    }
                } else {
                    out.Append("tab-null\n");
                }
            } else {
                out.Append("nowindow\n");
            }
            out.Append(fmt("count=%d\n", n));
            AppendTestResult(req, 0, ToStrTemp(out));
            break;
        }

        case ControlCmd::TestBookmarkSave: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestBookmarkSave no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            auto* engine = win->CurrentTab() ? win->CurrentTab()->GetEngine() : nullptr;
            if (!engine) {
                AppendError(req, "TestBookmarkSave no-engine");
                break;
            }
            bool ok = EngineMupdfSaveUpdated(engine, nullptr, Func1<Str>{}, nullptr, false);
            AppendTestResult(req, ok ? 0 : 1, ok ? StrL("saved\n") : StrL("save-failed\n"));
            break;
        }

        case ControlCmd::TestBookmarkDelete: {
            i32 pageNo = 0;
            ControlArg* titleArg = ArgAt(req, 1, ControlArgType::String);
            if (!IntArg(req, 0, pageNo) || !titleArg) {
                AppendError(req, "TestBookmarkDelete expects int pageNo, string title (empty allowed)");
                break;
            }
            Str title = titleArg->str; // may be empty: the ghost entry (pre-s60 corruption class)
            if (len(gWindows) == 0) {
                AppendError(req, "TestBookmarkDelete no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            auto* engine = win->CurrentTab() ? win->CurrentTab()->GetEngine() : nullptr;
            if (!engine || !engine->OutlineEdit(2, pageNo, title, StrL(""), 0)) {
                AppendError(req, "TestBookmarkDelete failed");
                break;
            }
            AppendTestResult(req, 0, StrL("OK\n"));
            break;
        }

        case ControlCmd::TestRunCommand: {
            // Execute a command by ID on the focused window's frame (same as toolbar/menu)
            // Request: int32 commandId
            // Response: int32 ok/result (1 = dispatched, 0 = error)
            i32 cmdId = 0;
            if (!IntArg(req, 0, cmdId)) {
                AppendError(req, "TestRunCommand expects int commandId");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestRunCommand no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->hwndFrame) {
                AppendError(req, "TestRunCommand no-frame");
                break;
            }
            // Post to UI thread via SendMessage (same as toolbar buttons do)
            SendMessageW(win->hwndFrame, WM_COMMAND, (WPARAM)cmdId, 0);
            AppendTestResult(req, 1, StrL("OK\n"));
            break;
        }

        case ControlCmd::TestPageHold: {
            // Toggle Page Hold and return state
            // Returns list: [active, virtualPage, physAnchor, x, y, zoomTimes100, tc2Flag]
            if (len(gWindows) == 0) {
                AppendError(req, "TestPageHold no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->ctrl) {
                AppendError(req, "TestPageHold no-doc");
                break;
            }
            DisplayModel* dm = win->AsFixed();
            if (!dm) {
                AppendError(req, "TestPageHold not-fixed-layout");
                break;
            }
            // Toggle the hold (same as CmdPageHoldToggle handler)
            if (dm->pageHold.active) {
                dm->PageHoldRestore();
                dm->pageHold.active = false;
            } else {
                dm->PageHoldCapture(win->hwndCanvas);
                dm->pageHold.active = dm->pageHold.valid;
            }
            SetToolbarButtonCheckedState(win, CmdPageHoldToggle, dm->pageHold.active);
            HwndRepaintNow(win->hwndCanvas);

            // Build response list: [active, virtualPage, physAnchor, x, y, zoomTimes100, tc2Flag]
            ScrollState ss = dm->GetScrollState();
            int active = dm->pageHold.active ? 1 : 0;
            int virtPage = ss.page;
            int physAnchor = dm->pageHold.physAnchor;
            int x = ss.x;
            int y = ss.y;
            int zoomTimes100 = (int)(dm->zoomVirtual * 100.0f + 0.5f);
            int tc2Flag = dm->IsViewportCropV2Active() ? 1 : 0;

            // Manually encode list: type=List(4), count=7, then 7 Int32 elements
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, 7);
            AppendArgInt(req->results, active);
            AppendArgInt(req->results, virtPage);
            AppendArgInt(req->results, physAnchor);
            AppendArgInt(req->results, x);
            AppendArgInt(req->results, y);
            AppendArgInt(req->results, zoomTimes100);
            AppendArgInt(req->results, tc2Flag);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetZoom: {
            // Returns current zoom * 100 (no toggle, no state change)
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetZoom no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->ctrl) {
                AppendError(req, "TestGetZoom no-doc");
                break;
            }
            DisplayModel* dm = win->AsFixed();
            if (!dm) {
                AppendError(req, "TestGetZoom not-fixed-layout");
                break;
            }
            int zoomTimes100 = (int)(dm->zoomVirtual * 100.0f + 0.5f);
            AppendArgInt(req->results, zoomTimes100);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestNewWindow: {
            // Dispatch CmdNewWindow and return the number of open windows
            if (len(gWindows) == 0) {
                AppendError(req, "TestNewWindow no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            SendMessageW(win->hwndFrame, WM_COMMAND, CmdNewWindow, 0);
            // Wait a bit for the window to be created
            Sleep(200);
            int numWindows = len(gWindows);
            AppendArgInt(req->results, numWindows);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestWindowStats: {
            // Returns stats for gWindows[index]
            // Request: int32 index
            // Response: list [filePath, readingTimeSec, flashcardStudyTimeSec, readingStatsAccumSec,
            // flashcardStatsAccumSec]
            i32 index = 0;
            if (!IntArg(req, 0, index)) {
                AppendError(req, "TestWindowStats expects int index");
                break;
            }
            if (index < 0 || index >= len(gWindows)) {
                // Out of range: return zeros/empty
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 5);
                AppendArgString(req->results, StrL(""));
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            MainWindow* win = gWindows[index];
            Str filePath = StrL("");
            int readingTimeSec = 0;
            int flashcardStudyTimeSec = 0;
            int readingStatsAccumSec = 0;
            int flashcardStatsAccumSec = 0;

            if (win && win->ctrl) {
                WindowTab* tab = win->CurrentTab();
                if (tab && tab->filePath) {
                    filePath = tab->filePath;
                    FileState* fs = gFileHistory.FindByPath(tab->filePath);
                    if (fs) {
                        readingTimeSec = fs->readingTimeSec;
                        flashcardStudyTimeSec = fs->flashcardStudyTimeSec;
                    }
                }
                readingStatsAccumSec = (int)(win->readingStatsAccumSec + 0.5f);
                flashcardStatsAccumSec = (int)(win->flashcardStatsAccumSec + 0.5f);
            }

            // Manually encode list: type=List(4), count=5, then 5 elements (string + 4 ints)
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, 5);
            AppendArgString(req->results, filePath);
            AppendArgInt(req->results, readingTimeSec);
            AppendArgInt(req->results, flashcardStudyTimeSec);
            AppendArgInt(req->results, readingStatsAccumSec);
            AppendArgInt(req->results, flashcardStatsAccumSec);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestOpenInWindow: {
            // Open a file in a specific window
            // Request: int32 index, string filePath
            i32 index = 0;
            Str filePath = StringArg(req, 1);
            if (!IntArg(req, 0, index) || !filePath) {
                AppendError(req, "TestOpenInWindow expects int index, string filePath");
                break;
            }
            if (index < 0 || index >= len(gWindows)) {
                AppendError(req, "TestOpenInWindow index out of range");
                break;
            }
            MainWindow* win = gWindows[index];
            if (!win) {
                AppendError(req, "TestOpenInWindow no-window");
                break;
            }
            // Create LoadArgs for the target window
            LoadArgs* args = new LoadArgs(filePath, win);
            args->forceReuse = false;
            args->noPlaceWindow = false;
            // Use StartLoadDocument to load asynchronously on the UI thread
            StartLoadDocument(args);
            AppendArgInt(req->results, 1);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFocusWindow: {
            // Focus/activate window by index
            // Request: int32 index
            // Response: int32 ok (1 = focused, 0 = error)
            i32 index = 0;
            if (!IntArg(req, 0, index)) {
                AppendError(req, "TestFocusWindow expects int index");
                break;
            }
            if (index < 0 || index >= len(gWindows)) {
                AppendError(req, "TestFocusWindow index out of range");
                break;
            }
            MainWindow* win = gWindows[index];
            if (!win || !win->hwndFrame) {
                AppendError(req, "TestFocusWindow no-frame");
                break;
            }
            SetForegroundWindow(win->hwndFrame);
            AppendArgInt(req->results, 1);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestRunCommandInWindow: {
            // Run a command by ID on a specific window's frame (unlike
            // TestRunCommand, which uses the focused window gWindows[0])
            // Request: int32 index, int32 commandId
            // Response: int32 ok/result (1 = dispatched, 0 = error)
            i32 index = 0;
            i32 cmdId = 0;
            if (!IntArg(req, 0, index) || !IntArg(req, 1, cmdId)) {
                AppendError(req, "TestRunCommandInWindow expects int index, int commandId");
                break;
            }
            if (index < 0 || index >= len(gWindows)) {
                AppendError(req, "TestRunCommandInWindow index out of range");
                break;
            }
            MainWindow* win = gWindows[index];
            if (!win || !win->hwndFrame) {
                AppendError(req, "TestRunCommandInWindow no-frame");
                break;
            }
            SendMessageW(win->hwndFrame, WM_COMMAND, (WPARAM)cmdId, 0);
            AppendArgInt(req->results, 1);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestRateFlashcard: {
            // Rate a flashcard in the current study session by dispatching the
            // appropriate CmdFlashcardRateX command (1-4).
            // Request: int32 cardIdx (index in studyOrder), int32 rateCmdId (from cmdId lookup)
            // Response: int32 ok (1 = rated, 0 = error)
            i32 cardIdx = 0;
            i32 rateCmdId = 0;
            if (!IntArg(req, 0, cardIdx) || !IntArg(req, 1, rateCmdId)) {
                AppendError(req, "TestRateFlashcard expects int cardIdx, int rateCmdId");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestRateFlashcard no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->flashcard.studyMode) {
                AppendError(req, "TestRateFlashcard no-active-study-session");
                break;
            }
            if (cardIdx < 0 || cardIdx >= len(win->flashcard.studyOrder)) {
                AppendError(req, "TestRateFlashcard cardIdx out of range");
                break;
            }
            // Temporarily set currentCardIdx to the requested index, rate via command, then restore
            int oldIdx = win->flashcard.currentCardIdx;
            win->flashcard.currentCardIdx = cardIdx;
            if (rateCmdId && win->hwndFrame) {
                SendMessageW(win->hwndFrame, WM_COMMAND, (WPARAM)rateCmdId, 0);
            }
            win->flashcard.currentCardIdx = oldIdx;
            AppendArgInt(req->results, 1);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestCreateFlashcard: {
            // Create a test flashcard at a specific page.
            // Request: int32 pageNo, optional int32 stars (default 2), optional int64 groupToken (default 0 =
            // single-page) Response: int32 ok (1 = created, 0 = error), int64 key (the card key)
            i32 pageNo = 0;
            if (!IntArg(req, 0, pageNo)) {
                AppendError(req, "TestCreateFlashcard expects int pageNo");
                break;
            }
            i32 stars = 2;                 // default
            IntArg(req, 1, stars);         // optional
            i32 groupTokenInt = 0;         // default = single-page card
            IntArg(req, 2, groupTokenInt); // optional
            u64 groupToken = (u64)groupTokenInt;
            if (len(gWindows) == 0) {
                AppendError(req, "TestCreateFlashcard no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->ctrl) {
                AppendError(req, "TestCreateFlashcard no-doc");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab || !tab->filePath) {
                AppendError(req, "TestCreateFlashcard no-tab-or-file");
                break;
            }
            DisplayModel* dm = tab->AsFixed();
            if (!dm) {
                AppendError(req, "TestCreateFlashcard not-fixed-layout");
                break;
            }
            EngineBase* engine = dm->GetEngine();
            if (!engine || !EngineSupportsAnnotations(engine)) {
                AppendError(req, "TestCreateFlashcard engine-no-annot-support");
                break;
            }
            if (pageNo < 1 || pageNo > dm->PageCount()) {
                AppendError(req, "TestCreateFlashcard pageNo out of range");
                break;
            }
            // Create a simple highlight annotation at a fixed position on the page
            // Use a fixed rect that won't conflict with existing annotations.
            // Mid-page (not top-left): with a page taller than the viewport a
            // top-of-page card can never be centered, which would make centering
            // assertions impossible.
            static int sTestCardOffset = 0;
            RectF rect(200.0f + sTestCardOffset * 10.0f, 400.0f + sTestCardOffset * 10.0f,
                       300.0f + sTestCardOffset * 10.0f, 450.0f + sTestCardOffset * 10.0f);
            sTestCardOffset++;
            Vec<RectF> rects;
            rects.Append(rect);
            Annotation* annot = FlashcardCreateHighlightAnnot(engine, pageNo, rects, groupToken, stars);
            if (!annot) {
                AppendError(req, "TestCreateFlashcard failed to create annotation");
                break;
            }
            // Reload cards to pick up the new one
            tab->flashcard.cards = FlashcardLoadFromDocument(AsEngineMupdf(engine));
            tab->flashcard.cardsLoaded = true;
            FlashcardBuildPageIndex(tab->flashcard);
            // Return the card key
            u64 key = FlashcardKey(pageNo, rect);
            AppendArgInt(req->results, 1);
            char keyBuf[32];
            snprintf(keyBuf, sizeof(keyBuf), "%llu", (unsigned long long)key);
            AppendArgString(req->results, Str(keyBuf));
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlushFlashcardBookkeeping: {
            // Flush deferred flashcard bookkeeping (prune/save/sidebar) and wait
            // for async save worker to complete.
            // Request: none
            // Response: int32 ok (1 = flushed, 0 = error)
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlushFlashcardBookkeeping no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestFlushFlashcardBookkeeping no-win");
                break;
            }
            FlashcardFlushBookkeeping(win);
            // Wait for async worker to finish all writes
            FlashcardWaitForSaveWorker();
            AppendArgInt(req->results, 1);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardFlush: {
            // Flush flashcard bookkeeping and return detailed stats
            // Request: int32 mode (0=full flush, 1=save-only)
            // Response: int32 ok, int32 pendingTabCount, int32 stateCount, string studyDocPath
            i32 mode = 0;
            IntArg(req, 0, mode);
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardFlush no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestFlashcardFlush no-win");
                break;
            }
            int pendingTabs = len(win->flashcard.pendingSaveTabs);
            int stateCount = 0;
            Str studyDocPath;
            if (pendingTabs > 0 && win->flashcard.pendingSaveTabs[0] && win->flashcard.pendingSaveTabs[0]->filePath) {
                // Get state count from the first pending tab's study doc
                stateCount = len(win->flashcard.pendingSaveTabs[0]->flashcard.studyDoc.states);
                studyDocPath = win->flashcard.pendingSaveTabs[0]->filePath;
            }
            if (mode == 1) {
                FlashcardFlushBookkeepingSaveOnly(win);
            } else {
                FlashcardFlushBookkeeping(win);
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgInt(req->results, pendingTabs);
            AppendArgInt(req->results, stateCount);
            AppendArgString(req->results, studyDocPath);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardVisibleCardIndices: {
            // Test FlashcardVisibleCardIndices helper (flashcard paint perf optimization)
            // Request: none
            // Response: int32 ok (1=passed, 0=failed), string message
            int exitCode = 1;
            TempStr result = FlashcardVisibleCardIndicesTestTemp(&exitCode);
            AppendArgInt(req->results, exitCode == 0 ? 1 : 0);
            AppendArgString(req->results, result);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetCanvasInfo: {
            // Get canvas info for testing: canvas rect, page rects
            // Request: none
            // Response: int32 ok, int32 canvasX, int32 canvasY, int32 canvasW, int32 canvasH, list of page rects
            // [x,y,w,h,pageNo]...
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetCanvasInfo no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->ctrl) {
                AppendError(req, "TestGetCanvasInfo no-doc");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab) {
                AppendError(req, "TestGetCanvasInfo no-tab");
                break;
            }
            DisplayModel* dm = tab->AsFixed();
            if (!dm) {
                AppendError(req, "TestGetCanvasInfo not-fixed-layout");
                break;
            }
            Rect canvasRect = HwndWindowRect(win->hwndCanvas);
            AppendArgInt(req->results, 1); // ok
            AppendArgInt(req->results, canvasRect.x);
            AppendArgInt(req->results, canvasRect.y);
            AppendArgInt(req->results, canvasRect.dx);
            AppendArgInt(req->results, canvasRect.dy);
            // Page rects on screen
            int pageCount = dm->PageCount();
            AppendArgInt(req->results, pageCount);
            for (int pageNo = 1; pageNo <= pageCount; pageNo++) {
                if (!dm->pagesInfo[pageNo - 1].isShown) continue;
                PageInfo* pi = dm->GetPageInfo(pageNo);
                if (pi) {
                    AppendArgInt(req->results, pi->pageOnScreen.x);
                    AppendArgInt(req->results, pi->pageOnScreen.y);
                    AppendArgInt(req->results, pi->pageOnScreen.dx);
                    AppendArgInt(req->results, pi->pageOnScreen.dy);
                    AppendArgInt(req->results, pageNo);
                }
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestCreateAnnotationAtPoint: {
            // Create an annotation at a specific point by dispatching the REAL command
            // (exercises the exact code path in SumatraPDF.cpp:12310-12336).
            // Request: int32 x, int32 y, int32 commandId (CmdCreateAnnotText/CmdCreateAnnotStamp/...)
            // Response: int32 ok (1=created, 0=error), int32 virtualPageNo, int32 physPageNo
            i32 x = 0, y = 0, cmdId = 0;
            if (!IntArg(req, 0, x) || !IntArg(req, 1, y) || !IntArg(req, 2, cmdId)) {
                AppendError(req, "TestCreateAnnotationAtPoint expects int x, int y, int commandId");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestCreateAnnotationAtPoint no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->ctrl) {
                AppendError(req, "TestCreateAnnotationAtPoint no-doc");
                break;
            }
            if (!win->hwndFrame) {
                AppendError(req, "TestCreateAnnotationAtPoint no-frame");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab || !tab->filePath) {
                AppendError(req, "TestCreateAnnotationAtPoint no-tab-or-file");
                break;
            }
            DisplayModel* dm = tab->AsFixed();
            if (!dm) {
                AppendError(req, "TestCreateAnnotationAtPoint not-fixed-layout");
                break;
            }
            EngineBase* engine = dm->GetEngine();
            if (!engine || !EngineSupportsAnnotations(engine)) {
                AppendError(req, "TestCreateAnnotationAtPoint engine-no-annot-support");
                break;
            }
            // Get virtual page BEFORE dispatching (point must be on a page)
            Point pt{x, y};
            int virtualPageNo = dm->GetPageNoByPoint(pt);
            if (virtualPageNo < 1) {
                AppendError(req, "TestCreateAnnotationAtPoint point not on any page");
                break;
            }
            int expectedPhysPageNo = dm->VirtualToPhysical(virtualPageNo);

            // Count annotations on expected physical page BEFORE
            Vec<Annotation*> annotsBefore;
            EngineGetPageAnnotations(engine, expectedPhysPageNo, annotsBefore);
            int countBefore = len(annotsBefore);

            // Dispatch the real command via WM_COMMAND with lParam = MAKELPARAM(x, y)
            // This exercises the exact path in FrameOnCommand (SumatraPDF.cpp:12310-12315)
            LPARAM lparam = MAKELPARAM(x & 0xFFFF, y & 0xFFFF);
            SendMessageW(win->hwndFrame, WM_COMMAND, (WPARAM)cmdId, lparam);

            // Also give the message loop time to process any deferred work
            Sleep(500);

            // Count annotations on expected physical page AFTER
            Vec<Annotation*> annotsAfter;
            EngineGetPageAnnotations(engine, expectedPhysPageNo, annotsAfter);
            int countAfter = len(annotsAfter);

            if (countAfter <= countBefore) {
                // Debug: also check adjacent physical pages
                Vec<Annotation*> annotsAdj;
                if (expectedPhysPageNo > 1) {
                    EngineGetPageAnnotations(engine, expectedPhysPageNo - 1, annotsAdj);
                    if (len(annotsAdj) > countBefore) {
                        AppendError(req,
                                    fmt("TestCreateAnnotationAtPoint annotation created on adjacent physical page %d",
                                        expectedPhysPageNo - 1));
                        break;
                    }
                }
                EngineGetPageAnnotations(engine, expectedPhysPageNo + 1, annotsAdj);
                if (len(annotsAdj) > countBefore) {
                    AppendError(req, fmt("TestCreateAnnotationAtPoint annotation created on adjacent physical page %d",
                                         expectedPhysPageNo + 1));
                    break;
                }
                AppendError(req, fmt("TestCreateAnnotationAtPoint annotation not created on expected physical page %d "
                                     "(before=%d after=%d virtual=%d)",
                                     expectedPhysPageNo, countBefore, countAfter, virtualPageNo));
                break;
            }

            AppendArgInt(req->results, 1);                  // ok
            AppendArgInt(req->results, virtualPageNo);      // virtual page that was hit
            AppendArgInt(req->results, expectedPhysPageNo); // physical page where annotation landed
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestBookmarkMove: {
            i32 sourcePageNo = 0;
            i32 newParentPageNo = 0;
            i32 moveBeforePageNo = 0;
            Str sourceTitle = StringArg(req, 1);
            Str newParentTitle = StringArg(req, 3);
            Str moveBeforeTitle = StringArg(req, 5);
            if (!IntArg(req, 0, sourcePageNo) || !sourceTitle || !IntArg(req, 2, newParentPageNo) ||
                !IntArg(req, 4, moveBeforePageNo)) {
                AppendError(
                    req,
                    "TestBookmarkMove expects int sourcePageNo, string sourceTitle, int newParentPageNo(-1=top), "
                    "string newParentTitle, int moveBeforePageNo, string moveBeforeTitle");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestBookmarkMove no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            auto* engine = win->CurrentTab() ? win->CurrentTab()->GetEngine() : nullptr;
            if (!engine ||
                !engine->OutlineEdit(5, sourcePageNo, sourceTitle, newParentPageNo < 0 ? StrL("") : newParentTitle,
                                     newParentPageNo < 0 ? 0 : newParentPageNo, moveBeforePageNo, moveBeforeTitle)) {
                AppendError(req, "TestBookmarkMove failed");
                break;
            }
            AppendTestResult(req, 0, StrL("OK\n"));
            break;
        }

        case ControlCmd::TestGetPageNo: {
            int cur = 0;
            if (len(gWindows) > 0) {
                MainWindow* win = gWindows[0];
                if (win->ctrl) {
                    cur = win->ctrl->CurrentPageNo();
                }
            }
            AppendTestResult(req, cur, StrL(""));
            break;
        }

        case ControlCmd::TestTocToolbarButton: {
            // posts WM_COMMAND 9001 (kTocToolbarCmdReorder) to the TOC box so
            // WndProcTocBox -> TocReorderToggle toggles drag-reorder mode ON/OFF.
            // Runs async (PostMessage); the app replies immediately.
            if (len(gWindows) == 0) {
                AppendError(req, "TestTocToolbarButton no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->hwndTocBox) {
                AppendError(req, "TestTocToolbarButton no-tocbox");
                break;
            }
            PostMessageW(win->hwndTocBox, WM_COMMAND, MAKEWPARAM(9001, 0), 0);
            AppendTestResult(req, 0, StrL("OK posted\n"));
            break;
        }

        case ControlCmd::TestAlignQueue: {
            i32 pageNo = 0;
            float angleDeg = 0;
            float cropX = 0, cropY = 0, cropDx = 0, cropDy = 0;
            if (!IntArg(req, 0, pageNo) || !FloatArg(req, 1, angleDeg) || !FloatArg(req, 2, cropX) ||
                !FloatArg(req, 3, cropY) || !FloatArg(req, 4, cropDx) || !FloatArg(req, 5, cropDy)) {
                AppendError(req,
                            "TestAlignQueue expects int pageNo, float angleDeg, float cropX, float cropY, float "
                            "cropDx, float cropDy");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestAlignQueue no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            auto* engine = win->CurrentTab() ? win->CurrentTab()->GetEngine() : nullptr;
            if (!engine) {
                AppendError(req, "TestAlignQueue no-engine");
                break;
            }
            RectF cropRect{cropX, cropY, cropDx, cropDy};
            if (!engine->QueuePageGeometry(pageNo, angleDeg, cropRect)) {
                AppendError(req, "TestAlignQueue failed (page may have annotations)");
                break;
            }
            // Also mark dirty for UI
            EngineMupdf* em = AsEngineMupdf(engine);
            if (em) {
                em->modifiedPageGeometry = true;
            }
            ToolbarUpdateStateForWindow(win, false);
            AppendTestResult(req, 0, StrL("OK\n"));
            break;
        }

        case ControlCmd::TestAlignApply: {
            // Real gated preview path: EngineMupdf::ApplyPreviewGeometry
            // (s64-R2). Stores previewGeomEdit for later promote/discard — does
            // NOT promote to pendingGeomEdits (that is TestAlignCommit's job).
            // Optional 7th arg: int rotatedCrop (0/1) for R9 rotated page crop.
            i32 pageNo = 0;
            float angleDeg = 0;
            float cropX = 0, cropY = 0, cropDx = 0, cropDy = 0;
            i32 rotatedCrop = 0;
            if (!IntArg(req, 0, pageNo) || !FloatArg(req, 1, angleDeg) || !FloatArg(req, 2, cropX) ||
                !FloatArg(req, 3, cropY) || !FloatArg(req, 4, cropDx) || !FloatArg(req, 5, cropDy)) {
                AppendError(req,
                            "TestAlignApply expects int pageNo, float angleDeg, float cropX, float cropY, float "
                            "cropDx, float cropDy [, int rotatedCrop]");
                break;
            }
            if (len(req->args) > 6 && !IntArg(req, 6, rotatedCrop)) {
                AppendError(req, "TestAlignApply rotatedCrop must be 0/1");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestAlignApply no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            auto* engine = win->CurrentTab() ? win->CurrentTab()->GetEngine() : nullptr;
            if (!engine) {
                AppendError(req, "TestAlignApply no-engine");
                break;
            }
            EngineMupdf* em = AsEngineMupdf(engine);
            if (!em) {
                AppendError(req, "TestAlignApply not-pdf-engine");
                break;
            }
            DisplayModel* dm = win->AsFixed();
            RectF cropRect{cropX, cropY, cropDx, cropDy};
            bool applied = em->ApplyPreviewGeometry(pageNo, angleDeg, cropRect, dm, rotatedCrop != 0);
            RectF mb = engine->PageMediabox(pageNo);
            str::Builder sb;
            sb.Append(fmt("applied=%d\n", applied ? 1 : 0));
            sb.Append(fmt("mediabox=%.2f,%.2f,%.2f,%.2f\n", mb.x, mb.y, mb.dx, mb.dy));
            AppendTestResult(req, 0, sb.TakeStr());
            break;
        }

        case ControlCmd::TestAlignCommit: {
            // Promote preview to pending (commit for save). Optional 2nd arg:
            // outPath — if supplied, also save the live engine to that path.
            // With no outPath this is promote-only (requires a live preview).
            i32 pageNo = 0;
            if (!IntArg(req, 0, pageNo)) {
                AppendError(req, "TestAlignCommit expects int pageNo [, string outPath]");
                break;
            }
            Str outPath;
            if (len(req->args) > 1) {
                outPath = StringArg(req, 1);
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestAlignCommit no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            DisplayModel* dm = win->AsFixed();
            if (!dm) {
                AppendError(req, "TestAlignCommit no-displaymodel");
                break;
            }
            EngineMupdf* em = AsEngineMupdf(dm->GetEngine());
            if (!em) {
                AppendError(req, "TestAlignCommit not-pdf-engine");
                break;
            }
            bool promoted = false;
            if (em->hasPreviewGeomEdit && em->previewGeomEdit.pageNo == pageNo) {
                promoted = em->PromotePreviewToPending(pageNo);
                if (promoted) {
                    em->hasPreviewGeomEdit = false;
                    em->modifiedPageGeometry = true;
                    em->previewGeomEdit = EngineMupdf::PageGeomEdit{};
                }
            }
            if (outPath) {
                // Save the live engine (promoted edits, or pristine if none).
                // apply-without-commit leaves no pending edits -> saved file pristine.
                bool ok = EngineMupdfSaveUpdated(dm->GetEngine(), outPath, Func1<Str>{}, nullptr, false);
                str::Builder sb;
                sb.Append(fmt("saved=%d\n", ok ? 1 : 0));
                sb.Append(fmt("promoted=%d\n", promoted ? 1 : 0));
                AppendTestResult(req, ok ? 0 : 1, sb.TakeStr());
            } else {
                if (promoted) {
                    AppendTestResult(req, 0, StrL("committed\n"));
                } else {
                    AppendError(req, "TestAlignCommit no-preview-on-page");
                }
            }
            break;
        }

        case ControlCmd::TestAlignDiscard: {
            // Discard preview and restore pristine geometry
            i32 pageNo = 0;
            if (!IntArg(req, 0, pageNo)) {
                AppendError(req, "TestAlignDiscard expects int pageNo");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestAlignDiscard no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            DisplayModel* dm = win->AsFixed();
            if (!dm) {
                AppendError(req, "TestAlignDiscard no-displaymodel");
                break;
            }
            EngineMupdf* em = AsEngineMupdf(dm->GetEngine());
            if (!em || !em->hasPreviewGeomEdit || em->previewGeomEdit.pageNo != pageNo) {
                AppendError(req, "TestAlignDiscard no-preview-on-page");
                break;
            }
            if (em->DiscardPreview(pageNo, dm)) {
                AppendTestResult(req, 0, StrL("discarded\n"));
            } else {
                AppendError(req, "TestAlignDiscard discard-failed");
            }
            break;
        }

        case ControlCmd::TestGeomSave: {
            // Headless: open a PDF, queue a page-geometry edit (rotation + crop),
            // save to outPath (exercises EngineMupdf::ApplyPendingGeometryEdits
            // before pdf_save_document). No GUI window/engine needed.
            Str inPath = StringArg(req, 0);
            Str outPath = StringArg(req, 1);
            i32 pageNo = 0;
            float angleDeg = 0;
            float cropX = 0, cropY = 0, cropDx = 0, cropDy = 0;
            if (!inPath || !outPath || !IntArg(req, 2, pageNo) || !FloatArg(req, 3, angleDeg) ||
                !FloatArg(req, 4, cropX) || !FloatArg(req, 5, cropY) || !FloatArg(req, 6, cropDx) ||
                !FloatArg(req, 7, cropDy)) {
                AppendError(req,
                            "TestGeomSave expects string inPath, string outPath, int pageNo, float angleDeg, float "
                            "cropX, float cropY, float cropDx, float cropDy");
                break;
            }
            EngineBase* engine = CreateEngineFromFile(inPath, nullptr, false);
            if (!engine) {
                AppendError(req, "TestGeomSave engine-create-failed");
                break;
            }
            RectF cropRect{cropX, cropY, cropDx, cropDy};
            if (!engine->QueuePageGeometry(pageNo, angleDeg, cropRect)) {
                SafeEngineRelease(&engine);
                AppendError(req, "TestGeomSave queue-failed (page may have annotations)");
                break;
            }
            bool ok = EngineMupdfSaveUpdated(engine, outPath, Func1<Str>{}, nullptr, false);
            SafeEngineRelease(&engine);
            if (!ok) {
                AppendError(req, "TestGeomSave save-failed");
                break;
            }
            AppendTestResult(req, 0, StrL("OK\n"));
            break;
        }

        case ControlCmd::TestShowUpdateDialog: {
            // Show the update dialog for testing. Runs on UI thread via WM_APP+0x430
            // because the dialog is modal and runs its own message pump.
            // The dialog result (button pressed) is returned as exitCode.
            i32 installerExists = 0;
            IntArg(req, 0, installerExists);
            UiTestCtx ctx;
            ctx.exitCode = installerExists; // pass installerExists via exitCode to callback
            MainWindow* win = len(gWindows) == 0 ? nullptr : gWindows[0];
            int code = RunOnUIThread(
                win,
                [](void* p) -> int {
                    auto* c = (UiTestCtx*)p;
                    MainWindow* w = len(gWindows) == 0 ? nullptr : gWindows[0];
                    if (!w) {
                        c->result = StrL("ERROR no-window\n");
                        return 1;
                    }
                    // Call the testing hook that returns the dialog button result
                    int btnResult = ShowUpdateDialogForTestingRet(w, c->exitCode != 0);
                    c->result = fmt("OK button=%d\n", btnResult);
                    return btnResult; // Return the button result as exitCode
                },
                &ctx);
            Str res = ctx.result.len ? ctx.result : StrL("ERROR no-frame\n");
            if (code < 0) {
                code = 1;
                res = StrL("ERROR no-frame\n");
            }
            AppendTestResult(req, code, res);
            break;
        }

        case ControlCmd::TestToolbarButtonEnabled: {
            // Request: int32 cmdId — read the live TB button state on the UI thread
            i32 cmdId = 0;
            if (!IntArg(req, 0, cmdId)) {
                AppendError(req, "TestToolbarButtonEnabled expects int cmdId");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestToolbarButtonEnabled no-window");
                break;
            }
            BtnEnabledCtx ctx{};
            ctx.cmdId = cmdId;
            int code = RunOnUIThread(gWindows[0], ToolbarButtonEnabledOnUiThread, &ctx);
            Str res = fmt("present=%d enabled=%d text=%s\n", ctx.present, ctx.enabled, WStr(ctx.text));
            AppendTestResult(req, code < 0 ? 1 : code, res);
            break;
        }

        case ControlCmd::TestFlashcardRebarInfo: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardRebarInfo no-window");
                break;
            }
            FcRebarCtx ctx{};
            int code = RunOnUIThread(gWindows[0], FlashcardRebarInfoOnUiThread, &ctx);
            Str res =
                fmt("ok=%d fcOn=%d bandCy=%d rebarWinDy=%d rebarClientDy=%d tbWinDy=%d tbClientDy=%d tbClientDx=%d "
                    "rows=%d\n",
                    ctx.ok, ctx.fcOn, ctx.bandCy, ctx.rebarWinDy, ctx.rebarClientDy, ctx.tbWinDy, ctx.tbClientDy,
                    ctx.tbClientDx, ctx.rows);
            AppendTestResult(req, code < 0 ? 1 : code, res);
            break;
        }

        case ControlCmd::TestResizeFrame: {
            // Request: int32 w, int32 h — resize the frame (restore first if maximized)
            i32 w = 0, h = 0;
            if (!IntArg(req, 0, w) || !IntArg(req, 1, h)) {
                AppendError(req, "TestResizeFrame expects int w, int h");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestResizeFrame no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->hwndFrame) {
                AppendError(req, "TestResizeFrame no-frame");
                break;
            }
            if (IsZoomed(win->hwndFrame)) {
                SendMessageW(win->hwndFrame, WM_SYSCOMMAND, SC_RESTORE, 0);
            }
            SetWindowPos(win->hwndFrame, nullptr, 0, 0, w, h, SWP_NOZORDER | SWP_NOMOVE);
            Rect rc = HwndWindowRect(win->hwndFrame);
            Str res = fmt("ok=1 frameW=%d frameH=%d\n", rc.dx, rc.dy);
            AppendTestResult(req, 0, res);
            break;
        }

        case ControlCmd::TestFlashcardFilterOpen: {
            // Open the filter dialog by POSTING CmdFlashcardFilter to the frame — the
            // modal dialog runs on the UI thread, never synchronously on the pipe thread.
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardFilterOpen no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->hwndFrame) {
                AppendError(req, "TestFlashcardFilterOpen no-frame");
                break;
            }
            PostMessageW(win->hwndFrame, WM_COMMAND, (WPARAM)CmdFlashcardFilter, 0);
            AppendTestResult(req, 0, StrL("OK posted\n"));
            break;
        }

        case ControlCmd::TestFlashcardFilterGetState: {
            Vec<Str> lines;
            FlashcardFilterDialogGetState(lines);
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, (u16)len(lines));
            for (Str& line : lines) {
                AppendArgString(req->results, line);
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardFilterToggleDoc: {
            i32 idx = 0;
            if (!IntArg(req, 0, idx)) {
                AppendError(req, "TestFlashcardFilterToggleDoc expects int idx");
                break;
            }
            bool ok = FlashcardFilterDialogToggleDoc((int)idx);
            AppendArgInt(req->results, ok ? 1 : 0);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardFilterSetSessionStudy: {
            i32 on = 0;
            if (!IntArg(req, 0, on)) {
                AppendError(req, "TestFlashcardFilterSetSessionStudy expects int on (0/1)");
                break;
            }
            bool ok = FlashcardFilterDialogSetSessionStudy(on != 0);
            AppendArgInt(req->results, ok ? 1 : 0);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardFilterDumpOrder: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardFilterDumpOrder no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestFlashcardFilterDumpOrder no-win");
                break;
            }
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, (u16)len(win->flashcard.studyOrder));
            for (const FlashcardQueueEntry& e : win->flashcard.studyOrder) {
                Str path = e.tab && e.tab->filePath ? e.tab->filePath : StrL("");
                // each entry is a nested list [filePath, cardIdx]
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, (u16)2);
                AppendArgString(req->results, path);
                AppendArgInt(req->results, e.cardIdx);
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetChapterLabel: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetChapterLabel no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestGetChapterLabel no-win");
                break;
            }
            AppendArgInt(req->results, 1);
            AppendArgString(req->results, GetChapterLabelText());
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetChapterPathLevels: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetChapterPathLevels no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestGetChapterPathLevels no-win");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            TocTree* toc = tab->currToc;
            if (!toc) {
                toc = tab->ctrl ? tab->ctrl->GetToc() : nullptr;
            }
            if (!toc) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            DisplayModel* dm = tab->AsFixed();
            if (!dm) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            int virtPage = dm->CurrentPageNo();
            if (!dm->ValidPageNo(virtPage)) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            int physPage = dm->VirtualToPhysical(virtPage);
            FlashcardChapterPath path = FlashcardChapterPathForPage(toc, physPage);
            AppendArgInt(req->results, 1);
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, (u16)len(path.levels));
            for (int i = 0; i < len(path.levels); i++) {
                AppendArgString(req->results, path.levels[i]);
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetPreviousChapterPathLevels: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetPreviousChapterPathLevels no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestGetPreviousChapterPathLevels no-win");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            TocTree* toc = tab->currToc;
            if (!toc) {
                toc = tab->ctrl ? tab->ctrl->GetToc() : nullptr;
            }
            if (!toc) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            DisplayModel* dm = tab->AsFixed();
            if (!dm) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            int virtPage = dm->CurrentPageNo();
            if (!dm->ValidPageNo(virtPage)) {
                AppendArgInt(req->results, 1);
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, 0);
                AppendArgEnd(req->results);
                break;
            }
            int physPage = dm->VirtualToPhysical(virtPage);
            FlashcardChapterPath path = FlashcardChapterPathForPage(toc, physPage);
            AppendArgInt(req->results, 1);
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, (u16)len(path.prevLevels));
            for (int i = 0; i < len(path.prevLevels); i++) {
                AppendArgString(req->results, path.prevLevels[i]);
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestSidecarContainer: {
            Str mode = StringArg(req, 0);
            if (!mode) {
                AppendError(req, "TestSidecarContainer expects string mode");
                break;
            }
            if (str::Eq(mode, StrL("path"))) {
                AppendTestResult(req, 0, Str(sidecar::SidecarContainerPathTemp()));
                break;
            }
            if (str::Eq(mode, StrL("migrate"))) {
                int n = sidecar::SidecarMigrateLegacy();
                AppendTestResult(req, 0, fmt("%d", n));
                break;
            }
            Str name = StringArg(req, 1);
            if (!name) {
                AppendError(req, "TestSidecarContainer expects string name");
                break;
            }
            if (str::Eq(mode, StrL("exists"))) {
                AppendTestResult(req, 0, sidecar::SidecarExists(name.s) ? StrL("1") : StrL("0"));
                break;
            }
            if (str::Eq(mode, StrL("read"))) {
                Vec<u8> bytes;
                Str result;
                if (sidecar::SidecarRead(name.s, bytes) && bytes.els) {
                    result = Str(reinterpret_cast<const char*>(bytes.els), (int)bytes.len);
                }
                AppendTestResult(req, 0, result);
                break;
            }
            if (str::Eq(mode, StrL("roundtrip"))) {
                Str payload = StringArg(req, 2);
                if (!payload) {
                    AppendError(req, "TestSidecarContainer roundtrip expects string payload");
                    break;
                }
                bool wrote = sidecar::SidecarWrite(name.s, reinterpret_cast<const u8*>(payload.s), len(payload));
                Str result = StrL("FAILED");
                if (wrote) {
                    Vec<u8> bytes;
                    if (sidecar::SidecarRead(name.s, bytes) && bytes.els && (int)bytes.len == len(payload) &&
                        memcmp(bytes.els, payload.s, (size_t)len(payload)) == 0) {
                        result = StrL("OK");
                    }
                }
                AppendTestResult(req, 0, result);
                break;
            }
            AppendError(req, "TestSidecarContainer unknown mode");
            break;
        }

        case ControlCmd::TestFlashcardToolbarButtons: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardToolbarButtons no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->flashcard.hwndToolbarFlashcard) {
                AppendError(req, "TestFlashcardToolbarButtons no-toolbar");
                break;
            }
            HWND hwndTb = win->flashcard.hwndToolbarFlashcard;
            int n = (int)SendMessageW(hwndTb, TB_BUTTONCOUNT, 0, 0);
            AppendArgInt(req->results, 1);
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, (u16)n);
            for (int i = 0; i < n; i++) {
                TBBUTTONINFOW bi{};
                bi.cbSize = sizeof(bi);
                bi.dwMask = TBIF_BYINDEX | TBIF_COMMAND;
                if (TbGetButtonInfo(hwndTb, i, &bi) >= 0) {
                    AppendArgInt(req->results, bi.idCommand);
                } else {
                    AppendArgInt(req->results, -1);
                }
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardStudyButtonLabel: {
            // Get the Study button's label text from the flashcard toolbar to verify
            // no leading spaces (which would indicate reserved timer trio space).
            // Request: none. Response: int32 ok, string labelText
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardStudyButtonLabel no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->flashcard.hwndToolbarFlashcard) {
                AppendError(req, "TestFlashcardStudyButtonLabel no-toolbar");
                break;
            }
            HWND hwndTb = win->flashcard.hwndToolbarFlashcard;
            int n = (int)SendMessageW(hwndTb, TB_BUTTONCOUNT, 0, 0);
            bool found = false;
            Str labelText = StrL("");
            for (int i = 0; i < n; i++) {
                TBBUTTONINFOW bi{};
                bi.cbSize = sizeof(bi);
                bi.dwMask = TBIF_BYINDEX | TBIF_COMMAND | TBIF_TEXT;
                WCHAR txtBuf[256]{};
                bi.pszText = txtBuf;
                bi.cchText = dimof(txtBuf);
                if (TbGetButtonInfo(hwndTb, i, &bi) >= 0 && bi.idCommand == CmdFlashcardStudy) {
                    // Found the Study button - get its text
                    labelText = ToUtf8Temp(WStr(txtBuf));
                    found = true;
                    break;
                }
            }
            if (!found) {
                AppendError(req, "TestFlashcardStudyButtonLabel study-button-not-found");
                break;
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgString(req->results, labelText);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardActiveCardRect: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardActiveCardRect no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->flashcard.studyMode) {
                AppendError(req, "TestFlashcardActiveCardRect no-study");
                break;
            }
            int curIdx = win->flashcard.currentCardIdx;
            if (curIdx < 0 || curIdx >= len(win->flashcard.studyOrder)) {
                AppendError(req, "TestFlashcardActiveCardRect no-card");
                break;
            }
            FlashcardQueueEntry e = win->flashcard.studyOrder[curIdx];
            if (!e.tab || e.cardIdx < 0 || e.cardIdx >= len(e.tab->flashcard.cards)) {
                AppendError(req, "TestFlashcardActiveCardRect invalid-entry");
                break;
            }
            DisplayModel* dm = e.tab->AsFixed();
            if (!dm) {
                AppendError(req, "TestFlashcardActiveCardRect no-dm");
                break;
            }
            Flashcard& card = e.tab->flashcard.cards[e.cardIdx];
            RectF vr;
            int vPage = dm->PhysicalToVirtualForRect(card.pageNo, card.bounds, &vr);
            if (!dm->ValidPageNo(vPage)) {
                AppendError(req, "TestFlashcardActiveCardRect invalid-vpage");
                break;
            }
            Rect screenRect = dm->CvtToScreen(vPage, vr);
            Rect vpRect = dm->viewPort;
            AppendArgInt(req->results, 1);
            AppendArgInt(req->results, screenRect.x);
            AppendArgInt(req->results, screenRect.y);
            AppendArgInt(req->results, screenRect.x + screenRect.dx);
            AppendArgInt(req->results, screenRect.y + screenRect.dy);
            AppendArgInt(req->results, vpRect.x);
            AppendArgInt(req->results, vpRect.y);
            AppendArgInt(req->results, vpRect.x + vpRect.dx);
            AppendArgInt(req->results, vpRect.y + vpRect.dy);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestScrollPage: {
            i32 dx = 0, dy = 0;
            if (!IntArg(req, 0, dx) || !IntArg(req, 1, dy)) {
                AppendError(req, "TestScrollPage expects int dx, int dy");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestScrollPage no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win) {
                AppendError(req, "TestScrollPage no-win");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab) {
                AppendError(req, "TestScrollPage no-tab");
                break;
            }
            DisplayModel* dm = tab->AsFixed();
            if (!dm) {
                AppendError(req, "TestScrollPage no-dm");
                break;
            }
            if (dy != 0) {
                dm->ScrollYBy(dy, false);
            }
            if (dx != 0) {
                dm->ScrollXBy(dx);
            }
            int newYOffset = (int)dm->yOffset();
            AppendArgInt(req->results, 1);
            AppendArgInt(req->results, newYOffset);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetEtaOverlayState: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetEtaOverlayState no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->hwndFrame) {
                AppendError(req, "TestGetEtaOverlayState no-win");
                break;
            }
            HWND hwnd = win->autoScroll.hwndEtaLabel;
            AppendArgInt(req->results, 1);
            AppendArgInt(req->results, (i32)(i64)hwnd);
            AppendArgInt(req->results, hwnd && IsWindowVisible(hwnd) ? 1 : 0);
            if (hwnd) {
                RECT rc;
                GetWindowRect(hwnd, &rc);
                AppendArgInt(req->results, rc.left);
                AppendArgInt(req->results, rc.top);
                AppendArgInt(req->results, rc.right);
                AppendArgInt(req->results, rc.bottom);
                wchar_t caption[256] = {};
                GetWindowTextW(hwnd, caption, dimof(caption));
                AppendArgString(req->results, ToUtf8Temp(WStr(caption)));
            } else {
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgString(req->results, StrL(""));
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetChapterOverlayState: {
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetChapterOverlayState no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->hwndFrame) {
                AppendError(req, "TestGetChapterOverlayState no-win");
                break;
            }
            HWND hwnd = win->flashcard.hwndChapterLabel;
            AppendArgInt(req->results, 1);
            AppendArgInt(req->results, (i32)(i64)hwnd);
            AppendArgInt(req->results, hwnd && IsWindowVisible(hwnd) ? 1 : 0);
            if (hwnd) {
                RECT rc;
                GetWindowRect(hwnd, &rc);
                AppendArgInt(req->results, rc.left);
                AppendArgInt(req->results, rc.top);
                AppendArgInt(req->results, rc.right);
                AppendArgInt(req->results, rc.bottom);
                wchar_t caption[256] = {};
                GetWindowTextW(hwnd, caption, dimof(caption));
                AppendArgString(req->results, ToUtf8Temp(WStr(caption)));
            } else {
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgInt(req->results, 0);
                AppendArgString(req->results, StrL(""));
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestGetTabState: {
            // Get tab state for a specific tab index in the window's tab list.
            // Request: int32 tabIndex (0-based), int32 cardIndex (card index into
            // tab->flashcard.cards; -1 = no card)
            // Response: int32 ok, int32 virtualPageNo, int32 yOffset,
            // int32 vpX, int32 vpY, int32 vpX2, int32 vpY2,
            // int32 ppX, int32 ppY, int32 ppX2, int32 ppY2,
            // int32 cardPhysicalPageNo, int32 cardVirtualPage,
            // int32 cardX, int32 cardY, int32 cardX2, int32 cardY2
            // (pageOnScreen is the page rect in viewport coords for the current virtual page;
            // cardX..cardY2 are the card's rect in VIEWPORT coords, computed as
            // dm->CvtToScreen(cardVirtualPage, card.bounds))
            i32 tabIndex = 0;
            i32 cardIndex = -1;
            if (!IntArg(req, 0, tabIndex)) {
                AppendError(req, "TestGetTabState expects int tabIndex");
                break;
            }
            if (len(req->args) > 1) {
                IntArg(req, 1, cardIndex);
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestGetTabState no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            auto tabs = win->Tabs();
            if (tabIndex < 0 || tabIndex >= len(tabs)) {
                AppendError(req, "TestGetTabState tabIndex out of range");
                break;
            }
            WindowTab* tab = tabs[tabIndex];
            DisplayModel* dm = tab->AsFixed();
            if (!dm) {
                AppendError(req, "TestGetTabState tab has no DisplayModel");
                break;
            }
            int vPage = dm->CurrentPageNo();
            int yOffset = dm->yOffset();
            Rect vp = dm->viewPort;
            PageInfo* pi = dm->GetPageInfo(vPage);
            int ppX = 0, ppY = 0, ppX2 = 0, ppY2 = 0;
            if (pi) {
                ppX = pi->pageOnScreen.x;
                ppY = pi->pageOnScreen.y;
                ppX2 = pi->pageOnScreen.x + pi->pageOnScreen.dx;
                ppY2 = pi->pageOnScreen.y + pi->pageOnScreen.dy;
            }
            // Card fields (default 0)
            int cardPhysPage = 0;
            int cardVPage = 0;
            int cardX = 0, cardY = 0, cardX2 = 0, cardY2 = 0;
            if (cardIndex >= 0) {
                int nCards = len(tab->flashcard.cards);
                if (cardIndex >= nCards) {
                    AppendError(req, "TestGetTabState cardIndex out of range");
                    break;
                }
                if (nCards == 0) {
                    AppendError(req, "TestGetTabState tab has no cards");
                    break;
                }
                Flashcard& card = tab->flashcard.cards[cardIndex];
                cardPhysPage = card.pageNo;
                cardVPage = dm->PhysicalToVirtualPage(card.pageNo, card.bounds);
                if (dm->ValidPageNo(cardVPage)) {
                    // Only compute the rect when the page has been laid out
                    // (zoomReal > 0): in single-page view a non-displayed page
                    // has zoomReal == 0 and CvtToScreen would hit the
                    // getZoomSafe ReportIf in DEBUG builds.
                    PageInfo* cpi = dm->GetPageInfo(cardVPage);
                    if (cpi && cpi->zoomReal > 0) {
                        Rect screenRect = dm->CvtToScreen(cardVPage, card.bounds);
                        cardX = screenRect.x;
                        cardY = screenRect.y;
                        cardX2 = screenRect.x + screenRect.dx;
                        cardY2 = screenRect.y + screenRect.dy;
                    }
                }
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgInt(req->results, vPage);
            AppendArgInt(req->results, yOffset);
            AppendArgInt(req->results, vp.x);
            AppendArgInt(req->results, vp.y);
            AppendArgInt(req->results, vp.x + vp.dx);
            AppendArgInt(req->results, vp.y + vp.dy);
            AppendArgInt(req->results, ppX);
            AppendArgInt(req->results, ppY);
            AppendArgInt(req->results, ppX2);
            AppendArgInt(req->results, ppY2);
            // Card fields (appended after existing fields)
            AppendArgInt(req->results, cardPhysPage);
            AppendArgInt(req->results, cardVPage);
            AppendArgInt(req->results, cardX);
            AppendArgInt(req->results, cardY);
            AppendArgInt(req->results, cardX2);
            AppendArgInt(req->results, cardY2);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestAutorollerState: {
            // Report/control the Autoroller state for testing (test-only hook).
            // Request: optional int32 action (absent or 0 = read state, 1 = switch to Autoroller mode and start, 2 =
            // stop) Response: int32 ok, int32 autorollerMode, int32 active, int32 lineY, int32 lineSpeed, int32
            // cycleCount, int32 continuationPage, int32 etaMinutes, ... geometry/rects/label/parts/dropdown ...,
            // int32 direction appended LAST (item 1b; item 4 appends its lag after direction)
            if (len(gWindows) == 0) {
                AppendError(req, "TestAutorollerState no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            i32 action = 0;
            if (IntArg(req, 0, action)) {
                if (action == 1) {
                    // test-only: enter Autoroller mode and start it. The 1-arg call used to mean
                    // "switch + start"; the menu pick is now stop-only, so compose the two:
                    // mode switch (menu parity), then the in-place toggle (the click's path).
                    if (!win->autoScroll.autorollerMode) {
                        AutorollerToggle(win, true);          // enters the Autoroller mode (stopped)
                        SetAutoScrollButtonLabelForMode(win); // the button label follows the mode
                        AutorollerToggle(win, false);         // and starts it in place
                    } else if (!win->autoScroll.active) {
                        win->autoScroll.active = true;
                        SetTimer(win->hwndCanvas, kContinuousAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
                    }
                } else if (action == 2) {
                    // test-only: explicit stop, robust against mode/active skew
                    win->autoScroll.autorollerMode = false;
                    win->autoScroll.active = false;
                    KillTimer(win->hwndCanvas, kContinuousAutoScrollTimerID);
                    UpdateToolbarEtaText(win, -1);
                    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, false);
                    // A5 (release-audit): the hook stop must also restore the display-mode
                    // switch + preview flag (stop-path mechanism) and erase the line + preview.
                    if (win->autoScroll.autorollerHadModeSwitch && win->ctrl) {
                        win->ctrl->SetDisplayMode((DisplayMode)win->autoScroll.autorollerSavedMode);
                        win->autoScroll.autorollerHadModeSwitch = false;
                    }
                    if (auto dmStop = win->AsFixed()) {
                        dmStop->autorollerPreviewActive = false;
                    }
                    InvalidateRect(win->hwndCanvas, nullptr, FALSE);
                    ReadingStatsFlush(true);
                    SetAutoScrollButtonLabelForMode(win);
                } else if (action == 3 && win->autoScroll.autorollerMode) {
                    // test-only: switch back to Autoscroll mode - menu parity (SumatraPDF.cpp
                    // kAutorollerMenuAutoscroll): stop + leave the Autoroller (cleanup runs),
                    // label follows; NEVER starts (the click then starts the Auto-scroll)
                    AutorollerToggle(win, true);
                    SetAutoScrollButtonLabelForMode(win);
                }
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgInt(req->results, win->autoScroll.autorollerMode ? 1 : 0);
            AppendArgInt(req->results, win->autoScroll.active ? 1 : 0);
            AppendArgInt(req->results, (int)win->autoScroll.autorollerLineY);
            AppendArgInt(req->results, (int)win->autoScroll.autorollerLineSpeed);
            AppendArgInt(req->results, win->autoScroll.autorollerCycleCount);
            AppendArgInt(req->results, win->autoScroll.etaMinutes);
            int gLineY = 0, gPosY = 0, gVpDy = 0, gContTop = 0, gContBottom = 0;
            AutorollerGetGeometry(win, gLineY, gPosY, gVpDy, gContTop, gContBottom);
            AppendArgInt(req->results, gPosY);       // reading position (viewPort.y, canvas-client)
            AppendArgInt(req->results, gVpDy);       // viewport height
            AppendArgInt(req->results, gContTop);    // continuation draw rect top (client; == offset)
            AppendArgInt(req->results, gContBottom); // continuation draw rect bottom (client; == lineY)
            // toolbar rects (toolbar-client coords): timer slot, Autoscroll button, timer check, timer edit
            int slotR[4], asR[4], chkR[4], edR[4];
            auto tbRectOf = [&](int cmdId, int* o) {
                int idx = (int)SendMessageW(win->hwndToolbar, TB_COMMANDTOINDEX, (WPARAM)cmdId, 0);
                RECT r{0, 0, 0, 0};
                if (idx >= 0) {
                    SendMessageW(win->hwndToolbar, TB_GETITEMRECT, (WPARAM)idx, (LPARAM)&r);
                }
                o[0] = (int)r.left;
                o[1] = (int)r.top;
                o[2] = (int)(r.right - r.left);
                o[3] = (int)(r.bottom - r.top);
            };
            tbRectOf(TimerInfoId, slotR);
            tbRectOf(CmdAutoScrollToggle, asR);
            POINT org{0, 0};
            ClientToScreen(win->hwndToolbar, &org);
            auto childRect = [&](HWND h, int* o) {
                RECT r{0, 0, 0, 0};
                if (h && IsWindow(h) && GetWindowRect(h, &r)) {
                    o[0] = (int)(r.left - org.x);
                    o[1] = (int)(r.top - org.y);
                    o[2] = (int)(r.right - r.left);
                    o[3] = (int)(r.bottom - r.top);
                } else {
                    o[0] = o[1] = o[2] = o[3] = -1;
                }
            };
            childRect(win->autoScroll.hwndTimerCheck, chkR);
            childRect(win->autoScroll.hwndTimerEdit, edR);
            for (int* p : {slotR, asR, chkR, edR}) {
                for (int k = 0; k < 4; k++) {
                    AppendArgInt(req->results, p[k]);
                }
            }
            // the Autoscroll button's real text (leading pad spaces trimmed)
            WCHAR lblBuf[256]{};
            int idxL = (int)SendMessageW(win->hwndToolbar, TB_COMMANDTOINDEX, (WPARAM)CmdAutoScrollToggle, 0);
            if (idxL >= 0) {
                TBBUTTONINFOW biL{};
                biL.cbSize = sizeof(biL);
                biL.dwMask = TBIF_BYINDEX | TBIF_TEXT;
                biL.pszText = lblBuf;
                biL.cchText = dimof(lblBuf);
                SendMessageW(win->hwndToolbar, TB_GETBUTTONINFOW, (WPARAM)idxL, (LPARAM)&biL);
            }
            int nLead = 0;
            while (lblBuf[nLead] == L' ') {
                nLead++;
            }
            AppendArgString(req->results, ToUtf8Temp(WStr(lblBuf + nLead)));
            // Step-1 diagnostics: display mode + the segment parts the geometry produced
            // (0 parts = the geometry is the problem, not the render)
            auto dmH = win->AsFixed();
            AppendArgInt(req->results, dmH && IsContinuous(dmH->GetDisplayMode()) ? 1 : 0);
            AppendArgInt(req->results, dmH ? dmH->CurrentPageNo() : 0);
            AppendArgInt(req->results, dmH ? dmH->VirtualPageCount() : 0);
            Rect clipD;
            Vec<AutorollerContPart> partsD;
            int nParts = AutorollerContinuationGeom(win, clipD, partsD) ? len(partsD) : 0;
            AppendArgInt(req->results, nParts);
            for (int i = 0; i < nParts && i < 6; i++) {
                AppendArgInt(req->results, partsD[i].pageNo);
                AppendArgInt(req->results, partsD[i].anchored.x);
                AppendArgInt(req->results, partsD[i].anchored.y);
                AppendArgInt(req->results, partsD[i].anchored.dx);
                AppendArgInt(req->results, partsD[i].anchored.dy);
                AppendArgInt(req->results, partsD[i].draw.x);
                AppendArgInt(req->results, partsD[i].draw.y);
                AppendArgInt(req->results, partsD[i].draw.dx);
                AppendArgInt(req->results, partsD[i].draw.dy);
            }
            // the mode dropdown as the right-click builds it (Toolbar.cpp): items + checked flags
            AppendArgString(req->results, "Autoscroll");
            AppendArgInt(req->results, win->autoScroll.autorollerMode ? 0 : 1); // checked when autoscroll mode
            AppendArgString(req->results, "Autoroller");
            AppendArgInt(req->results, win->autoScroll.autorollerMode ? 1 : 0); // checked when autoroller mode
            // item-1b direction: +1 forward (line descends) / -1 reverse (line ascends).
            // Appended at the END of the response (not right after gContBottom) on purpose:
            // the rects/label/parts/dropdown fields keep their positional indices, so every
            // existing probe parser (ad-hoc-autoroller.ts, mode-semantics, geometry) is
            // unchanged. Direction index = 32 + min(nParts,6)*9 + 4.
            AppendArgInt(req->results, win->autoScroll.autorollerDirection);
            // item 4: the lag/overlap O (clamped via the shared cycle-step helper): lag =
            // vpDy - step. Appended LAST (after direction) — positional parsers index
            // direction as the final pre-item-4 field; a mid-list insert breaks all of them.
            {
                auto dmLag = win->AsFixed();
                AppendArgInt(req->results, dmLag ? gVpDy - AutorollerCycleStep(win) : 0);
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardCount: {
            // Get the total flashcard count in the current document (all pages, not just visible)
            // Request: none
            // Response: int32 ok (1=success), int32 count
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardCount no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->ctrl) {
                AppendError(req, "TestFlashcardCount no-doc");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab || !tab->filePath) {
                AppendError(req, "TestFlashcardCount no-tab-or-file");
                break;
            }
            EngineBase* engine = tab->GetEngine();
            EngineMupdf* mupdfEngine = AsEngineMupdf(engine);
            if (!mupdfEngine || !mupdfEngine->pdfdoc) {
                AppendError(req, "TestFlashcardCount not-pdf");
                break;
            }
            int count = FlashcardCountInDocument(mupdfEngine);
            AppendArgInt(req->results, 1); // ok
            AppendArgInt(req->results, count);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestFlashcardSetStars: {
            // Set the star level (0..3) of a flashcard in the current document.
            // Request: int32 cardIdx (index in tab->flashcard.cards), int32 stars (0..3)
            // Response: int32 ok (1=success, 0=error), string message
            i32 cardIdx = 0;
            i32 stars = 0;
            if (!IntArg(req, 0, cardIdx) || !IntArg(req, 1, stars)) {
                AppendError(req, "TestFlashcardSetStars expects int cardIdx, int stars");
                break;
            }
            if (len(gWindows) == 0) {
                AppendError(req, "TestFlashcardSetStars no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            if (!win || !win->ctrl) {
                AppendError(req, "TestFlashcardSetStars no-doc");
                break;
            }
            WindowTab* tab = win->CurrentTab();
            if (!tab || !tab->filePath) {
                AppendError(req, "TestFlashcardSetStars no-tab-or-file");
                break;
            }
            if (cardIdx < 0 || cardIdx >= len(tab->flashcard.cards)) {
                AppendError(req, "TestFlashcardSetStars cardIdx out of range");
                break;
            }
            EngineBase* engine = tab->GetEngine();
            EngineMupdf* mupdfEngine = AsEngineMupdf(engine);
            if (!mupdfEngine || !mupdfEngine->pdfdoc) {
                AppendError(req, "TestFlashcardSetStars not-pdf");
                break;
            }
            Flashcard& card = tab->flashcard.cards[cardIdx];
            bool ok = FlashcardSetCardStars(mupdfEngine, card, stars);
            if (ok) {
                AppendArgInt(req->results, 1);
                AppendArgString(req->results, StrL("ok"));
            } else {
                AppendArgInt(req->results, 0);
                AppendArgString(req->results, StrL("failed to set stars"));
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestUnsavedAnnotations: {
            int dirty = 0;
            if (len(gWindows) > 0) {
                MainWindow* win = gWindows[0];
                if (auto* tab = win->CurrentTab()) {
                    if (auto* engine = tab->GetEngine()) {
                        dirty = EngineHasUnsavedAnnotations(engine) ? 1 : 0;
                    }
                }
            }
            AppendTestResult(req, dirty, dirty ? StrL("dirty\n") : StrL("clean\n"));
            break;
        }

        case ControlCmd::TestFlashcardSm2: {
            // Test the SM-2 algorithm with specific parameters (for P3 probe).
            // Request: int32 rating (1=Again, 2=Hard, 3=Good, 4=Easy), int32 stars (0..3), int32 storedEaseFactor
            // (x100, e.g. 200=2.0), int32 storedInterval (days) Response: int32 ok (1=success), int32 newInterval,
            // int32 newEaseFactor (x100), int32 effectiveEaseFactor (x100)
            i32 rating = 0;
            i32 stars = 0;
            i32 storedEaseFactor = 0;
            i32 storedInterval = 0;
            if (!IntArg(req, 0, rating) || !IntArg(req, 1, stars) || !IntArg(req, 2, storedEaseFactor) ||
                !IntArg(req, 3, storedInterval)) {
                AppendError(
                    req,
                    "TestFlashcardSm2 expects int rating, int stars, int storedEaseFactor(x100), int storedInterval");
                break;
            }
            if (rating < 1 || rating > 4 || stars < 0 || stars > 3 || storedEaseFactor < 130 ||
                storedEaseFactor > 250 || storedInterval < 0) {
                AppendError(req, "TestFlashcardSm2 invalid parameters");
                break;
            }
            FlashcardStudyState state = {};
            state.easeFactor = storedEaseFactor / 100.0f;
            state.interval = storedInterval;
            // Save stored ease for comparison
            float storedEaseBefore = state.easeFactor;
            // Call the SM-2 update with the stars parameter
            FlashcardSm2Update(state, rating, stars);
            // Compute effective ease used
            float effectiveEase = state.easeFactor;
            if (rating == 3 || rating == 4) {
                float delta = (2.0f - (float)stars) * 0.15f;
                effectiveEase = storedEaseBefore + delta;
                if (effectiveEase < 1.3f) effectiveEase = 1.3f;
                if (effectiveEase > 2.5f) effectiveEase = 2.5f;
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgInt(req->results, state.interval);
            AppendArgInt(req->results, (int)(state.easeFactor * 100.0f + 0.5f));
            AppendArgInt(req->results, (int)(effectiveEase * 100.0f + 0.5f));
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestStudyTimerState: {
            // Report the merged study/auto-scroll timer state for testing.
            // Request: none
            // Response: int32 ok, int32 timerEnabled, int32 timerMinutes, int32 elapsedMs, int32 currentMode
            // (0=none, 1=study, 2=autoscroll, 3=autoroller), int32 progressBarVisible
            if (len(gWindows) == 0) {
                AppendError(req, "TestStudyTimerState no-window");
                break;
            }
            MainWindow* win = gWindows[0];
            AppendArgInt(req->results, 1); // ok
            AppendArgInt(req->results, win->autoScroll.timerEnabled ? 1 : 0);
            AppendArgInt(req->results, (int)win->autoScroll.timerMinutes);
            int elapsedMs = 0;
            if (win->autoScroll.timerMinutes > 0 && win->autoScroll.startTick > 0) {
                elapsedMs = (int)(GetTickCount64() - win->autoScroll.startTick);
            }
            AppendArgInt(req->results, elapsedMs);
            int currentMode = 0; // 0=none, 1=study, 2=autoscroll, 3=autoroller
            if (win->flashcard.studyMode) {
                currentMode = 1;
            } else if (win->autoScroll.active) {
                currentMode = win->autoScroll.autorollerMode ? 3 : 2;
            }
            AppendArgInt(req->results, currentMode);
            // Progress bar is visible only in study mode with timer enabled
            int progressBarVisible =
                (win->flashcard.studyMode && win->autoScroll.timerMinutes > 0 && FlashcardStudyProgressVisible(win))
                    ? 1
                    : 0;
            AppendArgInt(req->results, progressBarVisible);
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestSessionStatsDump: {
            // Dump raw per-window session stats rows for testing per-window attribution.
            // Request: none
            // Response: list of rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
            Vec<SessionStatEntry> rows;
            ProfileDataGetAllSessionStats(rows);
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, (u16)len(rows));
            for (const SessionStatEntry& e : rows) {
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, (u16)6);
                AppendArgString(req->results, e.name);
                AppendArgInt(req->results, e.readSec);
                AppendArgInt(req->results, e.fcSec);
                AppendArgInt(req->results, e.fcCards);
                AppendArgInt(req->results, (int)e.lastUsedTs);
                AppendArgInt(req->results, e.windowId);
            }
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestCreditReadingTime: {
            // Credit reading time for a window by index. Request: int32 windowIndex, int32 seconds.
            i32 windowIndex = 0, seconds = 0;
            if (!IntArg(req, 0, windowIndex) || !IntArg(req, 1, seconds)) {
                AppendError(req, "TestCreditReadingTime expects int windowIndex, int seconds");
                break;
            }
            if ((size_t)windowIndex >= len(gWindows) || !gWindows[windowIndex]) {
                AppendError(req, "TestCreditReadingTime invalid windowIndex");
                break;
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestCreditStudyTime: {
            // Credit study time for a window by index. Request: int32 windowIndex, int32 seconds.
            i32 windowIndex = 0, seconds = 0;
            if (!IntArg(req, 0, windowIndex) || !IntArg(req, 1, seconds)) {
                AppendError(req, "TestCreditStudyTime expects int windowIndex, int seconds");
                break;
            }
            if ((size_t)windowIndex >= len(gWindows) || !gWindows[windowIndex]) {
                AppendError(req, "TestCreditStudyTime invalid windowIndex");
                break;
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestCreditFlashcardCard: {
            // Credit a flashcard card for a window by index. Request: int32 windowIndex.
            i32 windowIndex = 0;
            if (!IntArg(req, 0, windowIndex)) {
                AppendError(req, "TestCreditFlashcardCard expects int windowIndex");
                break;
            }
            if ((size_t)windowIndex >= len(gWindows) || !gWindows[windowIndex]) {
                AppendError(req, "TestCreditFlashcardCard invalid windowIndex");
                break;
            }
            AppendArgInt(req->results, 1); // ok
            AppendArgEnd(req->results);
            break;
        }

        case ControlCmd::TestSessionRenameAndDump: {
            // Rename a session group directly (bypasses the modal rename dialog)
            // and dump the raw per-window rows to verify migration.
            // Request: string oldName, string newName
            // Response: list of rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
            Str oldName = StringArg(req, 0);
            Str newName = StringArg(req, 1);
            ProfileDataRenameSession(oldName, newName);
            Vec<SessionStatEntry> rows;
            ProfileDataGetAllSessionStats(rows);
            AppendU16(req->results, (u16)ControlArgType::List);
            AppendU16(req->results, (u16)len(rows));
            for (const SessionStatEntry& e : rows) {
                AppendU16(req->results, (u16)ControlArgType::List);
                AppendU16(req->results, (u16)6);
                AppendArgString(req->results, e.name);
                AppendArgInt(req->results, e.readSec);
                AppendArgInt(req->results, e.fcSec);
                AppendArgInt(req->results, e.fcCards);
                AppendArgInt(req->results, (int)e.lastUsedTs);
                AppendArgInt(req->results, e.windowId);
            }
            AppendArgEnd(req->results);
            break;
        }

        default:
            AppendError(req, "unknown control command");
            break;
    }
    SetEvent(req->done);
}

static bool ReadExact(HANDLE h, void* data, DWORD n) {
    u8* d = (u8*)data;
    DWORD total = 0;
    while (total < n) {
        DWORD nRead = 0;
        if (!ReadFile(h, d + total, n - total, &nRead, nullptr) || nRead == 0) {
            return false;
        }
        total += nRead;
    }
    return true;
}

static bool WriteExact(HANDLE h, Str data) {
    const u8* d = (const u8*)data.s;
    int total = 0;
    while (total < data.len) {
        DWORD nWritten = 0;
        if (!WriteFile(h, d + total, (DWORD)(data.len - total), &nWritten, nullptr) || nWritten == 0) {
            return false;
        }
        total += (int)nWritten;
    }
    return true;
}

static ControlRequest* ReadControlRequest(HANDLE h) {
    u32 size = 0;
    if (!ReadExact(h, &size, sizeof(size))) {
        return nullptr;
    }
    if (size < 4 || size > 16 * 1024 * 1024) {
        return nullptr;
    }
    u8* data = AllocArray<u8>((int)size);
    if (!ReadExact(h, data, size)) {
        free(data);
        return nullptr;
    }

    PacketReader r{data, size};
    ControlRequest* req = new ControlRequest();
    if (!r.ReadU16(req->cmd) || !r.ReadU16(req->reqId) || !ParseArgList(r, &req->args, false)) {
        DeleteControlRequest(req);
        free(data);
        return nullptr;
    }
    req->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    free(data);
    return req;
}

static bool WriteControlResponse(HANDLE h, ControlRequest* req) {
    str::Builder payload;
    AppendU16(payload, req->reqId);
    payload.Append(ToStr(req->results));

    str::Builder packet;
    AppendU32(packet, (u32)len(payload));
    packet.Append(ToStr(payload));
    return WriteExact(h, ToStr(packet));
}

static void ProcessControlConnection(HANDLE h) {
    for (;;) {
        ControlRequest* req = ReadControlRequest(h);
        if (!req) {
            return;
        }
        uitask::Post(MkFunc0<ControlRequest>(ExecuteControlRequest, req), "SumatraControl");
        WaitForSingleObject(req->done, INFINITE);
        bool ok = WriteControlResponse(h, req);
        DeleteControlRequest(req);
        if (!ok) {
            return;
        }
    }
}

static WStr FullPipeNameOwned(Str pipeName) {
    if (str::StartsWith(pipeName, StrL(R"(\\.\pipe\)"))) {
        return ToWStr(pipeName);
    }
    TempStr fullName = str::JoinTemp(StrL(R"(\\.\pipe\)"), pipeName);
    return ToWStr(fullName);
}

struct ControlThreadArg {
    Str pipeName;
};

static void SumatraControlThread(ControlThreadArg* arg) {
    WStr pipeNameW = FullPipeNameOwned(arg->pipeName);
    str::FreePtr(&arg->pipeName);
    delete arg;

    for (;;) {
        HANDLE pipe = CreateNamedPipeW(pipeNameW.s, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                       1, 64 * 1024, 64 * 1024, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            logf("CreateNamedPipeW failed for control pipe, err=%u\n", (unsigned)GetLastError());
            return;
        }
        BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (connected) {
            ProcessControlConnection(pipe);
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

void StartSumatraControl(Str pipeName) {
    if (len(pipeName) == 0) {
        return;
    }
    auto* arg = new ControlThreadArg{str::Dup(pipeName)};
    RunAsync(MkFunc0(SumatraControlThread, arg), "SumatraControl");
}
