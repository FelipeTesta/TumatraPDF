/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/Dpi.h"
#include "base/Win.h"
#include "base/BitManip.h"

extern "C" {
#include <mupdf/fitz.h>
}
#include <strsafe.h>

#include "wingui/UIModels.h"

#include "Accelerators.h"
#include "Settings.h"
#include "AppSettings.h"
#include "DocController.h"
#include "EngineBase.h"
#include "base/GuessFileType.h"
#include "EngineAll.h"
#include "DisplayModel.h"
#include "MarkdownModel.h"
#include "ImageReader.h"
#include "GlobalPrefs.h"
#include "ProgressUpdateUI.h"
#include "TextSelection.h"
#include "TextSearch.h"
#include "SumatraPDF.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "FlashcardChapterPath.h"
#include "resource.h"
#include "Commands.h"
#include "AppTools.h"
#include "CommandAvailability.h"
#include "Menu.h"
#include "SearchAndDDE.h"
#include "Toolbar.h"
#include "ToolbarLayout.h"
#include "AutoScroll.h"
#include "Tabs.h"
#include "FindBar.h"
#include "Translations.h"
#include "SvgIcons.h"
#include "Theme.h"
#include "Darkmodelib.h"
#include "wingui/Layout.h"
#include "wingui/WinGui.h"
#include "TextToSpeech.h"

// https://docs.microsoft.com/en-us/windows/win32/controls/toolbar-control-reference

static int kButtonSpacingX = 4;

// Toolbar custom-control design tokens (kCtrlGapX / kCtrlH / kLabelW /
// kTimerSlotW) now live in ONE place: ToolbarLayout.h `gToolbarTokens`
// (DPI base units; wrap with DpiScale at the use site).

// true if any toolbar toggle button (BTNS_CHECK) is currently checked;
// used by WndProcToolbar WM_PAINT overlay to early-out when no highlight needed
static bool gAnyToggleChecked = false;

// distance between label and edit field
constexpr int kTextPaddingRight = 6;

struct ToolbarButtonInfo {
    /* index in the toolbar bitmap (-1 for separators) */
    TbIcon bmpIndex = TbIcon::None;
    int cmdId = 0;
    Str toolTip;
    Str svgIcon;
    /* group id for group-coherent wrap (0 = standalone / real boundary separator).
       Buttons/separators sharing a non-zero groupId pack as ONE group and are never
       split by a wrap break. A separator with groupId==0 is a real boundary between
       groups where a break may happen. */
    int groupId = 0;
};

static ToolbarButtonInfo gToolbarButtons[] = {
    // icon-only toggle (Tabler "home", MIT) — §6.1: monochrome icon first, no
    // glyph/emoji in product chrome (the old label was "⌂ Home")
    {TbIcon::Home, CmdOpenHome, _TRN("Home")},
    {TbIcon::Open, CmdOpenFile, _TRN("Open")},
    // symbol-only toggle (Tabler "bookmarks", MIT) — checked = sidebar visible
    {TbIcon::Bookmarks, CmdToggleBookmarks, _TRN("Bookmarks")},
    {TbIcon::Print, CmdPrint, _TRN("Print")},
    {TbIcon::Save, CmdSaveAnnotations, _TRN("Save")},
    {TbIcon::None, PageInfoId, nullptr}, // text box for page number + show current page / no of pages
    {TbIcon::PagePrev, CmdGoToPrevPage, _TRN("Previous Page")},
    {TbIcon::PageNext, CmdGoToNextPage, _TRN("Next Page")},
    {TbIcon::None, 0, nullptr}, // separator
    {TbIcon::Speak, CmdReadAloud, _TRN("Read Aloud")},
    {TbIcon::None, 0, nullptr}, // separator
    {TbIcon::LayoutContinuous, CmdZoomFitWidthAndContinuous, _TRN("Fit Width and Show Pages Continuously")},
    {TbIcon::LayoutSinglePage, CmdZoomFitPageAndSinglePage, _TRN("Fit a Single Page")},
    {TbIcon::RotateLeft, CmdRotateLeft, _TRN("Rotate &Left")},
    {TbIcon::RotateRight, CmdRotateRight, _TRN("Rotate &Right")},
    {TbIcon::ZoomOut, CmdZoomOut, _TRN("Zoom Out")},
    {TbIcon::ZoomIn, CmdZoomIn, _TRN("Zoom In")},
    {TbIcon::None, 0, nullptr}, // separator
    {TbIcon::Search, CmdFindFirst, _TRN("Find")},
    {TbIcon::None, 0, nullptr}, // separator before autoscroll group (real boundary, groupId 0)
    // (timer trio rides INSIDE the widened Autoscroll button — no slot button;
    // see EnforceToolbarTextButtonWidths + PositionToolbarChildWindows)
    {TbIcon::Text, CmdAutoScrollToggle, _TRN("Autoscroll"), {}, 1},
    {TbIcon::Text, CmdAutoScrollSpeedDown, _TRN("-"), {}, 1},
    {TbIcon::Text, CmdAutoScrollSpeedUp, _TRN("+"), {}, 1},
    {TbIcon::None, 0, nullptr}, // separator after autoscroll group (real boundary, groupId 0)
    {TbIcon::Text, CmdContrastToggle, _TRN("Contrast"), {}, 2},
    {TbIcon::None, 0, nullptr, {}, 2}, // separator before contrast opacity group (inside Contrast group)
    {TbIcon::Text, CmdContrastDecrease, _TRN("-"), {}, 2},
    {TbIcon::Text, CmdContrastIncrease, _TRN("+"), {}, 2},
    {TbIcon::Text, CmdInvertColors, _TRN("Invert")}, // standalone group (groupId 0)
    {TbIcon::Text, CmdViewportCropToggle, _TRN("Scan Mode")},
    {TbIcon::Text, CmdViewportCropV2Toggle, _TRN("Two Columns")},
    {TbIcon::Text, CmdMarginTrimToggle, _TRN("Trim"), {}, 3},      // Trim + Trim Config stay together (groupId 3)
    {TbIcon::Settings, CmdTrimConfig, _TRN("Trim Config"), {}, 3}, // Trim + Trim Config stay together (groupId 3)
    {TbIcon::Text, CmdPageHoldToggle, _TRN("Hold")},
    {TbIcon::None, 0, nullptr}, // separator
    {TbIcon::Text, CmdFlashcardToggle, _TRN("Flashcard")},
    {TbIcon::None, 0, nullptr}, // separator before Arch Tools toggle
    {TbIcon::Text, CmdArchToolsToggle, _TRN("Arch Tools")},
    {TbIcon::Text, CmdEditToolsToggle, _TRN("Edit")},
};
// unicode chars: https://www.compart.com/en/unicode/U+25BC

constexpr int kButtonsCount = dimof(gToolbarButtons);

// 128 should be more than enough
// we use static array so that we don't have to generate
// code for Vec<ToolbarButtonInfo>
constexpr int kMaxCustomButtons = 127;
// +1 to ensure there's always space for WarningsMsgId button
static ToolbarButtonInfo gCustomButtons[kMaxCustomButtons + 1];
static int gCustomButtonsCount = 0;

static bool SkipBuiltInButton(const ToolbarButtonInfo& tbi) {
    return tbi.bmpIndex == TbIcon::None;
}

// table index -> live index map, filled on every AddAllToolbarButtons call:
// -1 for built-ins that were skipped, compact index otherwise.
// custom buttons live at sLiveBuiltInsCount + (tableIdx - kButtonsCount).
static int sLiveIndexForTable[kButtonsCount]{};
static int sLiveBuiltInsCount{};

// Map a table index (into GetToolbarButtonInfoByIdx space) to the live toolbar index.
// Returns -1 if skipped.
static int TableIndexToLive(int tableIdx) {
    if (tableIdx < 0) {
        return -1;
    }
    if (tableIdx < kButtonsCount) {
        return sLiveIndexForTable[tableIdx];
    }
    return sLiveBuiltInsCount + (tableIdx - kButtonsCount);
}

static void UpdateToolbarButtonStateByIdx(HWND hwnd, int idx, bool set, BYTE flag) {
    // Map table index to live index only for the main toolbar.
    // Secondary toolbars (Arch, Flashcard, Edit) use live indices directly via TB_COMMANDTOINDEX.
    MainWindow* win = FindMainWindowByHwnd(hwnd);
    if (win && hwnd == win->hwndToolbar) {
        int live = TableIndexToLive(idx);
        if (live < 0) {
            return; // skipped built-in (e.g. Scan Mode when showScanModeButton=false)
        }
        idx = live;
    }
    TBBUTTONINFOW bi{};
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_BYINDEX | TBIF_STATE;
    TbGetButtonInfo(hwnd, idx, &bi);
    BYTE newState = (BYTE)(set ? bi.fsState | flag : bi.fsState & ~flag);
    if (newState == bi.fsState) {
        // TB_SETBUTTONINFOW repaints the button even when nothing changes, which
        // flickers the toolbar (and the page-number controls floating over it)
        // e.g. on every page change while drag-selecting. Skip the no-op.
        return;
    }
    bi.fsState = newState;
    TbSetButtonInfo(hwnd, idx, &bi);
}

static int TotalButtonsCount() {
    return kButtonsCount + gCustomButtonsCount;
}

static ToolbarButtonInfo& GetToolbarButtonInfoByIdx(int idx) {
    if (idx < kButtonsCount) return gToolbarButtons[idx];
    return gCustomButtons[idx - kButtonsCount];
}

int GetToolbarButtonsByID(int cmdId, int (&buttons)[4]) {
    int nFound = 0;
    int n = TotalButtonsCount();
    for (int idx = 0; idx < n; idx++) {
        ToolbarButtonInfo& tb = GetToolbarButtonInfoByIdx(idx);
        int tbCmdId = tb.cmdId;
        auto* cmd = FindCustomCommand(tbCmdId);
        if (cmd) tbCmdId = cmd->origId;
        cmd = FindCustomCommand(cmdId);
        if (cmd) cmdId = cmd->origId;
        if (cmdId != tbCmdId) continue;
        buttons[nFound++] = idx;
        if (nFound >= 4) {
            return nFound;
        }
    }
    return nFound;
}

void SetToolbarButtonCheckedState(MainWindow* win, int cmdId, bool isChecked) {
    // Search main toolbar
    int buttons[4];
    int n = GetToolbarButtonsByID(cmdId, buttons);
    for (int i = 0; i < n; i++) {
        int idx = buttons[i];
        UpdateToolbarButtonStateByIdx(win->hwndToolbar, idx, isChecked, TBSTATE_CHECKED);
    }
    // Also search toolbar2 (arch tools) if it exists
    if (win->archTools.hwndToolbar2) {
        int count2 = (int)SendMessageW(win->archTools.hwndToolbar2, TB_BUTTONCOUNT, 0, 0);
        for (int idx = 0; idx < count2; idx++) {
            TBBUTTONINFOW bi{};
            bi.cbSize = sizeof(bi);
            bi.dwMask = TBIF_BYINDEX | TBIF_COMMAND;
            if (SendMessageW(win->archTools.hwndToolbar2, TB_GETBUTTONINFO, idx, (LPARAM)&bi)) {
                if (bi.idCommand == cmdId) {
                    UpdateToolbarButtonStateByIdx(win->archTools.hwndToolbar2, idx, isChecked, TBSTATE_CHECKED);
                    break;
                }
            }
        }
    }
    // Also search edit toolbar if it exists
    if (win->editTools.hwndToolbarEdit) {
        int countEdit = (int)SendMessageW(win->editTools.hwndToolbarEdit, TB_BUTTONCOUNT, 0, 0);
        for (int idx = 0; idx < countEdit; idx++) {
            TBBUTTONINFOW bi{};
            bi.cbSize = sizeof(bi);
            bi.dwMask = TBIF_BYINDEX | TBIF_COMMAND;
            if (SendMessageW(win->editTools.hwndToolbarEdit, TB_GETBUTTONINFO, idx, (LPARAM)&bi)) {
                if (bi.idCommand == cmdId) {
                    UpdateToolbarButtonStateByIdx(win->editTools.hwndToolbarEdit, idx, isChecked, TBSTATE_CHECKED);
                    break;
                }
            }
        }
    }
    // update gAnyToggleChecked: scan main toolbar for toggle buttons (BTNS_CHECK)
    gAnyToggleChecked = false;
    int count = (int)SendMessageW(win->hwndToolbar, TB_BUTTONCOUNT, 0, 0);
    for (int i = 0; i < count; i++) {
        TBBUTTONINFOW bi{};
        bi.cbSize = sizeof(bi);
        bi.dwMask = TBIF_BYINDEX | TBIF_STATE | TBIF_STYLE;
        if (SendMessageW(win->hwndToolbar, TB_GETBUTTONINFO, i, (LPARAM)&bi)) {
            if ((bi.fsStyle & BTNS_CHECK) && (bi.fsState & TBSTATE_CHECKED)) {
                gAnyToggleChecked = true;
                break;
            }
        }
    }
    // Also check toolbar2 for any toggles
    if (!gAnyToggleChecked && win->archTools.hwndToolbar2) {
        int count2 = (int)SendMessageW(win->archTools.hwndToolbar2, TB_BUTTONCOUNT, 0, 0);
        for (int i = 0; i < count2; i++) {
            TBBUTTONINFOW bi{};
            bi.cbSize = sizeof(bi);
            bi.dwMask = TBIF_BYINDEX | TBIF_STATE | TBIF_STYLE;
            if (SendMessageW(win->archTools.hwndToolbar2, TB_GETBUTTONINFO, i, (LPARAM)&bi)) {
                if ((bi.fsStyle & BTNS_CHECK) && (bi.fsState & TBSTATE_CHECKED)) {
                    gAnyToggleChecked = true;
                    break;
                }
            }
        }
    }
    // Also check edit toolbar for any toggles
    if (!gAnyToggleChecked && win->editTools.hwndToolbarEdit) {
        int countEdit = (int)SendMessageW(win->editTools.hwndToolbarEdit, TB_BUTTONCOUNT, 0, 0);
        for (int i = 0; i < countEdit; i++) {
            TBBUTTONINFOW bi{};
            bi.cbSize = sizeof(bi);
            bi.dwMask = TBIF_BYINDEX | TBIF_STATE | TBIF_STYLE;
            if (SendMessageW(win->editTools.hwndToolbarEdit, TB_GETBUTTONINFO, i, (LPARAM)&bi)) {
                if ((bi.fsStyle & BTNS_CHECK) && (bi.fsState & TBSTATE_CHECKED)) {
                    gAnyToggleChecked = true;
                    break;
                }
            }
        }
    }
}

void TbSetButtonDx(HWND hwndToolbar, int cmd, int dx) {
    TBBUTTONINFOW bi{};
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_SIZE;
    bi.cx = (WORD)dx;
    TbSetButtonInfo(hwndToolbar, cmd, &bi);
}

// which documents support rotation
static bool NeedsRotateUI(MainWindow* win) {
    if (IsBrowserDocController(win->ctrl)) {
        return false;
    }
    return true;
}

// some commands are only avialble in certain contexts
// we remove toolbar buttons for un-availalbe commands
static bool IsCmdAvailable(MainWindow* win, int cmdId) {
    switch (cmdId) {
        case CmdZoomFitWidthAndContinuous:
        case CmdZoomFitPageAndSinglePage:
            return !IsBrowserDocController(win->ctrl);
        case CmdRotateLeft:
        case CmdRotateRight:
            return NeedsRotateUI(win);
        case CmdFindFirst:
            // CHM has its own (WebView2/IE) find bar even though NeedsFindUI()
            // is false for it; show the Search button so it's reachable
            return NeedsFindUI(win) || IsBrowserDocController(win->ctrl);
        case CmdFindNext:
        case CmdFindPrev:
        case CmdFindToggleMatchCase:
        case CmdFindToggleMatchWholeWord:
            return NeedsFindUI(win);
        case CmdReadAloud:
            // opt-in: the button and its drop-down only show if asked for
            return gGlobalPrefs->toolbarShowReadAloud;
        case CmdArchToolsToggle:
            return gGlobalPrefs->archToolsEnabled;
        case PageInfoId:
            return true;
        default:
            break;
    }
    auto* ctx = NewBuildMenuCtx(win->CurrentTab(), Point{0, 0});
    AutoCall delCtx(DeleteBuildMenuCtx, ctx);
    // Toolbar buttons stay visible (but disabled) when no document is open, so
    // decide visibility as if a document were loaded; otherwise the no-document
    // gate in GetCommandVisibility would remove them. Document-type-specific
    // removals (e.g. for CHM/image collections) still apply when a real document
    // is loaded, and the enabled state is handled separately in IsCmdEnabled.
    ctx->isDocLoaded = true;
    bool remove, disable;
    GetCommandIdState(ctx, cmdId, &remove, &disable);
    return !remove;
}

bool IsCmdEnabled(MainWindow* win, int cmdId) {
    auto* ctx = NewBuildMenuCtx(win->CurrentTab(), Point{0, 0});
    AutoCall delCtx(DeleteBuildMenuCtx, ctx);

    switch (cmdId) {
        case CmdNextTab:
        case CmdPrevTab:
        case CmdNextTabSmart:
        case CmdPrevTabSmart:
            return SettingsUseTabs();
        case PageInfoId:
            return true;
        case CmdViewportCropV2Toggle:
        case CmdMarginTrimToggle:
        case CmdTrimConfig:
            // arch tools only: measuring over a cropped/trimmed view makes
            // no sense, so the buttons gray out while arch tools are on
            if (win->archTools.on) {
                return false;
            }
            break;
        case CmdViewportCropToggle: // scan view
            // scan view clashes with arch tools AND flashcards (unchanged)
            if (win->archTools.on || win->flashcard.on) {
                return false;
            }
            break;
        case CmdAutoScrollToggle:
            // autoscroll clashes with arch tools only; the flashcard toolbar
            // being open is fine, but STUDY mode disables it
            if (win->archTools.on || win->flashcard.studyMode) {
                return false;
            }
            break;
        case CmdFlashcardToggle:
            if (win->archTools.on || win->editTools.on) {
                return false;
            }
            break;
        case CmdArchToolsToggle:
            if (win->flashcard.on || win->editTools.on) {
                return false;
            }
            break;
        case CmdEditToolsToggle:
            // edit mode shares the toolbar-row slot logic with arch/flashcards:
            // only one of the three secondary toolbars at a time
            if (win->archTools.on || win->flashcard.on) {
                return false;
            }
            break;
        default:
            break;
    }

    bool remove, disable;
    GetCommandIdState(ctx, cmdId, &remove, &disable);
    if (remove || disable) {
        return false;
    }
    bool isAllowed = true;
    switch (cmdId) {
        case CmdOpenFile:
            isAllowed = CanAccessDisk();
            break;
        case CmdPrint:
            isAllowed = HasPermission(Perm::PrinterAccess);
            break;
        default:
            break;
    }
    if (!isAllowed) {
        return false;
    }

    // if no file is open, only enable buttons for commands that don't require a document
    // (custom toolbar buttons use a custom command id, the original command decides)
    // https://github.com/sumatrapdfreader/sumatrapdf/issues/5657
    if (!win->IsDocLoaded()) {
        int realCmdId = cmdId;
        auto* cmd = FindCustomCommand(cmdId);
        if (cmd) {
            realCmdId = cmd->origId;
        }
        return CmdWorksWithoutDocument(realCmdId);
    }

    switch (cmdId) {
        case CmdOpenFile:
            // opening different files isn't allowed in plugin mode
            return !gPluginMode;

#ifndef DISABLE_DOCUMENT_RESTRICTIONS
        case CmdPrint:
            return !win->AsFixed() || win->AsFixed()->GetEngine()->AllowsPrinting();
#endif

        case CmdFindFirst:
            return NeedsFindUI(win) || IsBrowserDocController(win->ctrl);

        case CmdFindNext:
        case CmdFindPrev: {
            // Need non-empty find text (hwndFindEdit is the active bar or floating window edit).
            if (!win->hwndFindEdit || HwndGetTextLen(win->hwndFindEdit) == 0) {
                return false;
            }
            // When we already know there are zero matches, disable next/prev.
            // Unknown count (scan pending / not started) still allows searching.
            if (win->ctrl && win->ctrl->CanFindInPage()) {
                if (win->browserFindTotal == 0) {
                    return false;
                }
                return true;
            }
            if (win->findCountValid && len(win->findCountPositions) == 0) {
                return false;
            }
            return true;
        }

        case CmdGoToNextPage:
            return win->ctrl->CurrentPageNo() < win->ctrl->PageCount();
        case CmdGoToPrevPage:
            return win->ctrl->CurrentPageNo() > 1;

        case CmdNavigateBack:
            return win->ctrl->CanNavigate(-1);
        case CmdNavigateForward:
            return win->ctrl->CanNavigate(1);

        default:
            return true;
    }
}

static TBBUTTON TbButtonFromButtonInfo(const ToolbarButtonInfo& bi, bool noTranslate = false) {
    TBBUTTON b{};
    b.idCommand = bi.cmdId;
    b.dwData = (ULONG_PTR)bi.groupId; // carried into TB_GETBUTTON for group-aware packing (also for separators)
    if (SkipBuiltInButton(bi)) {
        b.fsStyle = BTNS_SEP;
        return b;
    }
    b.iBitmap = (int)bi.bmpIndex;
    b.fsState = TBSTATE_ENABLED;
    b.fsStyle = BTNS_BUTTON;

    if (bi.cmdId == CmdReadAloud) {
        b.fsStyle |= BTNS_DROPDOWN;
    }

    if (bi.cmdId == CmdFindToggleMatchCase || bi.cmdId == CmdFindToggleMatchWholeWord ||
        bi.cmdId == CmdContrastToggle || bi.cmdId == CmdAutoScrollToggle || bi.cmdId == CmdViewportCropToggle ||
        bi.cmdId == CmdViewportCropV2Toggle || bi.cmdId == CmdMarginTrimToggle || bi.cmdId == CmdArchToolsToggle ||
        bi.cmdId == CmdFlashcardToggle || bi.cmdId == CmdEditToolsToggle || bi.cmdId == CmdToggleBookmarks ||
        bi.cmdId == CmdInvertColors || bi.cmdId == CmdPageHoldToggle) {
        b.fsStyle = BTNS_CHECK;
    }
    if (bi.bmpIndex == TbIcon::Text) {
        // b.fsStyle = BTNS_DROPDOWN;
        b.fsStyle |= BTNS_SHOWTEXT;
        b.fsStyle |= BTNS_AUTOSIZE;
    }
    Str s = noTranslate ? Str(bi.toolTip) : trans::GetTranslation(bi.toolTip);
    b.iString = (INT_PTR)CWStrTemp(s);
    return b;
}

// Set toolbar button tooltips taking current language into account.
void UpdateToolbarButtonsToolTipsForWindow(MainWindow* win) {
    TBBUTTONINFO binfo{};
    HWND hwnd = win->hwndToolbar;
    for (int i = 0; i < kButtonsCount; i++) {
        const ToolbarButtonInfo& bi = gToolbarButtons[i];
        if (!bi.toolTip) {
            continue;
        }
        if (bi.bmpIndex == TbIcon::Text) {
            continue;
        }
        int live = TableIndexToLive(i);
        if (live < 0) {
            continue; // skipped built-in
        }
        TempStr accelStr = AppendAccelKeyToMenuStringTemp(nullptr, bi.cmdId);
        TempStr s = trans::GetTranslation(bi.toolTip);
        if (accelStr) {
            Str accel = accelStr.len > 1 ? Str(accelStr.s + 1, accelStr.len - 1) : accelStr;
            TempStr s2 = fmt(" (%s)", accel);
            s = str::JoinTemp(s, s2);
        }

        binfo.cbSize = sizeof(TBBUTTONINFO);
        binfo.dwMask = TBIF_TEXT | TBIF_BYINDEX;
        binfo.pszText = CWStrTemp(s);
        TbSetButtonInfo(hwnd, live, &binfo);
    }
    // TODO: need an explicit tooltip window https://chatgpt.com/c/18fb77c8-761c-4314-a1ac-e55b93edfeef
#if 0
    if (gCustomToolbarButtons) {
        int n = gCustomToolbarButtons->Size();
        for (int i = 0; i < n; i++) {
            const ToolbarButtonInfo& bi = (*gCustomToolbarButtons)[i];
            TempStr accelStr = AppendAccelKeyToMenuStringTemp(nullptr, bi.cmdId);
            TempStr s = bi.toolTip;
            if (accelStr) {
                Str accel = accelStr.len > 1 ? Str(accelStr.s + 1, accelStr.len - 1) : accelStr;
                TempStr s2 = fmt(" (%s)", accel);
                s = str::JoinTemp(s, s2);
            }

            binfo.cbSize = sizeof(TBBUTTONINFO);
            binfo.dwMask = TBIF_TEXT | TBIF_BYINDEX;
            binfo.pszText = CWStrTemp(s);
            int live = sLiveBuiltInsCount + i;
            TbSetButtonInfo(hwnd, live, &binfo);
        }
    }
#endif
}

static void SetToolbarButtonImageByIdx(HWND hwnd, int idx, TbIcon icon) {
    // Map table index to live index only for the main toolbar.
    MainWindow* win = FindMainWindowByHwnd(hwnd);
    if (win && hwnd == win->hwndToolbar) {
        int live = TableIndexToLive(idx);
        if (live < 0) {
            return; // skipped built-in
        }
        idx = live;
    }
    TBBUTTONINFOW bi{};
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_BYINDEX | TBIF_IMAGE;
    TbGetButtonInfo(hwnd, idx, &bi);
    if (bi.iImage == (int)icon) {
        return; // TB_SETBUTTONINFOW always repaints; skip no-ops
    }
    bi.iImage = (int)icon;
    TbSetButtonInfo(hwnd, idx, &bi);
}

// sets button text, which the toolbar shows as its tooltip
static void SetToolbarButtonToolTipByIdx(HWND hwnd, int idx, int cmdId, Str s) {
    // Map table index to live index only for the main toolbar.
    MainWindow* win = FindMainWindowByHwnd(hwnd);
    if (win && hwnd == win->hwndToolbar) {
        int live = TableIndexToLive(idx);
        if (live < 0) {
            return; // skipped built-in
        }
        idx = live;
    }
    TempStr accelStr = AppendAccelKeyToMenuStringTemp(nullptr, cmdId);
    if (accelStr) {
        Str accel = accelStr.len > 1 ? Str(accelStr.s + 1, accelStr.len - 1) : accelStr;
        TempStr s2 = fmt(" (%s)", accel);
        s = str::JoinTemp(s, s2);
    }
    // TB_GETBUTTONINFO with TBIF_TEXT needs a buffer; skip SET when equal
    WCHAR prevBuf[256]{};
    TBBUTTONINFOW bi{};
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_BYINDEX | TBIF_TEXT;
    bi.pszText = prevBuf;
    bi.cchText = dimof(prevBuf);
    TbGetButtonInfo(hwnd, idx, &bi);
    if (str::Eq(ToUtf8Temp(prevBuf), s)) {
        return;
    }
    bi.pszText = CWStrTemp(s);
    bi.cchText = 0;
    TbSetButtonInfo(hwnd, idx, &bi);
}

// Posted (never sent) to the toolbar after a button-visibility change: comctl
// recomputes the button rects only after ToolbarUpdateStateForWindow returns, so
// the child windows anchored to a button (timer trio inside Autoscroll, page
// box) have to be repositioned on the next message-loop turn. Handled in
// WndProcToolbar. WM_APP + 0x424 is unused (0x421 TTS, 0x422 DPI settled).
static const UINT kMsgToolbarRelocateChildren = WM_APP + 0x424;

// The comctl tooltip control keys one tool per button by command id and takes a
// snapshot of each button's rect when the button is added; it never refreshes
// those rects afterwards. Hiding a button (TBSTATE_HIDDEN), widening the
// page-number slot or the wrap rebuild all shift live button rects while the
// tools keep pointing where the buttons used to be — tooltips then pop up over
// a neighbouring button or mid-air (the issue-5869 dump showed a uniform +85px
// drift on every button after the page box). Re-sync each visible button's
// tool rect with its live rect.
static void UpdateToolbarTooltipRects(HWND hwndToolbar) {
    HWND hwndTt = (HWND)SendMessageW(hwndToolbar, TB_GETTOOLTIPS, 0, 0);
    if (!hwndTt) {
        return;
    }
    int n = (int)SendMessageW(hwndToolbar, TB_BUTTONCOUNT, 0, 0);
    for (int i = 0; i < n; i++) {
        TBBUTTONINFOW bi{};
        bi.cbSize = sizeof(bi);
        bi.dwMask = TBIF_BYINDEX | TBIF_COMMAND | TBIF_STATE;
        if (TbGetButtonInfo(hwndToolbar, i, &bi) < 0) {
            continue;
        }
        if (bi.fsState & TBSTATE_HIDDEN) {
            continue;
        }
        RECT rc{};
        if (!SendMessageW(hwndToolbar, TB_GETITEMRECT, i, (LPARAM)&rc)) {
            continue;
        }
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.hwnd = hwndToolbar;
        ti.uId = (UINT_PTR)bi.idCommand;
        if (!SendMessageW(hwndTt, TTM_GETTOOLINFOW, 0, (LPARAM)&ti)) {
            continue; // no tool for this button (e.g. separators)
        }
        if (ti.rect.left == rc.left && ti.rect.top == rc.top && ti.rect.right == rc.right &&
            ti.rect.bottom == rc.bottom) {
            continue;
        }
        ti.rect = rc;
        SendMessageW(hwndTt, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    }
}

// TODO: this is called too often
// TODO: also set checked state instead of calling SetToolbarButtonCheckedState() all over
void ToolbarUpdateStateForWindow(MainWindow* win, bool setButtonsVisibility) {
    HWND hwnd = win->hwndToolbar;
    int n = TotalButtonsCount();
    for (int i = 0; i < n; i++) {
        auto& tb = GetToolbarButtonInfoByIdx(i);
        int cmdId = tb.cmdId;
        if (setButtonsVisibility && cmdId != WarningMsgId) {
            // D5: home overlay = focused mode — the Home button stays (checked,
            // active) and every other button hides until the overlay is off
            bool hide = win->showHomeOverlay ? cmdId != CmdOpenHome : !IsCmdAvailable(win, cmdId);
            UpdateToolbarButtonStateByIdx(hwnd, i, hide, TBSTATE_HIDDEN);
        }
        if (SkipBuiltInButton(tb)) {
            continue;
        }
        bool isEnabled = IsCmdEnabled(win, cmdId);
        UpdateToolbarButtonStateByIdx(hwnd, i, isEnabled, TBSTATE_ENABLED);

        if (cmdId == CmdReadAloud || cmdId == CmdPauseReadAloud) {
            bool speaking = TtsIsSpeaking();
            SetToolbarButtonImageByIdx(hwnd, i, speaking ? TbIcon::PauseSpeaking : TbIcon::Speak);
            // tooltip reflects what clicking the button will do
            Str tip = _TRA("Read Aloud");
            if (speaking) {
                tip = _TRA("Pause Reading");
            } else if (CanContinueReadAloud(win->CurrentTab())) {
                tip = _TRA("Continue Reading");
            }
            SetToolbarButtonToolTipByIdx(hwnd, i, cmdId, tip);
        }
    }

    // keep every toggle button's checked (ON) marker in sync with its state.
    // This is the central refresh (doc load, toggles, responsive rebuild), so
    // the markers survive re-adding buttons — the rebuild resets all state
    // and only this resync lights them again (user report: arch/fc/edit/invert
    // markers went dark after a window resize / doc reload).
    SetToolbarButtonCheckedState(win, CmdInvertColors, GetInvertPageColors());
    SetToolbarButtonCheckedState(win, CmdArchToolsToggle, win->archTools.on);
    SetToolbarButtonCheckedState(win, CmdFlashcardToggle, win->flashcard.on);
    SetToolbarButtonCheckedState(win, CmdEditToolsToggle, win->editTools.on);
    SetToolbarButtonCheckedState(win, CmdToggleBookmarks, win->uiState.tocVisible);
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, win->autoScroll.active);
    SetToolbarButtonCheckedState(win, CmdContrastToggle, win->contrastEnabled);
    SetToolbarButtonCheckedState(win, CmdViewportCropToggle, gGlobalPrefs->viewportCrop.enabled);
    DisplayModel* dmChecked = win->AsFixed();
    SetToolbarButtonCheckedState(win, CmdViewportCropV2Toggle, dmChecked ? dmChecked->viewportCropV2Enabled : false);
    SetToolbarButtonCheckedState(win, CmdMarginTrimToggle, dmChecked ? dmChecked->marginTrimEnabled : false);
    // Page Hold: checked for PDF or markdown hold
    bool holdActive = false;
    if (dmChecked) {
        holdActive = dmChecked->pageHold.active;
    } else {
        auto mmChecked = win->AsMarkdown();
        if (mmChecked) {
            holdActive = mmChecked->hold.active;
        }
    }
    SetToolbarButtonCheckedState(win, CmdPageHoldToggle, holdActive);
    // Crop Align (moved to Edit toolbar): sync checked state from archTools.toolMode
    SetToolbarButtonCheckedState(win, CmdArchAlign, win->archTools.toolMode == 5);
    SetToolbarButtonCheckedState(win, CmdArchPageCrop, win->archTools.toolMode == 6);

    // reposition the floating find bar over the search icon (and hide it if the
    // current document doesn't support find) when toolbar buttons change
    if (setButtonsVisibility) {
        UpdateToolbarFindText(win);
        // Buttons appearing/disappearing shift every button after them, so the
        // child windows anchored to a button (timer trio inside Autoscroll, page
        // box) must be repositioned too. Missing this left the trio at its old x
        // after a cold start (start page -> open a book), on top of the
        // neighbouring buttons (user 2026-10-22). Button rects lag the state
        // change, hence the posted relocation instead of a synchronous call.
        PostMessageW(win->hwndToolbar, kMsgToolbarRelocateChildren, 0, 0);
    }

    // update dirty (unsaved annotations) flag and tooltip on each tab
    if (win->tabsCtrl) {
        int nTabs = win->TabCount();
        for (int i = 0; i < nTabs; i++) {
            WindowTab* tab = win->GetTab(i);
            bool dirty = false;
            if (tab && tab->AsFixed()) {
                dirty = EngineHasUnsavedAnnotations(tab->AsFixed()->GetEngine());
            }
            // update tooltip before SetTabDirty (which rebuilds tooltips via LayoutTabs).
            // Must use MakeTabTooltipTemp (path+size); path-only overwrote size here.
            TabInfo* ti = win->tabsCtrl->GetTab(i);
            if (ti && tab && tab->filePath) {
                TempStr tooltip = MakeTabTooltipTemp(tab->filePath, dirty);
                str::ReplaceWithCopy(&ti->tooltip, tooltip);
            }
            win->tabsCtrl->SetTabDirty(i, dirty);
        }
    }
}

void SetToolbarButtonEnableState(MainWindow* win, int cmdId, bool isEnabled) {
    int buttons[4];
    int n = GetToolbarButtonsByID(cmdId, buttons);
    if (n == 0) return;
    for (int i = 0; i < n; i++) {
        int idx = buttons[i];
        UpdateToolbarButtonStateByIdx(win->hwndToolbar, idx, isEnabled, TBSTATE_ENABLED);
    }
}
// whether the current window context (presentation, about page) permits a
// toolbar at all, independent of the show/hide/overlay mode
static bool ToolbarContextAllows(MainWindow* win) {
    if (win->presentation) {
        return false;
    }
    return true;
}

// toolbar mode for this window: Fullscreen.Toolbar in fullscreen, else Toolbar
static int ToolbarModeForWindow(MainWindow* win) {
    if (win->isFullScreen) {
        return FullscreenToolbarModeFromPrefs();
    }
    return ToolbarModeFromPrefs();
}

bool ShouldShowToolbar(MainWindow* win) {
    if (!ToolbarContextAllows(win)) {
        return false;
    }
    int mode = ToolbarModeForWindow(win);
    return mode == kToolbarShow;
}

bool ShouldOverlayToolbar(MainWindow* win) {
    if (!ToolbarContextAllows(win)) {
        return false;
    }
    if (ToolbarModeForWindow(win) != kToolbarOverlay) {
        return false;
    }
    // don't float the overlay toolbar over the home / about page (only the
    // pinned "show" mode shows a toolbar there)
    if (win->IsCurrentTabAbout()) {
        return false;
    }
    return true;
}

// natural width of the toolbar content (buttons + page box); the find bar
// floats separately so the page-total label is the rightmost element
static int ToolbarNaturalWidth(MainWindow* win) {
    if (!win->hwndReBar || !win->hwndToolbar) {
        return 0;
    }
    Rect rRebar = HwndWindowRect(win->hwndReBar);
    Rect rTb = HwndWindowRect(win->hwndToolbar);
    int contentRight = rTb.x; // screen x of the rightmost content edge
    Size tbSz = TbGetMaxSize(win->hwndToolbar);
    contentRight = std::max(contentRight, rTb.x + tbSz.dx);
    if (win->hwndPageTotal && HwndIsVisible(win->hwndPageTotal)) {
        Rect rpt = HwndWindowRect(win->hwndPageTotal);
        contentRight = std::max(contentRight, rpt.x + rpt.dx);
    }
    int natW = (contentRight - rRebar.x) + DpiScale(win->hwndFrame, 12);
    return natW;
}

// canvas rectangle in frame-client coordinates
static Rect CanvasRectInFrame(MainWindow* win) {
    Rect rc = HwndWindowRect(win->hwndCanvas);
    Point tl = HwndScreenToClient(win->hwndFrame, rc.TL());
    return Rect(tl, rc.Size());
}

// when the overlay toolbar sits at the bottom, lift it above the horizontal
// scrollbar so it doesn't cover it. The height is reserved even when the
// scrollbar isn't currently visible, so the toolbar's position is stable.
static int OverlayToolbarBottomScrollbarOffset(MainWindow* win) {
    if (ScrollbarsAreHidden()) {
        return 0;
    }
    if (ScrollbarsUseOverlay()) {
        // smart/overlay: the thick overlay scrollbar height (see OverlayScrollbarCreate)
        return DpiScale(win->hwndFrame, 16);
    }
    // windows native horizontal scrollbar
    return DpiGetSystemMetrics(win->hwndFrame, SM_CYHSCROLL);
}

// rectangle (frame-client coords) the overlay toolbar occupies when shown
static Rect OverlayToolbarRect(MainWindow* win) {
    Rect canvas = CanvasRectInFrame(win);
    int natW = ToolbarNaturalWidth(win);
    if (natW <= 0 || natW > canvas.dx) {
        natW = canvas.dx;
    }
    int h = HwndWindowRect(win->hwndReBar).dy;
    int x = canvas.x + ((canvas.dx - natW) / 2);
    int y = canvas.y;
    if (ToolbarAtBottom()) {
        y = canvas.y + canvas.dy - h - OverlayToolbarBottomScrollbarOffset(win);
    }
    return Rect(x, y, natW, h);
}

// position/show the floating overlay toolbar; called on relayout and mouse move
void PositionOverlayToolbar(MainWindow* win) {
    if (!win->isToolbarOverlay || !win->hwndReBar) {
        return;
    }
    Rect r = OverlayToolbarRect(win);
    UINT flags = SWP_NOACTIVATE;
    flags |= win->toolbarOverlayShown ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
    SetWindowPos(win->hwndReBar, HWND_TOP, r.x, r.y, r.dx, r.dy, flags);
    if (!win->toolbarOverlayShown) {
        // repaint the canvas area the toolbar was covering
        HwndInvalidate(win->hwndCanvas);
        HwndInvalidateRect(win->hwndFrame, r, false);
    }
}

// whether the cursor is currently in the reveal band or over the toolbar
static bool OverlayToolbarShouldShowForCursor(MainWindow* win) {
    Point pt = GetCursorPosition();
    Point ptFrame = HwndScreenToClient(win->hwndFrame, pt);

    Rect tb = OverlayToolbarRect(win);
    // reveal band: spans the full canvas width so the toolbar also appears when
    // the mouse is to the left or right of it, and extends a bit past the
    // toolbar (toward the page) so it shows before the cursor reaches it
    Rect canvas = CanvasRectInFrame(win);
    int my = DpiScale(win->hwndFrame, 16);
    int bandY = ToolbarAtBottom() ? (tb.y - my) : tb.y;
    Rect band(canvas.x, bandY, canvas.dx, tb.dy + my);
    bool inBand = band.Contains(Point(ptFrame.x, ptFrame.y));

    // also keep shown while the cursor is over the toolbar window itself
    HWND hwndUnder = HwndWindowFromPoint(pt);
    bool overToolbar = hwndUnder && (hwndUnder == win->hwndReBar || hwndUnder == win->hwndToolbar ||
                                     IsChild(win->hwndReBar, hwndUnder));
    return inBand || overToolbar;
}

// the overlay toolbar must not vanish while it owns the keyboard focus (e.g.
// the user is typing a page number into the page box after Ctrl+G)
static bool OverlayToolbarHasFocus(MainWindow* win) {
    if (!win->hwndReBar) {
        return false;
    }
    HWND focus = GetFocus();
    if (!focus) {
        return false;
    }
    return focus == win->hwndReBar || focus == win->hwndToolbar || IsChild(win->hwndReBar, focus);
}

static void CancelOverlayHide(MainWindow* win) {
    if (win->toolbarOverlayHidePending) {
        KillTimer(win->hwndFrame, kHideOverlayToolbarTimerId);
        win->toolbarOverlayHidePending = false;
    }
}

static void ScheduleOverlayHide(MainWindow* win) {
    if (win->toolbarOverlayHidePending) {
        return; // already scheduled; don't keep pushing it out on every move
    }
    win->toolbarOverlayHidePending = true;
    SetTimer(win->hwndFrame, kHideOverlayToolbarTimerId, kDelayToolbarHide, nullptr);
}

static void SetOverlayShown(MainWindow* win, bool shown) {
    if (shown == win->toolbarOverlayShown) {
        return;
    }
    win->toolbarOverlayShown = shown;
    PositionOverlayToolbar(win);
}

// re-evaluate overlay toolbar visibility based on the cursor's screen position
void UpdateOverlayToolbarForMouse(MainWindow* win) {
    if (!win->isToolbarOverlay || !win->hwndReBar) {
        return;
    }
    bool show = OverlayToolbarShouldShowForCursor(win) || OverlayToolbarHasFocus(win);
    if (show) {
        CancelOverlayHide(win);
        SetOverlayShown(win, true);
    } else if (win->toolbarOverlayShown) {
        // don't hide immediately; give the user kDelayToolbarHide to come back
        ScheduleOverlayHide(win);
    }
}

// reveal the overlay toolbar right now, without waiting for the cursor to enter
// the reveal band. Used by commands that drive the toolbar from the keyboard
// (Ctrl+G): the toolbar stays up while it has the focus and auto-hides once the
// focus and the cursor are away from it.
void RevealOverlayToolbar(MainWindow* win) {
    if (!win->isToolbarOverlay || !win->hwndReBar) {
        return;
    }
    CancelOverlayHide(win);
    SetOverlayShown(win, true);
}

// handle the delayed-hide timer firing (kHideOverlayToolbarTimerId)
void OverlayToolbarHideTimerFired(MainWindow* win) {
    win->toolbarOverlayHidePending = false;
    KillTimer(win->hwndFrame, kHideOverlayToolbarTimerId);
    if (!win->isToolbarOverlay) {
        return;
    }
    // if the cursor came back near the top while the timer was pending, keep
    // the toolbar shown; otherwise hide it now
    if (OverlayToolbarShouldShowForCursor(win) || OverlayToolbarHasFocus(win)) {
        SetOverlayShown(win, true);
    } else {
        SetOverlayShown(win, false);
    }
}

void ShowOrHideToolbar(MainWindow* win) {
    bool show = ShouldShowToolbar(win);
    bool overlay = ShouldOverlayToolbar(win);
    if (show == win->isToolbarVisible && overlay == win->isToolbarOverlay) {
        return;
    }
    bool enteredOverlay = overlay && !win->isToolbarOverlay;
    win->isToolbarVisible = show;
    win->isToolbarOverlay = overlay;
    if (!overlay) {
        CancelOverlayHide(win);
        win->toolbarOverlayShown = false;
    }
    if (enteredOverlay) {
        // reveal immediately on entering overlay mode (e.g. via F8) so the
        // change is visible; it auto-hides after kDelayToolbarHide
        win->toolbarOverlayShown = true;
    }
    if (!show && !overlay) {
        // Move the focus out of the toolbar
        if (HwndIsFocused(win->hwndFindEdit) || HwndIsFocused(win->hwndPageEdit)) {
            HwndSetFocus(win->hwndFrame);
        }
    }
    ScheduleUiUpdate(win);
    if (enteredOverlay) {
        ScheduleOverlayHide(win);
    }
}

void UpdateFindbox(MainWindow* win) {
    // remove SS_WHITERECT so WM_CTLCOLORSTATIC controls the background color
    HwndSetWindowStyle(win->hwndPageBg, SS_WHITERECT, false);

    HwndInvalidate(win->hwndToolbar, true);
    if (HwndIsVisible(win->hwndFrame)) {
        UpdateWindow(win->hwndToolbar);
    }

    auto* cursorId = win->IsDocLoaded() ? IDC_IBEAM : IDC_ARROW;
    if (win->hwndFindEdit) {
        SetClassLongPtrW(win->hwndFindEdit, GCLP_HCURSOR, (LONG_PTR)GetCachedCursor(cursorId));
    }
}

// Width the timer trio (checkbox | "Timer:" | minutes edit) needs INSIDE the
// Autoscroll button, left of its label. Measured with the toolbar's own font
// (WM_GETFONT — the same font the controls receive), because it runs before
// the control HWNDs exist (button (re-)add time).
static int MeasureTimerTrioDx(MainWindow* win, HWND hwndToolbar) {
    int gap = DpiScale(win->hwndFrame, gToolbarTokens.ctrlGapX);
    int ctrlH = DpiScale(win->hwndFrame, gToolbarTokens.ctrlH);
    Size lbl = HwndMeasureText(hwndToolbar, "Timer:");
    Size edit = HwndMeasureText(hwndToolbar, "8888");
    int editW = std::max(edit.dx, DpiScale(win->hwndFrame, 20));
    return gap + ctrlH + gap + lbl.dx + gap + editW;
}

// Dim overlay for disabled toolbar buttons removed: GDI+ overlay on toolbar DC
// caused accumulation/black-out artifacts during autoscroll repaints. Disabled
// state is conveyed by text color via custom draw.

static LRESULT CALLBACK ReBarWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass,
                                     DWORD_PTR /*dwRefData*/) {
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
        auto* win = FindMainWindowByHwnd(hWnd);
        NMHDR* hdr = (NMHDR*)lParam;
        HWND chwnd = hdr->hwndFrom;
        if (hdr->code == NM_CUSTOMDRAW) {
            // Handle custom draw for all toolbars: main, Arch, Flashcard, Edit
            bool isToolbarCustomDraw = false;
            if (win) {
                isToolbarCustomDraw = (win->hwndToolbar == chwnd) || (win->archTools.hwndToolbar2 == chwnd) ||
                                      (win->flashcard.hwndToolbarFlashcard == chwnd) ||
                                      (win->editTools.hwndToolbarEdit == chwnd);
            }
            if (isToolbarCustomDraw) {
                NMTBCUSTOMDRAW* custDraw = (NMTBCUSTOMDRAW*)hdr;
                switch (custDraw->nmcd.dwDrawStage) {
                    case CDDS_PREPAINT:
                        return CDRF_NOTIFYITEMDRAW;

                    case CDDS_POSTPAINT:
                        // whole-control pass: runs after every item has been
                        // drawn (the icon paints AFTER CDDS_ITEMPOSTPAINT, so
                        // item-level dimming gets overdrawn). This is the only
                        // stage our subclass sees in dark mode, where the dmlib
                        // subclass owns the item-level ones. Keep the subclass
                        // chain alive: dmlib and the rebar's own proc still
                        // expect this notification.
                        {
                            // Dim overlay removed: GDI+ overlay on toolbar DC causes
                            // accumulation / black-out artifacts during autoscroll
                            // repaints. Disabled state is already conveyed by text color.
                            // If dimming is needed again, draw on the NMCD hdc with a
                            // single-pass overlay, not GetDC.
                        }
                        return DefSubclassProc(hWnd, uMsg, wParam, lParam);

                    case CDDS_ITEMPREPAINT: {
                        auto col = ThemeWindowTextColor();
                        UINT itemState = custDraw->nmcd.uItemState;
                        if (itemState & (CDIS_DISABLED | CDIS_GRAYED)) {
                            col = ThemeWindowTextDisabledColor();
                        }
                        // nmcd.dwItemSpec is the button INDEX; the old code fed
                        // it to TB_ISBUTTONCHECKED / TB_GETBUTTONINFO (both take
                        // a command id), so the checked-bold style and the
                        // postpaint text re-draw silently never ran and comctl's
                        // own draw of the space-padded label stood (user
                        // 2026-10-21: label artifacts at narrow widths)
                        HWND hwndToolbar = custDraw->nmcd.hdr.hwndFrom;
                        int btnIdx = (int)custDraw->nmcd.dwItemSpec;
                        bool isCheckedToggle = false;
                        bool isTextBtn = false;
                        TBBUTTONINFOW bi1{};
                        bi1.cbSize = sizeof(bi1);
                        bi1.dwMask = TBIF_BYINDEX | TBIF_COMMAND | TBIF_STYLE | TBIF_TEXT;
                        WCHAR tbuf1[256]{};
                        bi1.pszText = tbuf1;
                        bi1.cchText = dimof(tbuf1);
                        // TB_GETBUTTONINFOW returns the button INDEX — button 0
                        // is falsy, so a truthy test skips it (see the same trap
                        // in EnforceToolbarTextButtonWidths). Failure is negative.
                        if (TbGetButtonInfo(hwndToolbar, btnIdx, &bi1) >= 0) {
                            if (bi1.idCommand > 0 && SendMessageW(hwndToolbar, TB_ISBUTTONCHECKED, bi1.idCommand, 0)) {
                                col = ThemeWindowTextColor();
                                SelectObject(custDraw->nmcd.hdc, GetAppTreeFontEx(hwndToolbar, true, false));
                                isCheckedToggle = true;
                            }
                            // text buttons (BTNS_SHOWTEXT) need POSTPAINT so we can re-draw centered text
                            if (!isCheckedToggle && (bi1.fsStyle & BTNS_SHOWTEXT) && tbuf1[0]) {
                                isTextBtn = true;
                            }
                        }
                        custDraw->clrText = col;
                        SetTextColor(custDraw->nmcd.hdc, col);
                        return isTextBtn ? CDRF_NEWFONT | CDRF_NOTIFYPOSTPAINT : CDRF_NEWFONT;
                    }

                    case CDDS_ITEMPOSTPAINT: {
                        HWND hwndToolbar2 = custDraw->nmcd.hdr.hwndFrom;
                        int idx2 = (int)custDraw->nmcd.dwItemSpec;
                        TBBUTTONINFOW bi2{};
                        bi2.cbSize = sizeof(bi2);
                        // BYINDEX: nmcd.dwItemSpec is the item index — the old
                        // code passed it as a command id, the query failed and
                        // this re-draw (trimmed label, centered right of the
                        // trio) never ran
                        bi2.dwMask = TBIF_BYINDEX | TBIF_STYLE | TBIF_TEXT | TBIF_COMMAND;
                        WCHAR txtBuf[256]{};
                        bi2.pszText = txtBuf;
                        bi2.cchText = dimof(txtBuf);
                        TbGetButtonInfo(hwndToolbar2, idx2, &bi2);
                        if (!(bi2.fsStyle & BTNS_SHOWTEXT) || !txtBuf[0]) return CDRF_DODEFAULT;
                        RECT rcBtn{};
                        SendMessageW(hwndToolbar2, TB_GETITEMRECT, idx2, (LPARAM)&rcBtn);
                        WCHAR* txt = txtBuf;
                        // labels carry leading spaces that reserve the pad (see
                        // EnforceToolbarTextButtonWidths) — draw the real label
                        while (*txt == L' ') {
                            txt++;
                        }
                        if (bi2.idCommand == CmdAutoScrollToggle) {
                            // this button also hosts the timer trio on its left
                            // (widened for exactly that): keep the label inside
                            // the remaining right part so it can't slide under
                            // the edit box
                            MainWindow* win2 = FindMainWindowByHwnd(hwndToolbar2);
                            if (win2) {
                                rcBtn.left += MeasureTimerTrioDx(win2, hwndToolbar2);
                            }
                        }
                        HFONT fnt = (HFONT)SendMessageW(hwndToolbar2, WM_GETFONT, 0, 0);
                        HGDIOBJ oldF = SelectObject(custDraw->nmcd.hdc, fnt);
                        SetBkMode(custDraw->nmcd.hdc, TRANSPARENT);
                        DrawTextW(custDraw->nmcd.hdc, txt, -1, &rcBtn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                        SelectObject(custDraw->nmcd.hdc, oldF);
                        return CDRF_DODEFAULT;
                    }
                    default:
                        break;
                }
            }
        }
    }
    // allow window dragging from empty rebar area (main toolbar)
    if (WM_LBUTTONDOWN == uMsg) {
        auto* win = FindMainWindowByHwnd(hWnd);
        if (win && win->tabsInTitlebar) {
            HWND hwndFrame = GetAncestor(hWnd, GA_ROOT);
            ReleaseCapture();
            SendMessageW(hwndFrame, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }
    }
    if (WM_LBUTTONDBLCLK == uMsg) {
        auto* win = FindMainWindowByHwnd(hWnd);
        if (win && win->tabsInTitlebar) {
            HWND hwndFrame = GetAncestor(hWnd, GA_ROOT);
            WPARAM cmd = IsZoomed(hwndFrame) ? SC_RESTORE : SC_MAXIMIZE;
            PostMessageW(hwndFrame, WM_SYSCOMMAND, cmd, 0);
            return 0;
        }
    }
    // keep the overlay toolbar visible while the mouse is over it, and re-evaluate
    // (likely hiding it) once the mouse leaves
    if (WM_MOUSEMOVE == uMsg || WM_MOUSELEAVE == uMsg) {
        auto* win = FindMainWindowByHwnd(hWnd);
        if (win && win->isToolbarOverlay) {
            if (WM_MOUSEMOVE == uMsg) {
                TRACKMOUSEEVENT tme{sizeof(TRACKMOUSEEVENT), TME_LEAVE, hWnd, 0};
                TrackMouseEvent(&tme);
            }
            UpdateOverlayToolbarForMouse(win);
        }
    }
    if (WM_NCDESTROY == uMsg) {
        RemoveWindowSubclass(hWnd, ReBarWndProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

static WNDPROC DefWndProcEditBg = nullptr;
static LRESULT CALLBACK WndProcEditBg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    LRESULT res = CallWindowProc(DefWndProcEditBg, hwnd, msg, wp, lp);
    if (msg == WM_PAINT) {
        HDC hdc = GetDC(hwnd);
        RECT rc = ToRECT(HwndClientRect(hwnd));
        COLORREF bgCol2 = ThemeControlBackgroundColor();
        COLORREF col = AccentColor(bgCol2, 40);
        HBRUSH br = CreateSolidBrush(col);
        FrameRect(hdc, &rc, br);
        DeleteObject(br);
        ReleaseDC(hwnd, hdc);
    }
    return res;
}

// (Re-)add all toolbar buttons: built-ins from gToolbarButtons plus the
// user's custom-command buttons. comctl computes wrap points ONLY when
// buttons are added (TB_SETROWS with the current row count is a no-op and a
// TB_SETBUTTONSIZE nudge doesn't re-wrap either), so a resize re-wrap means
// deleting and re-adding every button at the current width.
static void AddAllToolbarButtons(MainWindow* win, HWND hwndToolbar, const bool* wrapAfter = nullptr) {
    TBBUTTON tbButtons[kButtonsCount];
    int j = 0; // compacted output index (live button position)
    for (int i = 0; i < kButtonsCount; i++) {
        sLiveIndexForTable[i] = -1; // fold init into main loop
        if (gToolbarButtons[i].cmdId == CmdViewportCropToggle && !gGlobalPrefs->showScanModeButton) {
            continue; // Scan Mode stays -1 when hidden
        }
        tbButtons[j] = TbButtonFromButtonInfo(gToolbarButtons[i]);
        sLiveIndexForTable[i] = j;
        if (wrapAfter && wrapAfter[j]) {
            tbButtons[j].fsState |= TBSTATE_WRAP;
        }
        j++;
    }
    int nLiveButtons = j;
    sLiveBuiltInsCount = j;
    // The Autoscroll button hosts the timer trio inside its rect (see
    // PositionToolbarChildWindows). comctl RECOMPUTES the width of text
    // buttons from their label on every layout pass, so an explicit
    // TB_SETBUTTONINFO cx never sticks (measured: Enforce sends set=193, the
    // button stays cx=78). The comctl-native way to reserve that room is to
    // bake it into the label: leading spaces widen the BTNS_AUTOSIZE button
    // and wrap WITH the group; the item-postpaint draw trims them and draws
    // the real label right of the trio (user 2026-10-16).
    {
        // a space is much narrower than an 'n' (comctl measured 14 'n'-based
        // spaces at ~4px each): derive the real space width from the
        // difference of two measured strings
        int spaceDx = HwndMeasureText(hwndToolbar, "n n").dx - HwndMeasureText(hwndToolbar, "nn").dx;
        int trioDx = MeasureTimerTrioDx(win, hwndToolbar);
        // the spaces ARE the button's width mechanism (comctl re-derives
        // BTNS_SHOWTEXT cx from the string): they must cover the trio PLUS
        // slack, because comctl draws the whole string and the visible label
        // starts only after the spaces — without slack the label's tail
        // clipped at the button's right edge (user 2026-10-21)
        int slack = DpiScale(win->hwndFrame, 24);
        int nSpaces = spaceDx > 0 ? (trioDx + slack + spaceDx - 1) / spaceDx + 1 : 0;
        for (int k = 0; k < nLiveButtons; k++) {
            // Find the Autoscroll button in the compacted array
            if (tbButtons[k].idCommand != CmdAutoScrollToggle || nSpaces <= 0) {
                continue;
            }
            WCHAR* oldLbl = (WCHAR*)tbButtons[k].iString;
            if (!oldLbl) {
                continue;
            }
            int oldLen = lstrlenW(oldLbl);
            WCHAR* buf = AllocArrayTemp<WCHAR>(nSpaces + oldLen + 1);
            for (int m = 0; m < nSpaces; m++) {
                buf[m] = L' ';
            }
            memcpy(buf + nSpaces, oldLbl, oldLen * sizeof(WCHAR));
            buf[nSpaces + oldLen] = 0;
            tbButtons[k].iString = (INT_PTR)buf;
        }
    }
    TbAddButtons(hwndToolbar, nLiveButtons, tbButtons);

    TBBUTTON* buttons = AllocArrayTemp<TBBUTTON>(gCustomButtonsCount);
    for (int i = 0; i < gCustomButtonsCount; i++) {
        ToolbarButtonInfo& tbi = gCustomButtons[i];
        buttons[i] = TbButtonFromButtonInfo(tbi, true);
        if (wrapAfter && kButtonsCount + i < 128 && wrapAfter[kButtonsCount + i]) {
            buttons[i].fsState |= TBSTATE_WRAP;
        }
    }
    TbAddButtons(hwndToolbar, gCustomButtonsCount, buttons);
    // buttons were (re-)added: align the tooltip tools with the fresh layout
    UpdateToolbarTooltipRects(hwndToolbar);
}

// Greedy GROUP packing for the wrap-on-narrow rebuild (user: "revisar os
// blocos e criar algo mais coerente"). comctl's TB_SETROWS BALANCES row
// widths (half the buttons drop to the next row at once) and its own
// auto-wrap splits groups mid-way. Instead: groups = button segments split
// at BTNS_SEP (each separator trails the group it closes); a row break is
// planned only at a group boundary, when the next group no longer fits.
// wrapAfter[i] = break AFTER button i (live index, same order as the add
// table); returns true when at least one break was planned.
static bool PackToolbarGroupsByWidth(HWND hwndToolbar, int nBtns, int availDx, bool* wrapAfter, int wrapAfterCap) {
    if (nBtns <= 0 || nBtns > wrapAfterCap || availDx <= 0) {
        return false;
    }
    for (int i = 0; i < nBtns; i++) {
        wrapAfter[i] = false;
    }
    // walk once collecting group extents: [groupStart .. sepIdx], dx = sum of
    // visible widths (hidden buttons report empty rects and are skipped)
    struct GroupSpan {
        int lastVis;
        int lastVisNonSep; // last visible button that is NOT a separator
        int dx;
    };
    GroupSpan* groups = AllocArrayTemp<GroupSpan>(nBtns);
    int nGroups = 0;
    int gDx = 0;
    int gLastVis = -1;
    int gLastVisNonSep = -1;
    int curGroupId = 0; // groupId of the group currently being collected
    // T1: groups are declared by groupId on gToolbarButtons (Toolbar.cpp:68-74).
    // A separator with groupId==0 is a REAL boundary between groups where a wrap
    // break may happen. Buttons/separators sharing a non-zero groupId pack as ONE
    // group and are never split — e.g. the Contrast button stays with its own -/+
    // and the Autoscroll button stays with its speed trio. The break happens only
    // BETWEEN groups.
    for (int i = 0; i < nBtns; i++) {
        TBBUTTON tbb{};
        bool got = SendMessageW(hwndToolbar, TB_GETBUTTON, (WPARAM)i, (LPARAM)&tbb);
        bool isSep = got && (tbb.fsStyle & BTNS_SEP);
        int groupId = got ? (int)tbb.dwData : 0; // dwData carries the button's groupId
        RECT rc{};
        bool vis = SendMessageW(hwndToolbar, TB_GETITEMRECT, (WPARAM)i, (LPARAM)&rc) && rc.right > rc.left;
        // Decide the group boundary BEFORE this button joins the pending group.
        bool closeGroup = false;
        bool hadContent = (gLastVis >= 0); // pending group already has visible content
        if (isSep && groupId == 0) {
            // real boundary separator trails the current group: its width joins
            // the group, then the group closes.
            closeGroup = hadContent;
            if (closeGroup && vis) {
                gDx += rc.right - rc.left;
                gLastVis = i; // separator is the group's last visible member
            }
        } else if (!isSep && groupId == 0) {
            // standalone button: close the pending group first, then this button
            // starts its own singleton group.
            closeGroup = hadContent;
        } else if (!isSep && groupId != 0 && groupId != curGroupId && curGroupId != 0) {
            // different non-zero group id: close the current group first.
            closeGroup = hadContent;
        }

        if (closeGroup) {
            groups[nGroups++] = {gLastVis, gLastVisNonSep, gDx};
            gDx = 0;
            gLastVis = -1;
            gLastVisNonSep = -1;
            curGroupId = 0;
        }

        // join the (new or continuing) pending group
        if (vis && !(isSep && groupId == 0)) { // trailing separator already added above
            gDx += rc.right - rc.left;
            gLastVis = i;
            if (!isSep) {
                gLastVisNonSep = i;
            }
        }
        if (!isSep && groupId != 0) {
            curGroupId = groupId;
        }
    }
    // close the last pending group
    if (gLastVis >= 0) {
        groups[nGroups++] = {gLastVis, gLastVisNonSep, gDx};
    }
    // greedy pack: break before a group that doesn't fit (never when the row
    // is still empty — an oversized group overflows its own row). The break
    // is marked on the last visible NON-separator button of the row being
    // closed: the trailing separator becomes hidden right after the rebuild
    // (ToolbarUpdateStateForWindow) and a TBSTATE_WRAP on a hidden button is
    // lost; zero-width groups (all-hidden members) are skipped — indexing
    // wrapAfter[-1] would corrupt the stack.
    int rowRight = 0;
    bool any = false;
    for (int g = 0; g < nGroups; g++) {
        if (rowRight > 0 && rowRight + groups[g].dx > availDx) {
            for (int p = g - 1; p >= 0; p--) {
                int mark = groups[p].lastVisNonSep >= 0 ? groups[p].lastVisNonSep : groups[p].lastVis;
                if (mark >= 0) {
                    wrapAfter[mark] = true;
                    any = true;
                    break;
                }
            }
            rowRight = 0;
        }
        rowRight += groups[g].dx;
    }
    return any;
}

// D12: comctl's BTNS_AUTOSIZE can under-size text buttons — the label is
// measured once at insert time (stale/default font, icon-slot heuristics),
// so the drawn label ends up clipped/ellipsized ("Auto-s..."). Enforce a
// measured minimum width per text button: label dx via the toolbar's own
// font (WM_GETFONT — the same font the CDDS_ITEMPOSTPAINT centered draw
// uses) plus padding. Only ever widens, never shrinks. Callers run this
// right after (re-)adding the buttons, BEFORE the wrap loop so row wrapping
// sees the final widths.
// j-roundtrip debug: what the last Enforce pass computed / attempted (read
// back by the d6b pipe line — -for-testing writes no log files)
static int sDbgAutoscrollNeeded = -1;
static int sDbgAutoscrollSet = -1;
// the width the last group-pack planned against (d6 pipe: packAvail) — also
// the self-heal key in ToolbarRewrapAfterSizing: a pack that ran at a stale
// rebar width mid-transition is redone when the rebar settles
// Per-toolbar state (indexed by HWND handle)
static struct ToolbarPackState {
    HWND hwnd = nullptr;
    int lastBuiltDx = -1;
    int lastPackedAvailDx = -1;
} sToolbarPackStates[4]; // main, arch, flashcard, edit

static int FindToolbarStateIndex(HWND hwndToolbar) {
    for (int i = 0; i < 4; i++) {
        if (sToolbarPackStates[i].hwnd == hwndToolbar) {
            return i;
        }
    }
    // Find empty slot
    for (int i = 0; i < 4; i++) {
        if (sToolbarPackStates[i].hwnd == nullptr) {
            sToolbarPackStates[i].hwnd = hwndToolbar;
            return i;
        }
    }
    return 0; // fallback
}

static int sDbgPackRebarDx = -1;
static int sDbgPackRows = -1;
static int sDbgPackMarkIdx[4] = {-1, -1, -1, -1}; // first planned break indices

static void EnforceToolbarTextButtonWidths(MainWindow* win, HWND hwndToolbar) {
    sDbgAutoscrollNeeded = -1;
    sDbgAutoscrollSet = -1;
    int n = (int)SendMessageW(hwndToolbar, TB_BUTTONCOUNT, 0, 0);
    for (int i = 0; i < n; i++) {
        TBBUTTONINFOW bi{};
        bi.cbSize = sizeof(bi);
        bi.dwMask = TBIF_BYINDEX | TBIF_STYLE | TBIF_TEXT | TBIF_SIZE | TBIF_COMMAND;
        WCHAR txtBuf[256]{};
        bi.pszText = txtBuf;
        bi.cchText = dimof(txtBuf);
        // TB_GETBUTTONINFOW returns the button INDEX, so button 0 reports 0 —
        // testing the result for truthiness skipped index 0 everywhere (the
        // first text button of a toolbar was never widened: "+Text" on the Edit
        // toolbar stayed at its untruncated-width and rendered "+Te...").
        // Failure is negative (see TbGetButtonInfo's ReportDebugIf).
        if (TbGetButtonInfo(hwndToolbar, i, &bi) < 0) {
            continue;
        }
        if (!(bi.fsStyle & BTNS_SHOWTEXT) || !txtBuf[0]) {
            continue;
        }
        // the Flashcard "Study" button reserves room for its embedded timer trio
        // with leading spaces baked into the label (FlashcardToolbarCreate);
        // pinning cx and dropping BTNS_AUTOSIZE would collapse that reservation
        if (bi.idCommand == CmdFlashcardStudy) {
            continue;
        }
        // the +/- buttons for autoscroll speed and contrast should be COMPACT
        // (only as wide as the symbol needs) — skip the width enforcement so
        // BTNS_AUTOSIZE derives natural width from the 1-char label; the
        // item-postpaint draw path trims leading spaces gracefully (no spaces = no trim)
        if (bi.idCommand == CmdAutoScrollSpeedDown || bi.idCommand == CmdAutoScrollSpeedUp ||
            bi.idCommand == CmdContrastDecrease || bi.idCommand == CmdContrastIncrease) {
            continue;
        }
        // our labels carry leading spaces that reserve width (see the padding
        // block below) — measure and re-pad only the real label, else every pass
        // would add more spaces
        int nLead = 0;
        while (txtBuf[nLead] == L' ') {
            nLead++;
        }
        TempStr label = ToUtf8Temp(WStr(txtBuf + nLead));
        Size sz = HwndMeasureText(hwndToolbar, label);
        int pad = DpiScale(win->hwndFrame, 12);
        int needed = sz.dx + pad;
        bool isAutoscroll = bi.idCommand == CmdAutoScrollToggle;
        if (isAutoscroll) {
            // the timer trio lives inside this button, left of the label (see
            // PositionToolbarChildWindows)
            needed += MeasureTimerTrioDx(win, hwndToolbar);
            sDbgAutoscrollNeeded = needed;
        }
        // the pad must be part of the LABEL, not just of cx: comctl re-derives
        // every BTNS_SHOWTEXT width from the string on its own layout passes
        // (measured: set=309 -> cx=194) and those passes run after ours, so a
        // button whose label is exactly as wide as its text comes back
        // ellipsized ("Flashcard" -> "Flash...", "+Text" -> "+Te...") even
        // though we pinned cx. Reserving the pad as leading spaces is comctl's
        // own mechanism (Autoscroll and the Flashcard Study button already use
        // it) — its derivation then includes the pad, and the draw subclasses
        // trim the spaces before painting. Measured space width, not an assumed
        // one: a space is much narrower than an 'n'.
        bool labelPadded = false;
        {
            // Autoscroll is excluded: its label's leading spaces ARE the timer
            // trio reservation (added by AddAllToolbarButtons) and measured
            // into `needed` above — rewriting them with pad-only spaces would
            // shrink the button under the trio.
            int spaceDx = HwndMeasureText(hwndToolbar, "n n").dx - HwndMeasureText(hwndToolbar, "nn").dx;
            if (!isAutoscroll && spaceDx > 0) {
                int nSpaces = (pad + spaceDx - 1) / spaceDx;
                // the label already carrying exactly this reservation is the
                // steady state — don't re-set TBIF_TEXT for it (comctl re-lays
                // out on every text write, and this pass runs during relayouts)
                labelPadded = true;
                if (nLead != nSpaces) {
                    WCHAR padded[256]{};
                    int nPadded = 0;
                    for (int k = 0; k < nSpaces && nPadded < dimof(padded) - 1; k++) {
                        padded[nPadded++] = L' ';
                    }
                    for (int k = nLead; txtBuf[k] && nPadded < dimof(padded) - 1; k++) {
                        padded[nPadded++] = txtBuf[k];
                    }
                    TBBUTTONINFOW biTxt{};
                    biTxt.cbSize = sizeof(biTxt);
                    biTxt.dwMask = TBIF_TEXT;
                    biTxt.idCommand = bi.idCommand;
                    biTxt.pszText = padded;
                    biTxt.cchText = nPadded;
                    TbSetButtonInfo(hwndToolbar, bi.idCommand, &biTxt);
                }
            }
        }
        // The explicit cx never sticks for the Autoscroll button: comctl
        // re-derives BTNS_SHOWTEXT widths from the string on every layout pass
        // (measured: set=309 -> cx=194), and the transient wider layout PAINTS,
        // leaving ghost label pixels right of the button when comctl shrinks
        // back. Its width is owned by the leading spaces baked into the label
        // (see AddAllToolbarButtons), which reserve trioDx + slack instead.
        // Same for every label padded above: the string already carries the
        // pad, so a cx pin would only fight comctl's (correct) derivation.
        if (!labelPadded && (int)bi.cx < needed) {
            TBBUTTONINFOW biSet{};
            biSet.cbSize = sizeof(biSet);
            biSet.dwMask = TBIF_SIZE;
            biSet.idCommand = bi.idCommand;
            biSet.cx = needed;
            // BTNS_AUTOSIZE makes comctl IGNORE TBIF_SIZE (the width never
            // stuck) — clear the style so the explicit width actually applies.
            // This is needed for ALL text buttons, not just Autoscroll.
            biSet.dwMask |= TBIF_STYLE;
            biSet.fsStyle = (BYTE)(bi.fsStyle & ~BTNS_AUTOSIZE);
            if (isAutoscroll) {
                sDbgAutoscrollSet = needed;
            }
            // NOTE: must go through TbSetButtonInfo — the helper sends
            // TB_SETBUTTONINFOW; a raw SendMessage with TB_SETBUTTONINFO sends
            // the ANSI message number and comctl silently ignores the
            // TBBUTTONINFOW struct (the width never stuck)
            TbSetButtonInfo(hwndToolbar, bi.idCommand, &biSet);
        }
    }
}

// Public wrapper so secondary toolbars (Arch / Edit) run the same BTNS_SHOWTEXT
// width derivation as the main toolbar — comctl derives those widths lazily,
// so without an explicit pass their text labels get truncated (ellipsis).
// Skip autoscroll special-case: idCommand never equals CmdAutoScrollToggle for
// secondary-toolbar buttons.
void ToolbarEnforceSecondaryTextWidths(MainWindow* win, HWND hwndToolbar) {
    if (!win || !hwndToolbar) {
        return;
    }
    EnforceToolbarTextButtonWidths(win, hwndToolbar);
}

// Post-add text-button sizing for secondary toolbars: comctl derives
// BTNS_SHOWTEXT button widths lazily, so every caller must force TB_AUTOSIZE
// then pin explicit cx = label+pad, else labels render truncated (ellipsis).
void PostAddTextButtonSizing(MainWindow* win, HWND hwndToolbar) {
    TbAutosIZE(hwndToolbar);
    ToolbarEnforceSecondaryTextWidths(win, hwndToolbar);
}

// Delete and re-add every button so comctl lays out FRESH wrap points for the
// current width (user request: buttons that don't fit move down to the next
// row and the band grows taller). Adding buttons resets their state to the
// TBBUTTON defaults, so every piece of per-button state is re-applied right
// after: hidden/enabled (ToolbarUpdateStateForWindow), the checked toggles
// and the zoom-layout checks, the page box, and the floating timer controls.
// sToolbarRewrapStates is defined later (~1632) but written from here; forward
// declared so RebuildToolbarButtonsForWidth can sync the rewrap guard.
static struct ToolbarPackState sToolbarRewrapStates[4];
static void RebuildToolbarButtonsForWidth(MainWindow* win, HWND hwndToolbar) {
    DWORD sz = (DWORD)SendMessageW(hwndToolbar, TB_GETBUTTONSIZE, 0, 0);
    int dxBtn = LOWORD(sz);
    int dyBtn = HIWORD(sz);

    int count = (int)SendMessageW(hwndToolbar, TB_BUTTONCOUNT, 0, 0);
    for (int i = 0; i < count; i++) {
        SendMessageW(hwndToolbar, TB_DELETEBUTTON, 0, 0);
    }
    AddAllToolbarButtons(win, hwndToolbar);
    if (dxBtn > 0 && dyBtn > 0) {
        TbSetButtonSize(hwndToolbar, Size(dxBtn, dyBtn));
    }
    EnforceToolbarTextButtonWidths(win, hwndToolbar);

    // Group-coherent wrap (user: wrap por blocos, não "varios de uma vez"):
    // force one row to measure true per-button widths, greedily pack GROUPS
    // (segments split at separators) into rows, and re-add with the break
    // points baked in as TBSTATE_WRAP (a separator's state can't be written
    // back by id — they share cmdId 0). No TB_SETROWS balancing.
    RECT rcClient{};
    GetClientRect(hwndToolbar, &rcClient);
    int nBtns = (int)SendMessageW(hwndToolbar, TB_BUTTONCOUNT, 0, 0);
    if (nBtns > 0 && rcClient.right > 0) {
        // comctl derives BTNS_SHOWTEXT widths from their strings lazily —
        // right after (re-)adding, TB_GETITEMRECT still reports the default
        // width, and a group pack against those stale rects plans the wrong
        // breaks (the Autoscroll group overflowed the row instead of
        // wrapping). TB_AUTOSIZE forces the derivation NOW.
        TbAutosIZE(hwndToolbar);
        SendMessageW(hwndToolbar, TB_SETROWS, MAKEWPARAM(1, TRUE), 0);
        // pack against the REBAR's client width: the toolbar child's own
        // client can lag mid-transition (a stale transient width measured
        // during an earlier layout pass), while the rebar client is the
        // authoritative target — the Design B band write below sets the
        // band cx to exactly this, so the child ends up this wide
        HWND hwndRebarP = GetParent(hwndToolbar);
        int availDx = hwndRebarP ? HwndClientRect(hwndRebarP).dx : rcClient.right;
        int stateIdx = FindToolbarStateIndex(hwndToolbar);
        sToolbarPackStates[stateIdx].lastPackedAvailDx = availDx;
        // rewrap-guard sync: ToolbarRewrapAfterSizing compares its hysteresis
        // against THIS array's lastPackedAvailDx — the pack table was split
        // from the rewrap table (1302/1632) and this write used to land only
        // in sToolbarPackStates, leaving the rewrap guard orphaned at -1 and
        // re-wrapping (flicker) forever while wraps keep changing on narrow
        // frames. See TODO Toolbars Flickering.
        sToolbarRewrapStates[stateIdx].lastPackedAvailDx = availDx;
        sDbgPackRebarDx = hwndRebarP ? HwndClientRect(hwndRebarP).dx : -1;
        bool wrapAfter[kButtonsCount + 8];
        sDbgPackRows = 1;
        sDbgPackMarkIdx[0] = sDbgPackMarkIdx[1] = sDbgPackMarkIdx[2] = sDbgPackMarkIdx[3] = -1;
        if (availDx > 0 && PackToolbarGroupsByWidth(hwndToolbar, nBtns, availDx, wrapAfter, dimof(wrapAfter))) {
            sDbgPackRows = 0;
            for (int i = 0, m = 0; i < nBtns; i++) {
                if (wrapAfter[i]) {
                    sDbgPackRows++;
                    if (m < 4) {
                        sDbgPackMarkIdx[m++] = i;
                    }
                }
            }
            for (int i = 0; i < nBtns; i++) {
                SendMessageW(hwndToolbar, TB_DELETEBUTTON, 0, 0);
            }
            AddAllToolbarButtons(win, hwndToolbar, wrapAfter);
            // the re-add reset the enforced text widths; re-apply (same
            // deterministic measurements, so the wrap plan stays valid)
            EnforceToolbarTextButtonWidths(win, hwndToolbar);
        }
    }

    // Design B: the REBUILD is the only writer of the band's ideal width
    // (RBBIM_SIZE cx): set it to the rebar's client width so the band always
    // fills the rebar (never exceeds it -> no child collapse), independent of
    // whatever transient width the rebar reported during the resize storm.
    {
        HWND hwndRebar = GetParent(hwndToolbar);
        if (hwndRebar) {
            REBARBANDINFOW rbiC{};
            rbiC.cbSize = sizeof(rbiC);
            rbiC.fMask = RBBIM_SIZE;
            rbiC.cx = (UINT)HwndClientRect(hwndRebar).dx;
            SendMessageW(hwndRebar, RB_SETBANDINFO, 0, (LPARAM)&rbiC);
        }
    }

    // adding buttons reset every per-button state: re-apply visibility /
    // enabled, the checked toggles, the zoom-layout checks and the tooltips
    // (the accel suffix lives in the tooltip, not the button label)
    ToolbarUpdateStateForWindow(win, true);
    UpdateToolbarButtonsToolTipsForWindow(win);
    UpdateToolbarState(win);
    SetToolbarButtonCheckedState(win, CmdToggleBookmarks, win->uiState.tocVisible);
    SetToolbarButtonCheckedState(win, CmdAutoScrollToggle, win->autoScroll.active);
    SetToolbarButtonCheckedState(win, CmdContrastToggle, win->contrastEnabled);
    SetToolbarButtonCheckedState(win, CmdViewportCropToggle, gGlobalPrefs->viewportCrop.enabled);
    DisplayModel* dm = win->AsFixed();
    SetToolbarButtonCheckedState(win, CmdViewportCropV2Toggle, dm ? dm->viewportCropV2Enabled : false);
    SetToolbarButtonCheckedState(win, CmdMarginTrimToggle, dm ? dm->marginTrimEnabled : false);

    UpdateToolbarPageText(win, win->ctrl ? win->ctrl->PageCount() : -1);
    LayoutToolbarChildWindows(win);
    // re-apply everything that shifted rects after AddAllToolbarButtons' own
    // resync: the two EnforceToolbarTextButtonWidths passes, the re-applied
    // hidden/enabled states and the page-box width from UpdateToolbarPageText.
    // TB_AUTOSIZE first: comctl re-derives the enforced text widths lazily, so
    // without it TB_GETITEMRECT still reports the pre-shift layout
    TbAutosIZE(hwndToolbar);
    UpdateToolbarTooltipRects(hwndToolbar);

    // The Enforce pass above sets an explicit cx that comctl re-derives from
    // the label string on its next layout pass (measured: set=309 -> cx=194)
    // WITHOUT repainting the freed area, and the delete+re-add dance can
    // leave pixels from intermediate layouts on screen. Force one full
    // erase+repaint in the FINAL state so no stale label pixels survive
    // (user 2026-10-21: ghost label fragment floating right of the Autoscroll
    // button at narrow widths).
    InvalidateRect(hwndToolbar, nullptr, TRUE);
    UpdateWindow(hwndToolbar);
}

static WNDPROC DefWndProcToolbar = nullptr;

// After the toolbar laid out its buttons (possibly wrapping them into several
// rows on a narrow window), set the hosting rebar band's height to match that
// row count. Bands are created with RBBS_FIXEDSIZE | RBBS_VARIABLEHEIGHT and a
// single-row height; without this update the wrapped rows are clipped away and
// the buttons look simply hidden (user report: at half the screen width the
// toolbar buttons disappeared). Returns true when the height changed.
bool SetToolbarBandToRowHeight(HWND hwndToolbar) {
    HWND hwndRebar = GetParent(hwndToolbar);
    if (!hwndRebar) {
        return false;
    }
    // a toolbar not yet sized (client width 0, e.g. right after on-demand
    // creation) lays every button on its own row; adopting that stacked row
    // count as the band height would lock in a huge band. Skip until the
    // toolbar has a real width.
    RECT rcToolbarClient{};
    GetClientRect(hwndToolbar, &rcToolbarClient);
    if (rcToolbarClient.right <= 0) {
        // collapsed-child recovery (user: "so uma toolbar vazia"): the rebar
        // clamped the band child to 0 width (a stale band cx from a wider
        // window). Re-assert the band cx to the rebar's client width so the
        // child gets its room back; the next rewrap then measures real rows.
        // Steady-state passes NEVER write cx (Design B), so this cannot be
        // re-glued by a later height pass.
        REBARBANDINFOW rbiW{};
        rbiW.cbSize = sizeof(rbiW);
        rbiW.fMask = RBBIM_SIZE;
        rbiW.cx = (UINT)HwndClientRect(hwndRebar).dx;
        SendMessageW(hwndRebar, RB_SETBANDINFO, 0, (LPARAM)&rbiW);
        return false;
    }
    // measure the REAL button extent. Row heights are NOT uniform — icon rows
    // are shorter than BTNS_SHOWTEXT rows that also draw their label — so the
    // old rows*first-button-height formula under-counted mixed layouts
    // (e.g. 2*30=60 for a 30+38 content) and clipped the last row.
    RECT rcBtn{};
    int lastRowTop = -1;
    int maxBottom = 0;
    int nBtns = (int)SendMessageW(hwndToolbar, TB_BUTTONCOUNT, 0, 0);
    for (int i = 0; i < nBtns; i++) {
        RECT rcIt{};
        if (!SendMessageW(hwndToolbar, TB_GETITEMRECT, (WPARAM)i, (LPARAM)&rcIt) || rcIt.right <= rcIt.left) {
            continue;
        }
        if (rcBtn.bottom <= rcBtn.top) {
            rcBtn = rcIt; // first real button: reference rect for margins
        }
        if (rcIt.bottom > maxBottom) {
            maxBottom = rcIt.bottom;
        }
        if (rcIt.top > lastRowTop) {
            lastRowTop = rcIt.top;
        }
    }
    if (lastRowTop < 0 || rcBtn.bottom <= rcBtn.top) {
        return false;
    }
    int contentDy = maxBottom + rcBtn.top; // buttons + symmetric bottom margin

    REBARBANDINFOW rbi{};
    rbi.cbSize = sizeof(rbi);
    // Design B: height passes write ONLY RBBIM_CHILDSIZE — never RBBIM_SIZE.
    // Writing back the cx read from RB_GETBANDINFO closed a feedback loop
    // (the rebar's transient laid-out width got glued into the band and later
    // collapsed the child to 0 width = the user's empty toolbar).
    rbi.fMask = RBBIM_STYLE | RBBIM_CHILDSIZE;
    if (!SendMessageW(hwndRebar, RB_GETBANDINFO, 0, (LPARAM)&rbi)) {
        return false;
    }
    if (!(rbi.fStyle & RBBS_VARIABLEHEIGHT)) {
        return false; // band not allowed to change height
    }
    int bandH = contentDy;
    // no-op only when the band already asks for the right height AND the
    // toolbar window actually got it (the rebar insets the child by the band
    // edge, so cyChild == content can still leave the child short)
    RECT rcTb0{};
    GetWindowRect(hwndToolbar, &rcTb0);
    bool childFits = (rcTb0.bottom - rcTb0.top) >= contentDy;
    logf("[d6] contentDy=%d cyChild(old)=%d childDy=%d\n", contentDy, (int)rbi.cyChild,
         (int)(rcTb0.bottom - rcTb0.top));
    if ((int)rbi.cyChild == bandH && childFits) {
        return false;
    }
    // The rebar fits the child INSIDE the band (RBBS_CHILDEDGE insets it), so
    // setting cyChild = content is not enough: verify the toolbar window
    // really received >= contentDy and grow the band by any shortfall. Self-
    // correcting at any DPI/theme; converges in 1-2 passes.
    for (int attempt = 0; attempt < 3; attempt++) {
        rbi.cyChild = bandH;
        rbi.cyMinChild = bandH;
        rbi.cyMaxChild = bandH;
        SendMessageW(hwndRebar, RB_SETBANDINFO, 0, (LPARAM)&rbi);
        RECT rcTbWin{};
        GetWindowRect(hwndToolbar, &rcTbWin);
        int gotDy = rcTbWin.bottom - rcTbWin.top;
        logf("[d6] attempt=%d set bandH=%d gotDy=%d\n", attempt, bandH, gotDy);
        if (gotDy >= contentDy) {
            break;
        }
        bandH += contentDy - gotDy;
    }
    return true;
}
// timer id for the debounced toolbar re-wrap (WM_SIZE restarts the timer, the
// WM_TIMER handler does the actual rebuild once the drag has settled)
static const int kRewrapToolbarTimerId = 0x4242;

// Per-toolbar last built width for the width guard in ToolbarRewrapAfterSizing
// (forward-declared near RebuildToolbarButtonsForWidth; written from there).

// Reentrancy guard: set while RelayoutFrame is resizing the rebar, so the
// WM_SIZE handler doesn't call ScheduleUiUpdate(kUiRelayout) which would
// trigger another RelayoutFrame → infinite loop → flashing/freeze PC.
static bool gInRelayoutFrame = false;

void SetInRelayoutFrame(bool inRelayout) {
    gInRelayoutFrame = inRelayout;
}

bool IsInRelayoutFrame() {
    return gInRelayoutFrame;
}

static int FindRewrapStateIndex(HWND hwndToolbar) {
    for (int i = 0; i < 4; i++) {
        if (sToolbarRewrapStates[i].hwnd == hwndToolbar) {
            return i;
        }
    }
    // Find empty slot
    for (int i = 0; i < 4; i++) {
        if (sToolbarRewrapStates[i].hwnd == nullptr) {
            sToolbarRewrapStates[i].hwnd = hwndToolbar;
            return i;
        }
    }
    return 0; // fallback
}

// Delete+re-add the buttons for the CURRENT toolbar width and re-fit the
// rebar band. Called after a resize settles: from the debounced WM_TIMER and
// synchronously on WM_EXITSIZEMOVE (the Win32 drag-end signal). During a
// progressive drag the 200ms timer could interleave with the stale rebar
// height from RelayoutFrame, leaving buttons laid out off-viewport
// (user: "os botoes se localizavam fora da viewport ficando so uma toolbar
// vazia").
void ToolbarRewrapAfterSizing(MainWindow* win, HWND hwndToolbar, bool force) {
    if (!win || !hwndToolbar || win->isBeingClosed) {
        return;
    }
    RECT rcClient{};
    GetClientRect(hwndToolbar, &rcClient);
    int dx = rcClient.right - rcClient.left;
    // self-heal: a pack that ran at a STALE width mid-transition (the rebar
    // client lags during a resize storm) must be redone once the rebar
    // reaches its final width, even when the toolbar's own client didn't
    // change since
    HWND hwndRebar = GetParent(hwndToolbar);
    int rebarDx = hwndRebar ? HwndClientRect(hwndRebar).dx : dx;
    // force=true (WM_EXITSIZEMOVE = the user's click-release on the border)
    // bypasses the width guard: a drag can end in a degenerate state (client
    // collapsed / rows glued) that a width-gated rebuild would skip
    int stateIdx = FindRewrapStateIndex(hwndToolbar);
    // NB: availDx must be written to BOTH tables (see
    // RebuildToolbarButtonsForWidth) — this guard reads only this table's
    // copy.
    if (dx <= 0 || (dx == sToolbarRewrapStates[stateIdx].lastBuiltDx &&
                    rebarDx == sToolbarRewrapStates[stateIdx].lastPackedAvailDx && !force)) {
        return;
    }
    sToolbarRewrapStates[stateIdx].lastBuiltDx = dx;
    RebuildToolbarButtonsForWidth(win, hwndToolbar);
    if (SetToolbarBandToRowHeight(hwndToolbar)) {
        win->uiState.layout = {}; // force the deferred relayout (see WM_SIZE)
        if (!gInRelayoutFrame) {
            ScheduleUiUpdate(win, kUiRelayout);
        }
    }
}

static LRESULT CALLBACK WndProcToolbar(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (WM_CTLCOLORSTATIC == msg || WM_CTLCOLOREDIT == msg || WM_CTLCOLORBTN == msg) {
        HWND hwndCtrl = (HWND)lp;
        HDC hdc = (HDC)wp;
        MainWindow* win = FindMainWindowByHwnd(hwndCtrl);
        if (!win) {
            return CallWindowProc(DefWndProcToolbar, hwnd, msg, wp, lp);
        }
        {
            bool isBgCtrl = (win->hwndPageBg == hwndCtrl);
            bool isEditCtrl = (win->hwndPageEdit == hwndCtrl);
            bool isTimerCtrl =
                (win->autoScroll.hwndTimerCheck == hwndCtrl || win->autoScroll.hwndTimerLabel == hwndCtrl ||
                 win->autoScroll.hwndTimerEdit == hwndCtrl);
            SetTextColor(hdc, ThemeWindowTextColor());
            SetBkMode(hdc, TRANSPARENT);
            // the page box is a white field on the light theme's gray toolbar.
            // In high contrast the system palette decides what a field looks
            // like, and a white one would put white text on white (#2124)
            if ((isBgCtrl || isEditCtrl) && !ThemeColorizeControls() && !ThemeUsesHighContrastColors()) {
                SetBkColor(hdc, RGB(0xff, 0xff, 0xff));
                return (LRESULT)GetStockObject(WHITE_BRUSH);
            }
            return (LRESULT)win->brControlBgColor;
        }
    }

    // allow window dragging from empty toolbar areas
    if (WM_LBUTTONDOWN == msg || WM_LBUTTONDBLCLK == msg) {
        MainWindow* win = FindMainWindowByHwnd(hwnd);
        if (win && win->tabsInTitlebar) {
            Point pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int idx = TbHitTest(hwnd, pt);
            if (idx < 0) {
                // also check we're not over a child control (find box, page box)
                HWND childAtPoint = ChildWindowFromPoint(hwnd, ToPOINT(pt));
                if (!childAtPoint || childAtPoint == hwnd) {
                    HWND hwndFrame = GetAncestor(hwnd, GA_ROOT);
                    if (WM_LBUTTONDBLCLK == msg) {
                        WPARAM cmd = IsZoomed(hwndFrame) ? SC_RESTORE : SC_MAXIMIZE;
                        PostMessageW(hwndFrame, WM_SYSCOMMAND, cmd, 0);
                    } else {
                        ReleaseCapture();
                        SendMessageW(hwndFrame, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                    }
                    return 0;
                }
            }
        }
    }

    // deterministic ON indicator independent of NM_CUSTOMDRAW routing: let the
    // toolbar finish its own paint first, then overlay a bottom line on every
    // TBSTATE_CHECKED button via a plain GetDC draw (not clipped to the update
    // region, so it survives BeginPaint validation inside the toolbar proc)
    if (WM_PAINT == msg) {
        LRESULT res = CallWindowProc(DefWndProcToolbar, hwnd, msg, wp, lp);
        // Scan all toggle buttons (BTNS_CHECK) and draw underline for checked ones
        HDC hdc = GetDC(hwnd);
        if (hdc) {
            HBRUSH br = CreateSolidBrush(ThemeWindowTextColor());
            int count = (int)SendMessageW(hwnd, TB_BUTTONCOUNT, 0, 0);
            for (int i = 0; i < count; i++) {
                TBBUTTONINFOW bi{};
                bi.cbSize = sizeof(bi);
                bi.dwMask = TBIF_BYINDEX | TBIF_STATE;
                if (SendMessageW(hwnd, TB_GETBUTTONINFO, i, (LPARAM)&bi)) {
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

    // Right-click on Autoscroll button: show Autoroller mode dropdown
    if (WM_RBUTTONUP == msg || WM_CONTEXTMENU == msg) {
        MainWindow* win = FindMainWindowByHwnd(hwnd);
        if (win && hwnd == win->hwndToolbar) {
            Point pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            // For WM_CONTEXTMENU, pt is in screen coordinates; convert to client
            if (msg == WM_CONTEXTMENU) {
                pt = HwndScreenToClient(hwnd, pt);
            }
            int idx = TbHitTest(hwnd, pt);
            if (idx >= 0) {
                TBBUTTONINFOW bi{};
                bi.cbSize = sizeof(bi);
                bi.dwMask = TBIF_BYINDEX | TBIF_COMMAND;
                if (TbGetButtonInfo(hwnd, idx, &bi) >= 0 && bi.idCommand == CmdAutoScrollToggle) {
                    // Show Autoroller mode dropdown
                    HMENU hMenu = CreatePopupMenu();
                    if (hMenu) {
                        // Add radio items (wide strings for AppendMenuW)
                        // MF_RADIOCHECK = 0x00000200L
                        constexpr UINT MF_RADIOCHECK = 0x00000200;
                        TempWStr autoscrollW = ToWStrTemp(_TRN("Autoscroll"));
                        TempWStr autorollerW = ToWStrTemp(_TRN("Autoroller"));
                        AppendMenuW(hMenu, MF_STRING | (win->autoScroll.autorollerMode ? MF_CHECKED : MF_UNCHECKED) | MF_RADIOCHECK, kAutorollerMenuAutoscroll, autoscrollW.s);
                        AppendMenuW(hMenu, MF_STRING | (!win->autoScroll.autorollerMode ? MF_CHECKED : MF_UNCHECKED) | MF_RADIOCHECK, kAutorollerMenuAutoroller, autorollerW.s);
                        // TrackPopupMenuEx with TPM_RECURSE for nested menu support
                        POINT screenPt = {pt.x, pt.y};
                        ClientToScreen(hwnd, &screenPt);
                        TrackPopupMenuEx(hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RECURSE, screenPt.x, screenPt.y, hwnd, nullptr);
                        DestroyMenu(hMenu);
                    }
                    return 0;
                }
            }
        }
    }

    // On resize, first let the toolbar do its own (wrap-aware) layout, then
    // adapt: grow/shrink the rebar band to the number of button rows the
    // toolbar wrapped into (user request: on narrow windows the toolbar
    // doubles its height and the buttons that don't fit move to the second
    // row instead of being cut off), and reposition the floating page box to
    // the row its anchor button landed on.
    if (WM_SIZE == msg) {
        LRESULT sizeRes = CallWindowProc(DefWndProcToolbar, hwnd, msg, wp, lp);
        MainWindow* win = FindMainWindowByHwnd(hwnd);
        if (win && !win->isBeingClosed && hwnd == win->hwndToolbar) {
            int nPages = win->ctrl ? win->ctrl->PageCount() : -1;
            UpdateToolbarPageText(win, nPages);
            LayoutToolbarChildWindows(win);
            // comctl only moves buttons to the next row for widths it saw
            // when the buttons were added, so a real re-wrap needs the
            // delete+re-add rebuild. WM_SIZE fires continuously while the
            // user drags the frame edge, so debounce: restart a short
            // timer and rebuild once, when the drag settles.
            // Don't arm the timer while inside RelayoutFrame (gInRelayoutFrame):
            // SetWindowPos on the rebar triggers this WM_SIZE, and a timer
            // firing after RelayoutFrame ends would call ScheduleUiUpdate
            // → another RelayoutFrame → infinite loop → flashing/freeze PC.
            if (!gInRelayoutFrame) {
                SetTimer(hwnd, kRewrapToolbarTimerId, 200, nullptr);
            }
            if (SetToolbarBandToRowHeight(hwnd)) {
                // band height changed -> rebar height changed -> the canvas
                // and the other toolbars must move; deferred relayout is
                // idempotent and won't re-trigger this when stable.
                // Clear the cached layout snapshot: the scheduled relayout's
                // snapshot equals the cached one (no flags changed) and the
                // early-return would swallow the correction, leaving the
                // canvas at a stale reserved height (e.g. the stacked-height
                // flash after an on-demand secondary toolbar is created).
                win->uiState.layout = {};
                if (!gInRelayoutFrame) {
                    ScheduleUiUpdate(win, kUiRelayout);
                }
            }
        }
        return sizeRes;
    }

    if (kMsgToolbarRelocateChildren == msg) {
        MainWindow* win = FindMainWindowByHwnd(hwnd);
        if (win && !win->isBeingClosed && hwnd == win->hwndToolbar) {
            // deferred half of ToolbarUpdateStateForWindow: the button rects are
            // final by now. Reposition ONLY the anchor-based child windows — the
            // page box owns its own width (UpdateToolbarPageText) and must not be
            // re-sized from here.
            PositionToolbarChildWindows(win);
            // ... and the tooltip tools, which lag the same layout change
            UpdateToolbarTooltipRects(hwnd);
        }
        return 0;
    }

    if (WM_TIMER == msg && kRewrapToolbarTimerId == (int)wp) {
        KillTimer(hwnd, kRewrapToolbarTimerId);
        MainWindow* win = FindMainWindowByHwnd(hwnd);
        if (win && !win->isBeingClosed && hwnd == win->hwndToolbar) {
            // only rebuild when the width differs from the width the buttons
            // were last laid out for (WM_SIZE may have restarted the timer
            // many times) — see ToolbarRewrapAfterSizing
            ToolbarRewrapAfterSizing(win, hwnd);
        }
        return 0;
    }

    if (DefWndProcToolbar == nullptr || DefWndProcToolbar == (WNDPROC)WndProcToolbar) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return CallWindowProc(DefWndProcToolbar, hwnd, msg, wp, lp);
}

// the find UI is now a floating Chrome-style bar (see FindBar.cpp). When the
// toolbar moves/resizes we keep the bar centered over the search icon.
void UpdateToolbarFindText(MainWindow* win) {
    FindBarReposition(win);
}

void UpdateToolbarState(MainWindow* win) {
    if (!win->IsDocLoaded()) {
        return;
    }
    DisplayMode dm = win->ctrl->GetDisplayMode();
    float zoomVirtual = win->ctrl->GetZoomVirtual();
    {
        bool isChecked = dm == DisplayMode::Continuous && zoomVirtual == kZoomFitWidth;
        SetToolbarButtonCheckedState(win, CmdZoomFitWidthAndContinuous, isChecked);
    }
    {
        bool isChecked = dm == DisplayMode::SinglePage && zoomVirtual == kZoomFitPage;
        SetToolbarButtonCheckedState(win, CmdZoomFitPageAndSinglePage, isChecked);
        if (!isChecked) {
            win->CurrentTab()->prevZoomVirtual = kInvalidZoom;
        }
    }
}

// subclass the toolbar so we can handle WM_CTLCOLOR* for the page box and
// allow dragging the window from empty toolbar areas
static void SubclassToolbar(MainWindow* win) {
    WNDPROC prevProc = (WNDPROC)GetWindowLongPtr(win->hwndToolbar, GWLP_WNDPROC);
    if (prevProc && prevProc != (WNDPROC)WndProcToolbar && !DefWndProcToolbar) {
        DefWndProcToolbar = prevProc;
    }
    SetWindowLongPtr(win->hwndToolbar, GWLP_WNDPROC, (LONG_PTR)WndProcToolbar);
}

static WNDPROC DefWndProcPageBox = nullptr;
static LRESULT CALLBACK WndProcPageBox(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* win = FindMainWindowByHwnd(hwnd);
    if (!win || !win->IsDocLoaded()) {
        return DefWindowProc(hwnd, msg, wp, lp);
    }

    // NOLINTNEXTLINE(bugprone-branch-clone): both empty branches are handled elsewhere, for different reasons
    if (ExtendedEditWndProc(hwnd, msg, wp, lp)) {
        // select the whole page box on a non-selecting click
    } else if (WM_CHAR == msg) {
        switch (wp) {
            case VK_RETURN: {
                TempStr s = HwndGetTextTemp(win->hwndPageEdit);
                int newPageNo = win->ctrl->GetPageByLabel(s);
                if (win->ctrl->ValidPageNo(newPageNo)) {
                    win->ctrl->GoToPage(newPageNo, true);
                    HwndSetFocus(win->hwndFrame);
                    // the overlay toolbar was kept up by the focus; now that
                    // it's gone, let it hide again
                    UpdateOverlayToolbarForMouse(win);
                }
                return 1;
            }
            case VK_ESCAPE:
                HwndSetFocus(win->hwndFrame);
                UpdateOverlayToolbarForMouse(win);
                return 1;

            case VK_TAB:
                AdvanceFocus(win);
                return 1;
            default:
                break;
        }
    } else if (WM_ERASEBKGND == msg) {
        RECT r;
        Edit_GetRect(hwnd, &r);
        if (r.left == 0 && r.top == 0) { // virgin box
            r.left += 4;
            r.top += 3;
            r.bottom += 3;
            r.right -= 2;
            Edit_SetRectNoPaint(hwnd, &r);
        }
    } else if (WM_KEYDOWN == msg) {
        // TODO: see WndProcEditSearch for note on enabling accelerators here as well
    }

    return CallWindowProc(DefWndProcPageBox, hwnd, msg, wp, lp);
}

// the autoscroll timer edit behaves like the page box: Enter (main or numpad,
// both arrive as VK_RETURN) applies the value and leaves the field, Esc just
// leaves it, Tab moves on. Handled on WM_KEYDOWN because the edit has
// ES_NUMBER, which filters non-digit WM_CHAR messages.
static WNDPROC DefWndProcTimerBox = nullptr;
static LRESULT CALLBACK WndProcTimerBox(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* win = FindMainWindowByHwnd(hwnd);
    if (!win) {
        return DefWindowProc(hwnd, msg, wp, lp);
    }

    if (WM_KEYDOWN == msg) {
        switch (wp) {
            case VK_RETURN:
                // apply the minutes now - reuses the command that reads the
                // edit, then leave the field
                SendMessageW(win->hwndFrame, WM_COMMAND, CmdAutoScrollTimerEdit, 0);
                HwndSetFocus(win->hwndFrame);
                return 1;
            case VK_ESCAPE:
                HwndSetFocus(win->hwndFrame);
                return 1;
            case VK_TAB:
                AdvanceFocus(win);
                return 1;
            default:
                break;
        }
    }

    return CallWindowProc(DefWndProcTimerBox, hwnd, msg, wp, lp);
}

void UpdateToolbarPageText(MainWindow* win, int pageCount, bool updateOnly) {
    if (!win->hwndToolbar) {
        return;
    }
    Str text = _TRA("Page:");
    if (!updateOnly) {
        HwndSetText(win->hwndPageLabel, text);
    }
    int padX = DpiScale(win->hwndFrame, kTextPaddingRight);
    Size size = HwndMeasureText(win->hwndPageLabel, text);
    size.dx += padX;
    size.dx += DpiScale(win->hwndFrame, kButtonSpacingX);

    Rect pageWndRect = HwndWindowRect(win->hwndPageBg);

    // TB_GETRECT fails for hidden buttons, so anchor on a button that's still
    // visible. CmdPrint is hidden when PrinterAccess is revoked via
    // sumatrapdfrestrict.ini (issue #5563); fall back to CmdOpenFile in that case.
    // D5: home overlay = focused mode — every toolbar button except Home is
    // hidden then, so the anchor below is gone too. TB_GETRECT FAILS for a
    // hidden button (the debug build reports res==0 from Win.cpp TbGetRect),
    // so this must be checked BEFORE asking for the anchor rect. Without it
    // the page controls stayed visible, parked at the toolbar's top-left
    // corner; hide them for as long as the focused mode is on — the regular
    // refreshes re-show them once the anchor is back.
    if (win->showHomeOverlay) {
        ShowWindow(win->hwndPageLabel, SW_HIDE);
        ShowWindow(win->hwndPageBg, SW_HIDE);
        ShowWindow(win->hwndPageEdit, SW_HIDE);
        ShowWindow(win->hwndPageTotal, SW_HIDE);
        return;
    }
    // anchor on the built-in button right before the page box slot, walking
    // the table backwards for the last one that is actually available (TB_GETRECT
    // fails for hidden buttons, e.g. CmdPrint without PrinterAccess — issue
    // #5563). Was hard-coded to CmdPrint: inserting the Save button (s36-aw)
    // between Print and the slot made the box overlap the Save icon.
    int slotIdx = -1;
    for (int i = 0; i < kButtonsCount; i++) {
        if (gToolbarButtons[i].cmdId == PageInfoId) {
            slotIdx = i;
            break;
        }
    }
    int anchorCmd = CmdOpenFile; // always shown when a document is open
    for (int i = slotIdx - 1; i >= 0; i--) {
        int cmd = gToolbarButtons[i].cmdId;
        if (cmd == 0 || gToolbarButtons[i].bmpIndex == TbIcon::None) {
            continue; // separator or text placeholder
        }
        if (!IsCmdAvailable(win, cmd)) {
            continue;
        }
        anchorCmd = cmd;
        break;
    }
    Rect r = TbGetRectForCmd(win->hwndToolbar, anchorCmd);
    ShowWindow(win->hwndPageLabel, SW_SHOW);
    ShowWindow(win->hwndPageBg, SW_SHOW);
    ShowWindow(win->hwndPageEdit, SW_SHOW);
    ShowWindow(win->hwndPageTotal, SW_SHOW);
    int currX = r.x + r.dx + DpiScale(win->hwndFrame, 10);
    int currY = (r.y + r.dy - pageWndRect.dy) / 2;

    TempStr txt = nullptr;
    Size size2;
    Size minSize = HwndMeasureText(win->hwndPageTotal, "999 / 999");
    minSize.dx += padX;
    int labelDx = 0;
    if (-1 == pageCount || !pageCount) {
#if 0
        // for pageCount == -1: preserve hwndPageTotal's text and size
        txt = HwndGetTextTemp(win->hwndPageTotal);
        size2 = HwndClientRect(win->hwndPageTotal).Size();
        size2.dx -= padX;
        size2.dx -= DpiScale(win->hwndFrame, kButtonSpacingX);
#endif
        // hack: https://github.com/sumatrapdfreader/sumatrapdf/issues/4475
        txt = " ";
        minSize.dx = 0;
        size2.dx = 0;
    } else if (!win->ctrl || !win->ctrl->HasPageLabels()) {
        txt = fmt(" / %d", pageCount);
        size2 = HwndMeasureText(win->hwndPageTotal, txt);
        minSize.dx = size2.dx;
    } else {
        txt = fmt("%d / %d", win->ctrl->CurrentPageNo(), pageCount);
        // TempStr txt2 = fmt(" (%d / %d)", pageCount, pageCount);
        size2 = HwndMeasureText(win->hwndPageTotal, txt);
    }
    labelDx = size2.dx;
    size2.dx = std::max(size2.dx, minSize.dx);

    // Skip layout/repaint when an update-only refresh would not change anything
    // (page-label docs used to invalidate the whole toolbar on every call).
    TempStr prevTotal = HwndGetTextTemp(win->hwndPageTotal);
    bool textSame = prevTotal && txt && str::Eq(prevTotal, txt);
    if (updateOnly && textSame) {
        TBBUTTONINFOW bi0{};
        bi0.cbSize = sizeof(bi0);
        bi0.dwMask = TBIF_SIZE;
        TbGetButtonInfo(win->hwndToolbar, PageInfoId, &bi0);
        int wantCx = size2.dx + size.dx + pageWndRect.dx + 12;
        if (bi0.cx == wantCx) {
            return;
        }
    }

    HwndSetText(win->hwndPageTotal, txt);
    if (0 == size2.dx) {
        size2 = HwndMeasureText(win->hwndPageTotal, txt);
    }
    size2.dx += padX;
    size2.dx += DpiScale(win->hwndFrame, kButtonSpacingX);

    int padding = DpiGetSystemMetrics(win->hwndFrame, SM_CXEDGE);
    int x = currX - 1;
    int y = ((pageWndRect.dy - size.dy + 1) / 2) + currY;
    MoveWindow(win->hwndPageLabel, x, y, size.dx, size.dy, FALSE);
    if (IsUIRtl()) {
        currX += size2.dx;
        currX -= padX;
        currX -= DpiScale(win->hwndFrame, kButtonSpacingX);
    }
    x = currX + size.dx;
    y = currY;
    MoveWindow(win->hwndPageBg, x, y, pageWndRect.dx, pageWndRect.dy, FALSE);
    x = currX + size.dx + padding;
    y = ((pageWndRect.dy - size.dy + 1) / 2) + currY;
    int dx = pageWndRect.dx - (2 * padding);
    MoveWindow(win->hwndPageEdit, x, y, dx, size.dy, FALSE);
    // in right-to-left layout, the total comes "before" the current page number
    if (IsUIRtl()) {
        currX -= size2.dx;
        x = currX + size.dx;
        y = ((pageWndRect.dy - size.dy + 1) / 2) + currY;
        MoveWindow(win->hwndPageTotal, x, y, size2.dx, size.dy, FALSE);
    } else {
        x = currX + size.dx + pageWndRect.dx;
        int midX = (size2.dx - labelDx) / 2;
        y = ((pageWndRect.dy - size.dy + 1) / 2) + currY;
        MoveWindow(win->hwndPageTotal, x + midX, y, labelDx, size.dy, FALSE);
    }

    TBBUTTONINFOW bi{};
    bi.cbSize = sizeof(bi);
    bi.dwMask = TBIF_SIZE;
    TbGetButtonInfo(win->hwndToolbar, PageInfoId, &bi);
    size2.dx += size.dx + pageWndRect.dx + 12;
    if (bi.cx != size2.dx || !updateOnly) {
        TbSetButtonDx(win->hwndToolbar, PageInfoId, size2.dx);
    }
    // (the timer trio no longer has a slot button to size — it lives inside the
    // widened Autoscroll button; see EnforceToolbarTextButtonWidths)
    // the slot width change shifted the buttons after it — re-sync tooltip rects
    UpdateToolbarTooltipRects(win->hwndToolbar);
    HwndInvalidate(win->hwndToolbar, true);
}

// ETA label as a bottom-right overlay anchored to the canvas (not the toolbar),
// so it never covers toolbar buttons. Modeled on ContrastOverlay: a layered,
// transparent child of the canvas parent that ignores mouse input.
static constexpr wchar_t kEtaOverlayClass[] = L"TumatraPDFEtaOverlay";
// Color-key used to make the overlay background transparent (magenta).
// D10 audit decision: the key itself never shows (fully keyed out) and the
// visible pill is black bg + white text ON PURPOSE — this overlay floats over
// PAGE CONTENT, not app chrome, so theme colors would blend into the page
// (white pill on a white page). Content-anchored overlays stay high-contrast
// by design, like the timer-done marker.
static constexpr COLORREF kEtaOverlayKeyColor = RGB(255, 0, 255);

static LRESULT CALLBACK WndProcEtaOverlay(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            // Fill the whole rect with the color-key (magenta) so any previous
            // frame's text is erased; it's made transparent via LWA_COLORKEY.
            HBRUSH hBrush = CreateSolidBrush(kEtaOverlayKeyColor);
            FillRect(hdc, &rc, hBrush);
            DeleteObject(hBrush);
            // Draw the text on a black rounded background so it's readable over
            // any page content.
            // ETA overlay: black bg + white text (colorkey = magenta literal below — do NOT tokenize)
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

// Creates the ETA label for autoscroll as a bottom-right canvas overlay.
// Also reused by the flashcard chapter label (H7: ETA overlay window reuse).
void CreateEtaLabel(MainWindow* win) {
    if (win->autoScroll.hwndEtaLabel != nullptr) {
        return; // already created
    }
    if (!win->hwndCanvas) {
        return;
    }
    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = WndProcEtaOverlay;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kEtaOverlayClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        classRegistered = true;
    }
    RECT rcCanvas;
    GetWindowRect(win->hwndCanvas, &rcCanvas);
    MapWindowPoints(HWND_DESKTOP, GetParent(win->hwndCanvas), (LPPOINT)&rcCanvas, 2);
    int dx = DpiScale(win->hwndFrame, 200); // width for "xMLT | ETA Nmin"
    int dy = DpiScale(win->hwndFrame, 22);
    // Hidden until autoscroll activates (UpdateEtaOverlayText shows it) —
    // creating visible painted an empty black pill on every document open.
    HWND h =
        CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT, kEtaOverlayClass, L"", WS_CHILD, rcCanvas.left, rcCanvas.top,
                        dx, dy, GetParent(win->hwndCanvas), (HMENU) nullptr, GetModuleHandleW(nullptr), nullptr);
    win->autoScroll.hwndEtaLabel = h;
    // WS_EX_LAYERED child windows don't draw their content until given an
    // alpha via SetLayeredWindowAttributes (same as ContrastOverlay). Use a
    // color-key so the background is transparent while text stays visible and
    // erased between frames (no overlapping glyphs).
    SetLayeredWindowAttributes(h, kEtaOverlayKeyColor, 0, LWA_COLORKEY);
    PositionEtaOverlay(win);
}

// Positions the ETA overlay at the bottom-right corner of the canvas.
void PositionEtaOverlay(MainWindow* win) {
    HWND hwndLabel = win->autoScroll.hwndEtaLabel;
    if (!hwndLabel || !win->hwndCanvas) {
        return;
    }
    RECT rcCanvas;
    GetWindowRect(win->hwndCanvas, &rcCanvas);
    MapWindowPoints(HWND_DESKTOP, GetParent(win->hwndCanvas), (LPPOINT)&rcCanvas, 2);
    int dx = DpiScale(win->hwndFrame, 240); // width for "xMLT | ETA ~1h 05min"
    int dy = DpiScale(win->hwndFrame, 22);
    int margin = DpiScale(win->hwndFrame, 8);
    int x = (rcCanvas.right - rcCanvas.left) - dx - margin;
    int y = (rcCanvas.bottom - rcCanvas.top) - dy - margin;
    SetWindowPos(hwndLabel, HWND_TOP, rcCanvas.left + x, rcCanvas.top + y, dx, dy, SWP_NOACTIVATE);
}

// Refreshes the combined "speed | ETA" text of the bottom-right overlay.
// `minutes` is DISPLAY-ONLY; the calibrated value lives in etaMinutes and is
// written only by RecalcAutoScrollEta (toggle on, speed change, page change).
// Storing a countdown value back into etaMinutes created a feedback loop:
// after 1 elapsed minute the displayed value itself became the new baseline
// and the ETA free-fell ~1/min per timer tick until zero.
void UpdateEtaOverlayText(MainWindow* win, int minutes) {
    HWND hwndLabel = win->autoScroll.hwndEtaLabel;
    if (!hwndLabel) {
        return;
    }
    if (!win->autoScroll.active) {
        ShowWindow(hwndLabel, SW_HIDE);
        return;
    }
    float mlt = win->autoScroll.speedMultiplier;
    if (minutes < 0) {
        minutes = win->autoScroll.etaMinutes;
    }
    TempStr eta;
    if (minutes >= 60) {
        int hours = minutes / 60;
        int rem = minutes % 60;
        eta = fmt("%dh %02dmin", hours, rem);
    } else {
        eta = fmt("%dmin", minutes);
    }
    HwndSetText(hwndLabel, fmt("x%.2f  |  ETA %s", mlt, eta));
    ShowWindow(hwndLabel, SW_SHOW);
    HwndInvalidateRect(hwndLabel, HwndClientRect(hwndLabel), false);
}

// Positions the ETA label anchored after the last visible toolbar button
// (instead of the right edge of the toolbar) and hides it when there is no
// room left, so it can't overlap buttons or get clipped on narrow windows.
void UpdateToolbarEtaText(MainWindow* win, int minutes) {
    if (win->autoScroll.hwndEtaLabel == nullptr) {
        return;
    }
    // Do NOT write etaMinutes here — it's the calibrated value from
    // RecalcAutoScrollEta (toggle/speed/page-change). A countdown display
    // value written back here self-feeds the next countdown baseline.
    if (!gGlobalPrefs->autoScrollShowEta) {
        if (IsWindowVisible(win->autoScroll.hwndEtaLabel)) {
            ShowWindow(win->autoScroll.hwndEtaLabel, SW_HIDE);
        }
        return;
    }
    if (!win->autoScroll.active || minutes < 0) {
        ShowWindow(win->autoScroll.hwndEtaLabel, SW_HIDE);
        return;
    }
    UpdateEtaOverlayText(win, minutes);
}

void UpdateToolbarSpeedLabel(MainWindow* win) {
    // Speed is shown only in the bottom-right overlay (with ETA); the toolbar
    // speed label was removed to avoid duplication.
    if (win->autoScroll.active && win->autoScroll.hwndEtaLabel) {
        UpdateEtaOverlayText(win, -1);
    }
}

// Creates the timer controls for autoscroll: [checkbox] [static "Timer:"] [numeric edit].
// They live INSIDE the widened Autoscroll button — initial coordinates come
// from its rect, then PositionToolbarChildWindows lays them out properly.
static void CreateTimerControls(MainWindow* win) {
    if (win->autoScroll.hwndTimerCheck != nullptr) {
        return; // already created
    }
    Rect r = TbGetRectForCmd(win->hwndToolbar, CmdAutoScrollToggle);
    HFONT font = (HFONT)SendMessageW(win->hwndToolbar, WM_GETFONT, 0, 0);
    if (!font) {
        font = GetDefaultGuiFontOfSize(GetAppFontSize(win->hwndFrame));
    }
    auto* h = GetModuleHandle(nullptr);

    // DPI-scaled constants from design tokens
    const int ctrlGapX = DpiScale(win->hwndFrame, gToolbarTokens.ctrlGapX);
    const int ctrlH = DpiScale(win->hwndFrame, gToolbarTokens.ctrlH);

    // Checkbox: left-aligned, vertically centered in slot
    win->autoScroll.hwndTimerCheck = CreateWindowExW(
        0, L"Button", L"", BS_CHECKBOX | WS_CHILD | WS_VISIBLE, r.x + ctrlGapX, r.y + (r.dy - ctrlH) / 2, ctrlH, ctrlH,
        win->hwndToolbar, (HMENU)(INT_PTR)CmdAutoScrollTimerToggle, h, nullptr);

    // Static "Timer:" label: right of checkbox with gap
    win->autoScroll.hwndTimerLabel =
        CreateWindowExW(0, WC_STATICW, L"Timer:", SS_CENTER | WS_CHILD | WS_VISIBLE, r.x + ctrlGapX + ctrlH + ctrlGapX,
                        r.y, DpiScale(win->hwndFrame, 40), r.dy, win->hwndToolbar, nullptr, h, nullptr);

    // Numeric edit (minutes): right of label, fill remaining width
    int editX = r.x + ctrlGapX + ctrlH + 2 * ctrlGapX + DpiScale(win->hwndFrame, 40);
    int editW = std::max(r.dx - (editX - r.x) - ctrlGapX, 20); // guard: at least 20px wide
    win->autoScroll.hwndTimerEdit = CreateWindowExW(
        0, WC_EDITW, L"30", ES_NUMBER | ES_AUTOHSCROLL | ES_CENTER | WS_CHILD | WS_VISIBLE, editX,
        r.y + (r.dy - ctrlH) / 2, editW, ctrlH, win->hwndToolbar, (HMENU)(INT_PTR)CmdAutoScrollTimerEdit, h, nullptr);

    SetWindowFont(win->autoScroll.hwndTimerCheck, font, FALSE);
    SetWindowFont(win->autoScroll.hwndTimerLabel, font, FALSE);
    SetWindowFont(win->autoScroll.hwndTimerEdit, font, FALSE);

    // Enter/Esc/Tab handling for the minutes edit (see WndProcTimerBox)
    if (!DefWndProcTimerBox) {
        DefWndProcTimerBox = (WNDPROC)GetWindowLongPtr(win->autoScroll.hwndTimerEdit, GWLP_WNDPROC);
    }
    SetWindowLongPtr(win->autoScroll.hwndTimerEdit, GWLP_WNDPROC, (LONG_PTR)WndProcTimerBox);

    // Initialize from state
    CheckDlgButton(win->hwndToolbar, CmdAutoScrollTimerToggle,
                   win->autoScroll.timerEnabled ? BST_CHECKED : BST_UNCHECKED);
    WCHAR buf[16];
    StringCchPrintfW(buf, 16, L"%u", win->autoScroll.timerMinutesSetting);
    SetWindowTextW(win->autoScroll.hwndTimerEdit, buf);

    // (no slot to size anymore — the Autoscroll button itself carries the
    // trio's width; see EnforceToolbarTextButtonWidths)

    PositionToolbarChildWindows(win);
}

static void CreatePageBox(MainWindow* win, HFONT font, int iconDy) {
    bool isRtl = IsUIRtl();

    auto* hwndFrame = win->hwndFrame;
    auto* hwndToolbar = win->hwndToolbar;
    // Measure a full page number plus edit-control padding; plain measure is
    // too tight for the right-aligned ES_NUMBER box (esp. under high DPI).
    int boxWidth = HwndMeasureText(hwndFrame, "999999", font).dx;
    boxWidth += 2 * DpiGetSystemMetrics(hwndFrame, SM_CXEDGE);
    boxWidth += DpiScale(hwndFrame, 12);
    DWORD style = WS_VISIBLE | WS_CHILD;
    auto* h = GetModuleHandle(nullptr);
    int dx = boxWidth;
    int dy = iconDy + 2;
    DWORD exStyle = 0;
    if (isRtl) exStyle |= WS_EX_LAYOUTRTL;

    HWND pageBg =
        CreateWindowExW(exStyle, WC_STATICW, L"", style, 0, 1, dx, dy, hwndToolbar, (HMENU) nullptr, h, nullptr);
    // capture the original static wndproc so WndProcEditBg can chain to it (it
    // does the actual WM_PAINT BeginPaint/EndPaint that validates the window).
    // This used to be captured in CreateFindBox; that box is gone, so do it here.
    if (!DefWndProcEditBg) {
        DefWndProcEditBg = (WNDPROC)GetWindowLongPtr(pageBg, GWLP_WNDPROC);
    }
    SetWindowLongPtr(pageBg, GWLP_WNDPROC, (LONG_PTR)WndProcEditBg);
    HWND label = CreateWindowExW(0, WC_STATICW, L"", style, 0, 1, 0, 0, hwndToolbar, (HMENU) nullptr, h, nullptr);
    HWND total = CreateWindowExW(0, WC_STATICW, L"", style, 0, 1, 0, 0, hwndToolbar, (HMENU) nullptr, h, nullptr);

    style = WS_VISIBLE | WS_CHILD | ES_AUTOHSCROLL | ES_NUMBER | ES_CENTER;
    dx = boxWidth - DpiScale(hwndFrame, 4); // 4 pixels padding on the right side of the text box
    dy = iconDy;
    exStyle = 0;
    if (isRtl) exStyle |= WS_EX_LAYOUTRTL;
    HWND page = CreateWindowExW(exStyle, WC_EDIT, L"0", style, 0, 1, dx, dy, hwndToolbar, (HMENU) nullptr, h, nullptr);

    SetWindowFont(label, font, FALSE);
    SetWindowFont(page, font, FALSE);
    SetWindowFont(total, font, FALSE);

    if (!DefWndProcPageBox) {
        DefWndProcPageBox = (WNDPROC)GetWindowLongPtr(page, GWLP_WNDPROC);
    }
    SetWindowLongPtr(page, GWLP_WNDPROC, (LONG_PTR)WndProcPageBox);

    win->hwndPageLabel = label;
    win->hwndPageEdit = page;
    win->hwndPageBg = pageBg;
    win->hwndPageTotal = total;

    // Create ETA label for autoscroll
    CreateEtaLabel(win);
    // Create timer controls for autoscroll
    CreateTimerControls(win);
}

__unused static void LogBitmapInfo(HBITMAP hbmp) {
    BITMAP bmpInfo;
    GetObject(hbmp, sizeof(BITMAP), &bmpInfo);
    logf("dx: %d, dy: %d, stride: %d, bitsPerPixel: %d\n", (int)bmpInfo.bmWidth, (int)bmpInfo.bmHeight,
         (int)bmpInfo.bmWidthBytes, (int)bmpInfo.bmBitsPixel);
    u8* bits = (u8*)bmpInfo.bmBits;
    u8* d;
    for (int y = 0; y < 5; y++) {
        d = bits + ((size_t)bmpInfo.bmWidthBytes * y);
        logf("y: %d, d: 0x%p\n", y, d);
    }
}

static TempStr ShortcutToolbarToolTipTemp(Shortcut* shortcut) {
    if (!str::IsEmptyOrWhiteSpace(shortcut->name)) {
        return shortcut->name;
    }
    CustomCommand* cmd = FindCustomCommand(shortcut->cmdId);
    if (cmd && cmd->name) {
        return cmd->name;
    }
    int origId = cmd ? cmd->origId : shortcut->cmdId;
    if (origId > 0 && origId < CmdLast) {
        Str desc = SeqStrByIndex(gCommandDescriptions, origId);
        if (desc) {
            return desc;
        }
    }
    return shortcut->cmd;
}

static TempStr CustomCommandToolbarToolTipTemp(CustomCommand* cmd, Str fallback) {
    if (cmd && !str::IsEmptyOrWhiteSpace(cmd->name)) {
        return cmd->name;
    }
    if (!str::IsEmptyOrWhiteSpace(fallback)) {
        return fallback;
    }
    return "External Viewer";
}

static void PopulateCustomToolbarButtons() {
    gCustomButtonsCount = 0;
    for (Shortcut* shortcut : *gGlobalPrefs->shortcuts) {
        if (gCustomButtonsCount >= kMaxCustomButtons) {
            break;
        }
        if (!str::IsEmptyOrWhiteSpace(shortcut->toolbarSvgIcon)) {
            ToolbarButtonInfo tbi;
            tbi.bmpIndex = TbIcon::None;
            tbi.cmdId = shortcut->cmdId;
            tbi.svgIcon = shortcut->toolbarSvgIcon;
            tbi.toolTip = ShortcutToolbarToolTipTemp(shortcut);
            gCustomButtons[gCustomButtonsCount++] = tbi;
            continue;
        }
        if (!str::IsEmptyOrWhiteSpace(shortcut->toolbarText)) {
            ToolbarButtonInfo tbi;
            tbi.bmpIndex = TbIcon::Text;
            tbi.cmdId = shortcut->cmdId;
            tbi.toolTip = shortcut->toolbarText;
            gCustomButtons[gCustomButtonsCount++] = tbi;
        }
    }

    // add toolbar buttons from custom commands with toolbar settings (e.g. ExternalViewers).
    // gFirstCustomCommand is a prepend-only list, so walking it directly yields
    // the commands in reverse creation order and the buttons would show up in
    // the reverse of the order the user listed them in (#5869)
    Vec<CustomCommand*> customCmds;
    for (auto* cc = gFirstCustomCommand; cc; cc = cc->next) {
        customCmds.Append(cc);
    }
    VecReverse(customCmds);
    for (CustomCommand* cc : customCmds) {
        if (gCustomButtonsCount >= kMaxCustomButtons) {
            break;
        }
        Str svgIcon = GetCommandStringArg(cc, kCmdArgToolbarSvgIcon, nullptr);
        Str tbText = GetCommandStringArg(cc, kCmdArgToolbarText, nullptr);
        if (!str::IsEmptyOrWhiteSpace(svgIcon)) {
            ToolbarButtonInfo tbi;
            tbi.bmpIndex = TbIcon::None;
            tbi.cmdId = cc->id;
            tbi.svgIcon = svgIcon;
            tbi.toolTip = CustomCommandToolbarToolTipTemp(cc, tbText);
            gCustomButtons[gCustomButtonsCount++] = tbi;
            continue;
        }
        if (str::IsEmptyOrWhiteSpace(tbText)) {
            continue;
        }
        ToolbarButtonInfo tbi;
        tbi.bmpIndex = TbIcon::Text;
        tbi.cmdId = cc->id;
        tbi.toolTip = tbText;
        gCustomButtons[gCustomButtonsCount++] = tbi;
    }
}

// Returns nullptr if mupdf can't render svgData; the caller then leaves that
// icon's part of the bitmap empty.
//
// A custom ToolbarSvgIcon comes from the settings file, so it can be malformed:
// a typo, or the file caught half-written by the settings watcher while the user
// is editing it. mupdf signals that by throwing, and an uncaught mupdf exception
// aborts the whole process, so everything here has to be inside fz_try.
static fz_pixmap* RenderSvgIconPixmap(fz_context* ctx, Str svgData, int dx, int dy, COLORREF fgCol, COLORREF bgCol) {
    TempStr strokeCol = SerializeColorTemp(fgCol);
    TempStr fillCol = SerializeColorTemp(bgCol);
    TempStr fillColRepl = str::JoinTemp(StrL("fill=\""), fillCol, StrL("\""));
    TempStr svg = str::ReplaceTemp(svgData, StrL("currentColor"), strokeCol);
    svg = str::ReplaceTemp(svg, StrL(R"(fill="none")"), fillColRepl);

    fz_buffer* buf = nullptr;
    fz_image* image = nullptr;
    fz_pixmap* pixmap = nullptr;
    fz_var(buf);
    fz_var(image);
    fz_var(pixmap);
    fz_try(ctx) {
        buf = fz_new_buffer_from_copied_data(ctx, (u8*)svg.s, svg.len);
        image = fz_new_image_from_svg(ctx, buf, nullptr, nullptr);
        image->w = dx;
        image->h = dy;
        pixmap = fz_get_pixmap_from_image(ctx, image, nullptr, nullptr, nullptr, nullptr);
    }
    fz_always(ctx) {
        fz_drop_image(ctx, image);
        fz_drop_buffer(ctx, buf);
    }
    fz_catch(ctx) {
        fz_report_error(ctx);
        logf("RenderSvgIconPixmap: rendering svg icon failed with: '%s'\n", Str(fz_caught_message(ctx)));
        return nullptr;
    }
    return pixmap;
}

static void BlitPixmap(u8* dstSamples, ptrdiff_t dstStride, fz_pixmap* src, int dstX, int dstY, COLORREF bgCol) {
    int dx = src->w;
    int dy = src->h;
    int srcN = src->n;
    int dstN = 4;
    auto srcStride = src->stride;
    u8 r, g, b;
    UnpackColor(bgCol, r, g, b);
    for (size_t y = 0; y < (size_t)dy; y++) {
        u8* s = src->samples + (srcStride * y);
        size_t atY = y + (size_t)dstY;
        u8* d = dstSamples + (dstStride * atY) + ((size_t)dstX * dstN);
        for (int x = 0; x < dx; x++) {
            bool isTransparent = (s[0] == r) && (s[1] == g) && (s[2] == b);
            // note: we're swapping red and green channel because src is rgb
            // and we want bgr for Toolbar's IMAGELIST
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
            if (isTransparent) {
                d[3] = 0;
            } else {
                d[3] = 0xff;
            }
            d += dstN;
            s += srcN;
        }
    }
}

// leaves an icon-sized hole in the bitmap: background color, fully transparent.
// Used for an icon we couldn't render, so the button shows up empty instead of
// as a black square (the zero-filled DIB).
static void ClearIconSlot(u8* dstSamples, ptrdiff_t dstStride, int dx, int dy, int dstX, COLORREF bgCol) {
    u8 r, g, b;
    UnpackColor(bgCol, r, g, b);
    for (size_t y = 0; y < (size_t)dy; y++) {
        u8* d = dstSamples + (dstStride * y) + ((size_t)dstX * 4);
        for (int x = 0; x < dx; x++) {
            d[0] = b;
            d[1] = g;
            d[2] = r;
            d[3] = 0;
            d += 4;
        }
    }
}

// body of BuildIconsBitmap; the icon color is a parameter so variants (e.g. a
// disabled-color strip) can render the same SVGs without duplicating the logic
static HBITMAP BuildIconsBitmap(int dx, int dy, Str* customSvgs, int customCount) {
    COLORREF fgCol = ThemeWindowTextColor();
    fz_context* ctx = fz_new_context_windows();
    int nBuiltIn = (int)TbIcon::kMax;
    int nIcons = nBuiltIn + customCount;
    int destDx = dx * nIcons;
    ptrdiff_t dstStride;

    u8* hbmpData = nullptr;
    HBITMAP hbmp;
    {
        int w = destDx;
        int h = dy;
        int n = 4;
        dstStride = (ptrdiff_t)destDx * n;
        int imgSize = (int)dstStride * h;
        int bitsCount = n * 8;

        int bmiSize = (int)(sizeof(BITMAPINFO) + (255 * sizeof(RGBQUAD)));
        auto* bmi = (BITMAPINFO*)AllocArrayTemp<u8>(bmiSize);
        BITMAPINFOHEADER* bmih = &bmi->bmiHeader;
        bmih->biSize = sizeof(*bmih);
        bmih->biWidth = w;
        bmih->biHeight = -h;
        bmih->biPlanes = 1;
        bmih->biCompression = BI_RGB;
        bmih->biBitCount = bitsCount;
        bmih->biSizeImage = imgSize;
        bmih->biClrUsed = 0;
        uint usage = DIB_RGB_COLORS;
        // no file mapping: nothing shares the section and the bitmap is
        // deleted right after ImageList_Add, so let CreateDIBSection
        // allocate (a mapping handle here was leaked)
        hbmp = CreateDIBSection(nullptr, bmi, usage, (void**)&hbmpData, nullptr, 0);
    }

    COLORREF bgCol = ThemeControlBackgroundColor();
    for (int i = 0; i < nBuiltIn; i++) {
        Str svgData = GetSvgIcon((TbIcon)i);
        fz_pixmap* pixmap = RenderSvgIconPixmap(ctx, svgData, dx, dy, fgCol, bgCol);
        if (!pixmap) {
            ClearIconSlot(hbmpData, dstStride, dx, dy, dx * i, bgCol);
            continue;
        }
        BlitPixmap(hbmpData, dstStride, pixmap, dx * i, 0, bgCol);
        fz_drop_pixmap(ctx, pixmap);
    }
    for (int i = 0; i < customCount; i++) {
        fz_pixmap* pixmap = RenderSvgIconPixmap(ctx, customSvgs[i], dx, dy, fgCol, bgCol);
        if (!pixmap) {
            ClearIconSlot(hbmpData, dstStride, dx, dy, dx * (nBuiltIn + i), bgCol);
            continue;
        }
        BlitPixmap(hbmpData, dstStride, pixmap, dx * (nBuiltIn + i), 0, bgCol);
        fz_drop_pixmap(ctx, pixmap);
    }

    fz_drop_context_windows(ctx);
    return hbmp;
}

static int SetToolbarIconsImageList(MainWindow* win) {
    HWND hwndToolbar = win->hwndToolbar;
    HWND hwndParent = GetParent(hwndToolbar);

    // we call it ToolbarSize for users, but it's really size of the icon
    // toolbar size is iconSize + padding (seems to be 6)
    // the setting is a size at 100% scaling, so it's scaled to the window's dpi
    int iconSize = DpiScale(hwndParent, gGlobalPrefs->toolbarSize);
    // icon sizes must be multiple of 4 or else they are sheared
    // TODO: I must be doing something wrong, any size should be ok
    // it might be about size of buttons / bitmaps
    iconSize = RoundUp(iconSize, 4);
    int dx = iconSize;
    // this doesn't seem to be required and doesn't help with weird sizes like 22
    // but the docs say to do it
    TbSetBitmapSize(hwndToolbar, Size(dx, dx));

    Str customSvgs[kMaxCustomButtons];
    int customCount = 0;
    int nBuiltIn = (int)TbIcon::kMax;
    for (int i = 0; i < gCustomButtonsCount; i++) {
        Str svg = gCustomButtons[i].svgIcon;
        if (str::IsEmptyOrWhiteSpace(svg)) {
            continue;
        }
        gCustomButtons[i].bmpIndex = (TbIcon)(nBuiltIn + customCount);
        customSvgs[customCount++] = svg;
    }

    // assume square icons
    HIMAGELIST himl = ImageList_Create(dx, dx, ILC_COLOR32, nBuiltIn + customCount, 0);
    HBITMAP hbmp = BuildIconsBitmap(dx, dx, customSvgs, customCount);
    ImageList_Add(himl, hbmp, nullptr);
    DeleteObject(hbmp);
    // Replace (and free) the previous list so theme / size changes do not leak
    HIMAGELIST oldHiml = TbSetImageList(hwndToolbar, himl);
    if (oldHiml) {
        ImageList_Destroy(oldHiml);
    }
    return iconSize;
}

void UpdateToolbarAfterThemeChange(MainWindow* win) {
    SetToolbarIconsImageList(win);
    HwndScheduleRepaint(win->hwndToolbar);
}

// build an image list with all the standard toolbar icons; the FindBar uses
// this for its own small toolbar (chevrons, match-case, close). Caller owns
// the returned HIMAGELIST.
HIMAGELIST BuildStdToolbarImageList(int dx) {
    HIMAGELIST himl = ImageList_Create(dx, dx, ILC_COLOR32, (int)TbIcon::kMax, 0);
    HBITMAP hbmp = BuildIconsBitmap(dx, dx, nullptr, 0);
    ImageList_Add(himl, hbmp, nullptr);
    DeleteObject(hbmp);
    return himl;
}

// screen-coordinates rect of a toolbar button, used to position the FindBar.
// returns an empty rect when the toolbar isn't visible (e.g. fullscreen /
// presentation) so the caller can fall back to a different anchor.
Rect GetToolbarButtonScreenRect(MainWindow* win, int cmdId) {
    if (!win->hwndToolbar || !HwndIsVisible(win->hwndToolbar)) {
        return {};
    }
    Rect r = TbGetRectForCmd(win->hwndToolbar, cmdId);
    return HwndMapRectToWindow(r, win->hwndToolbar, HWND_DESKTOP);
}

// Dump of the toolbar's buttons for -dbg-control tests (tests/issue-5869.ts).
// One line per button: its command id, its rect and the string the toolbar
// shows as its tooltip. Also reports how many tools the toolbar's tooltip
// control ended up with: the toolbar registers one tool per button keyed by
// command id, so duplicate command ids silently collapse into one tooltip.
TempStr ToolbarButtonsResultTemp(int* exitCodeOut) {
    str::Builder out;
    MainWindow* win = len(gWindows) == 0 ? nullptr : gWindows[0];
    if (!win || !win->hwndToolbar) {
        *exitCodeOut = 1;
        out.Append("ERROR no-toolbar\n");
        return ToStrTemp(out);
    }
    HWND hwnd = win->hwndToolbar;
    int n = (int)SendMessageW(hwnd, TB_BUTTONCOUNT, 0, 0);
    HWND hwndTt = (HWND)SendMessageW(hwnd, TB_GETTOOLTIPS, 0, 0);
    int nTools = hwndTt ? (int)SendMessageW(hwndTt, TTM_GETTOOLCOUNT, 0, 0) : -1;
    out.Append(fmt("buttons=%d tooltipTools=%d\n", n, nTools));
    // D6 diagnostics: band height vs the toolbar/rebar windows (clip probe)
    {
        HWND hwndRebar = GetParent(hwnd);
        int bandCy = 0;
        int nBands = 0;
        int rebarWinDy = 0;
        int rebarClientDy = 0;
        if (hwndRebar) {
            REBARBANDINFOW rbi{};
            rbi.cbSize = sizeof(rbi);
            rbi.fMask = RBBIM_CHILDSIZE;
            if (SendMessageW(hwndRebar, RB_GETBANDINFO, 0, (LPARAM)&rbi)) {
                bandCy = (int)rbi.cyChild;
            }
            nBands = (int)SendMessageW(hwndRebar, RB_GETBANDCOUNT, 0, 0);
            Rect rr = HwndWindowRect(hwndRebar);
            rebarWinDy = rr.dy;
            Rect rcClient = HwndClientRect(hwndRebar);
            rebarClientDy = rcClient.dy;
        }
        Rect rw = HwndWindowRect(hwnd);
        Rect rcTbClient = HwndClientRect(hwnd);
        int stateIdx = FindToolbarStateIndex(hwnd);
        out.Append(
            fmt("d6 band=%d nBands=%d toolbarDy=%d toolbarClientDx=%d rebarWinDy=%d rebarClientDy=%d packAvail=%d "
                "packRebar=%d packRows=%d marks=%d,%d,%d,%d\n",
                bandCy, nBands, rw.dy, rcTbClient.dx, rebarWinDy, rebarClientDy,
                sToolbarPackStates[stateIdx].lastPackedAvailDx, sDbgPackRebarDx, sDbgPackRows, sDbgPackMarkIdx[0],
                sDbgPackMarkIdx[1], sDbgPackMarkIdx[2], sDbgPackMarkIdx[3]));
        // D12/j diagnostics: the Autoscroll button hosts the timer trio and
        // gets an explicit width from EnforceToolbarTextButtonWidths — dump
        // its live style+width so the E2E can verify the widening stuck
        {
            TBBUTTONINFOW biAs{};
            biAs.cbSize = sizeof(biAs);
            biAs.dwMask = TBIF_COMMAND | TBIF_STYLE | TBIF_SIZE;
            if (TbGetButtonInfo(hwnd, CmdAutoScrollToggle, &biAs) >= 0) {
                out.Append(fmt("d6b autoscroll style=0x%02X cx=%d needed=%d set=%d\n", (int)biAs.fsStyle, (int)biAs.cx,
                               sDbgAutoscrollNeeded, sDbgAutoscrollSet));
            }
        }
        // E9-class cross-check: where the floating trio children really are
        // (toolbar-client coords) vs the anchor rect the positioner reads now
        {
            MainWindow* winT = FindMainWindowByHwnd(hwnd);
            if (winT) {
                POINT org{0, 0};
                ClientToScreen(hwnd, &org);
                auto relRect = [&](HWND h) {
                    RECT r{};
                    if (!h || !IsWindow(h) || !GetWindowRect(h, &r)) {
                        return Rect{0, 0, -1, -1};
                    }
                    return Rect{r.left - org.x, r.top - org.y, (int)(r.right - r.left), (int)(r.bottom - r.top)};
                };
                Rect rcC = relRect(winT->autoScroll.hwndTimerCheck);
                Rect rcL = relRect(winT->autoScroll.hwndTimerLabel);
                Rect rcE = relRect(winT->autoScroll.hwndTimerEdit);
                Rect anc = TbGetRectForCmd(hwnd, CmdAutoScrollToggle);
                out.Append(fmt("d6c trio check=%d,%d %dx%d label=%d,%d %dx%d edit=%d,%d %dx%d vis=%d/%d/%d\n", rcC.x,
                               rcC.y, rcC.dx, rcC.dy, rcL.x, rcL.y, rcL.dx, rcL.dy, rcE.x, rcE.y, rcE.dx, rcE.dy,
                               IsWindowVisible(winT->autoScroll.hwndTimerCheck) ? 1 : 0,
                               IsWindowVisible(winT->autoScroll.hwndTimerLabel) ? 1 : 0,
                               IsWindowVisible(winT->autoScroll.hwndTimerEdit) ? 1 : 0));
                out.Append(fmt("d6d anchor=%d,%d %dx%d\n", anc.x, anc.y, anc.dx, anc.dy));
            }
        }
    }
    for (int i = 0; i < n; i++) {
        WCHAR buf[512]{};
        TBBUTTONINFOW bi{};
        bi.cbSize = sizeof(bi);
        bi.dwMask = TBIF_BYINDEX | TBIF_COMMAND | TBIF_TEXT | TBIF_STATE | TBIF_STYLE | TBIF_SIZE;
        bi.pszText = buf;
        bi.cchText = dimof(buf);
        TbGetButtonInfo(hwnd, i, &bi);
        RECT r{};
        SendMessageW(hwnd, TB_GETITEMRECT, (WPARAM)i, (LPARAM)&r);
        bool hidden = (bi.fsState & TBSTATE_HIDDEN) != 0;
        bool enabled = (bi.fsState & TBSTATE_ENABLED) != 0;
        bool checked = (bi.fsState & TBSTATE_CHECKED) != 0;
        // text= carries the real label without the leading pad spaces our width
        // reservation bakes into the string (tests key their parser on it)
        int nLead = 0;
        while (buf[nLead] == L' ') {
            nLead++;
        }
        out.Append(fmt("idx=%d cmd=%d hidden=%d enabled=%d checked=%d rect=%d,%d,%d,%d style=0x%02X cx=%d text=%s\n", i,
                       (int)bi.idCommand, hidden ? 1 : 0, enabled ? 1 : 0, checked ? 1 : 0, (int)r.left, (int)r.top,
                       (int)r.right, (int)r.bottom, (int)bi.fsStyle, (int)bi.cx, ToUtf8Temp(WStr(buf + nLead))));
    }
    for (int i = 0; i < nTools; i++) {
        TTTOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        if (!SendMessageW(hwndTt, TTM_ENUMTOOLSW, (WPARAM)i, (LPARAM)&ti)) {
            continue;
        }
        out.Append(fmt("tool=%d uid=%d rect=%d,%d,%d,%d\n", i, (int)ti.uId, (int)ti.rect.left, (int)ti.rect.top,
                       (int)ti.rect.right, (int)ti.rect.bottom));
    }
    *exitCodeOut = 0;
    return ToStrTemp(out);
}

// https://docs.microsoft.com/en-us/windows/win32/controls/toolbar-control-reference
void CreateToolbar(MainWindow* win) {
    bool isRtl = IsUIRtl();

    kButtonSpacingX = 0;
    HINSTANCE hinst = GetModuleHandle(nullptr);
    HWND hwndParent = win->hwndFrame;

    // WS_CLIPSIBLINGS so that in overlay mode the canvas (a lower-Z sibling)
    // doesn't paint over the floating toolbar
    DWORD style = WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | RBS_VARHEIGHT;
    if (IsCurrentThemeDefault()) {
        style |= WS_BORDER | RBS_BANDBORDERS;
    }
    style |= CCS_NODIVIDER | CCS_NOPARENTALIGN | WS_VISIBLE;
    DWORD exStyle = WS_EX_TOOLWINDOW;
    if (isRtl) exStyle |= WS_EX_LAYOUTRTL;

    win->hwndReBar = CreateWindowExW(exStyle, REBARCLASSNAME, nullptr, style, 0, 0, 0, 0, hwndParent, (HMENU)IDC_REBAR,
                                     hinst, nullptr);
    SetWindowSubclass(win->hwndReBar, ReBarWndProc, 0, 0);

    REBARINFO rbi{};
    rbi.cbSize = sizeof(REBARINFO);
    rbi.fMask = 0;
    rbi.himl = (HIMAGELIST) nullptr;
    SendMessageW(win->hwndReBar, RB_SETBARINFO, 0, (LPARAM)&rbi);
    if (!IsCurrentThemeDefault()) {
        SendMessageW(win->hwndReBar, RB_SETBKCOLOR, 0, ThemeControlBackgroundColor());
    }

    style = WS_CHILD | WS_CLIPSIBLINGS | TBSTYLE_TOOLTIPS | TBSTYLE_FLAT;
    // NO TBSTYLE_WRAPABLE: in a wrapable toolbar comctl OWNS the wrap states
    // and recomputes them (sequential at the child's transient width),
    // discarding the app's group plan. Rows are controlled EXCLUSIVELY by the
    // TBSTATE_WRAP breaks baked in by RebuildToolbarButtonsForWidth
    // (PackToolbarGroupsByWidth) — the classic manual multi-row technique.
    style |= TBSTYLE_LIST | CCS_NODIVIDER | CCS_NOPARENTALIGN;
    // Rebar-hosted toolbar transparency removed (s36-an revert): opaque background
    // avoids white band and button disappearance on non-default themes.
    exStyle = 0;
    if (isRtl) exStyle |= WS_EX_LAYOUTRTL;
    HMENU cmd = (HMENU)IDC_TOOLBAR;
    HWND hwndToolbar =
        CreateWindowExW(exStyle, TOOLBARCLASSNAME, nullptr, style, 0, 0, 0, 0, win->hwndReBar, cmd, hinst, nullptr);
    win->hwndToolbar = hwndToolbar;
    TbSetButtonStructSize(hwndToolbar, sizeofi(TBBUTTON));

    // Unconditionally strip comctl32 v6 themes so NM_CUSTOMDRAW clrText/font are honored under any Windows theme
    SetWindowTheme(hwndToolbar, L"", L"");

    if (UseDarkModeLib()) {
        dmlib::setWindowNotifyCustomDrawSubclass(win->hwndReBar);
    }

    PopulateCustomToolbarButtons();
    int iconSize = SetToolbarIconsImageList(win);

    TBMETRICS tbMetrics{};
    tbMetrics.cbSize = sizeof(tbMetrics);
    // tbMetrics.dwMask = TBMF_PAD;
    tbMetrics.dwMask = TBMF_BUTTONSPACING;
    TbGetMetrics(hwndToolbar, &tbMetrics);
    int yPad = DpiScale(win->hwndFrame, 2);
    tbMetrics.cxPad += DpiScale(win->hwndFrame, 14);
    tbMetrics.cyPad += yPad;
    tbMetrics.cxButtonSpacing += DpiScale(win->hwndFrame, kButtonSpacingX);
    // tbMetrics.cyButtonSpacing += DpiScale(win->hwndFrame, 4);
    TbSetMetrics(hwndToolbar, &tbMetrics);

    DWORD exstyle = TbGetExtendedStyle(hwndToolbar);
    exstyle |= TBSTYLE_EX_MIXEDBUTTONS;
    exstyle |= TBSTYLE_EX_DRAWDDARROWS;
    TbSetExtendedStyle(hwndToolbar, exstyle);

    AddAllToolbarButtons(win, hwndToolbar);
    TbSetButtonSize(hwndToolbar, Size(iconSize, iconSize));
    EnforceToolbarTextButtonWidths(win, hwndToolbar);
    // comctl re-derives text-button widths lazily: right after Enforce the
    // widened Autoscroll (timer trio) / page box still report their OLD
    // TB_GETITEMRECT, so the resync below would snapshot pre-shift rects
    // (racy: sometimes comctl's own layout pass wins, sometimes not). Force
    // the derivation now (TB_AUTOSIZE), then sync tooltip tool rects to the
    // final layout (same pattern as the relocate handler)
    TbAutosIZE(hwndToolbar);
    UpdateToolbarTooltipRects(hwndToolbar);

    Rect rc = TbGetItemRect(hwndToolbar, 0);

    ShowWindow(hwndToolbar, SW_SHOW);

    REBARBANDINFOW rbBand{};
    rbBand.cbSize = sizeof(REBARBANDINFOW);
    rbBand.fMask = RBBIM_STYLE | RBBIM_CHILD | RBBIM_CHILDSIZE;
    // RBBS_VARIABLEHEIGHT lets the band's height track the toolbar's wrapped
    // row count (see SetToolbarBandToRowHeight). cxMinChild must be one
    // button, not the whole row, or the toolbar never narrows and never wraps.
    // NO RBBS_FIXEDSIZE: with it, comctl can pin the child to a transient
    // width during a resize storm and later collapse it to 0 (empty toolbar).
    // Single-band rebar shows no gripper without it, so the look is unchanged.
    rbBand.fStyle = RBBS_VARIABLEHEIGHT;
    if (IsAppThemed() && IsCurrentThemeDefault()) {
        rbBand.fStyle |= RBBS_CHILDEDGE;
    }
    rbBand.hbmBack = nullptr;
    rbBand.lpText = (WCHAR*)L"Toolbar"; // NOLINT
    rbBand.hwndChild = hwndToolbar;
    rbBand.cxMinChild = rc.dx;
    rbBand.cyMinChild = rc.dy + (2 * rc.y);
    rbBand.cx = 0;
    SendMessageW(win->hwndReBar, RB_INSERTBAND, (WPARAM)-1, (LPARAM)&rbBand);

    SetWindowPos(win->hwndReBar, nullptr, 0, 0, 0, 0, SWP_NOZORDER);

    int defFontSize = GetAppFontSize(win->hwndFrame);
    // ToolbarSize scales icons only; UI font size comes from UIFontSize (GetAppFontSize).
    int newSize = defFontSize;
    int maxFontSize = iconSize - (yPad * 2) - 2; // -2 determined empirically
    if (newSize > maxFontSize) {
        logfa("CreateToolbar: setting toolbar font size to %d (scaled was %d, default size: %d)\n", maxFontSize,
              newSize, defFontSize);
        newSize = maxFontSize;
    } else {
        logfa("CreateToolbar: setting toolbar font size to %d (default size: %d)\n", newSize, defFontSize);
    }
    auto* font = GetDefaultGuiFontOfSize(newSize);
    HwndSetFont(hwndToolbar, font);

    CreatePageBox(win, font, iconSize);
    SubclassToolbar(win);

    // a document can already be loaded when we're re-creating the toolbar
    // (settings reload, DPI or RTL change), so restore the page box instead
    // of leaving it blank until the next page change
    DocController* ctrl = win->ctrl;
    UpdateToolbarPageText(win, ctrl ? ctrl->PageCount() : -1);
    if (ctrl) {
        TempStr label = ctrl->GetPageLabeTemp(ctrl->CurrentPageNo());
        HwndSetText(win->hwndPageEdit, label);
        // the box is created with ES_NUMBER; docs with page labels need it off
        HwndSetWindowStyle(win->hwndPageEdit, ES_NUMBER, !ctrl->HasPageLabels());
    }
    UpdateToolbarFindText(win);
}

void ReCreateToolbar(MainWindow* win) {
    if (win->hwndReBar) {
        HwndDestroyWindowSafe(&win->hwndPageLabel);
        HwndDestroyWindowSafe(&win->hwndPageEdit);
        HwndDestroyWindowSafe(&win->hwndPageBg);
        HwndDestroyWindowSafe(&win->hwndPageTotal);
        HwndDestroyWindowSafe(&win->autoScroll.hwndEtaLabel);
        HwndDestroyWindowSafe(&win->flashcard.hwndChapterLabel);
        HwndDestroyWindowSafe(&win->autoScroll.hwndTimerCheck);
        HwndDestroyWindowSafe(&win->autoScroll.hwndTimerLabel);
        HwndDestroyWindowSafe(&win->autoScroll.hwndTimerEdit);
        ClearChapterOverlayState();
        HwndDestroyWindowSafe(&win->hwndToolbar);
        HwndDestroyWindowSafe(&win->hwndReBar);
    }
    // Re-initialize autoscroll timer settings from global prefs
    win->autoScroll.timerMinutesSetting = (DWORD)gGlobalPrefs->autoScrollTimerMinutes;
    win->autoScroll.timerEnabled = gGlobalPrefs->autoScrollTimerEnabled;
    CreateToolbar(win);
    // Recreate second toolbar if it existed
    if (win->archTools.hwndReBar2) {
        DestroyToolbar2(win);
        CreateToolbar2(win);
    }
}

// Second toolbar (Arch Tools) - shown below main toolbar when Arch Tools is ON
void CreateToolbar2(MainWindow* win) {
    if (win->archTools.hwndReBar2) {
        return; // already created
    }
    bool isRtl = IsUIRtl();
    HINSTANCE hinst = GetModuleHandle(nullptr);
    HWND hwndParent = win->hwndFrame;

    DWORD style = WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | RBS_VARHEIGHT;
    if (IsCurrentThemeDefault()) {
        style |= WS_BORDER | RBS_BANDBORDERS;
    }
    style |= CCS_NODIVIDER | CCS_NOPARENTALIGN;
    DWORD exStyle = WS_EX_TOOLWINDOW;
    if (isRtl) exStyle |= WS_EX_LAYOUTRTL;

    win->archTools.hwndReBar2 = CreateWindowExW(exStyle, REBARCLASSNAME, nullptr, style, 0, 0, 0, 0, hwndParent,
                                                (HMENU)IDC_ARCH_REBAR, hinst, nullptr);

    REBARINFO rbi{};
    rbi.cbSize = sizeof(REBARINFO);
    rbi.fMask = 0;
    rbi.himl = (HIMAGELIST) nullptr;
    SendMessageW(win->archTools.hwndReBar2, RB_SETBARINFO, 0, (LPARAM)&rbi);
    SendMessageW(win->archTools.hwndReBar2, RB_SETBKCOLOR, 0, ThemeControlBackgroundColor());

    style = WS_CHILD | WS_CLIPSIBLINGS | TBSTYLE_TOOLTIPS | TBSTYLE_FLAT;
    style |= TBSTYLE_LIST | CCS_NODIVIDER | CCS_NOPARENTALIGN | TBSTYLE_WRAPABLE;
    // rebar-hosted: toolbar background must be opaque to avoid white band on
    // Windows 10/11 default themes (s36-an revert). Transparency caused buttons
    // to disappear/turn white after cadf9ce.
    exStyle = 0;
    if (isRtl) exStyle |= WS_EX_LAYOUTRTL;
    HMENU cmd = (HMENU)IDC_ARCH_TOOLBAR;
    HWND hwndToolbar2 = CreateWindowExW(exStyle, TOOLBARCLASSNAME, nullptr, style, 0, 0, 0, 0,
                                        win->archTools.hwndReBar2, cmd, hinst, nullptr);
    win->archTools.hwndToolbar2 = hwndToolbar2;
    TbSetButtonStructSize(hwndToolbar2, sizeofi(TBBUTTON));

    // TBSTYLE_EX_MIXEDBUTTONS lets comctl center each button's own text under
    // the button rect, so our POSTPAINT centered re-draw lands on the same
    // spot instead of ghosting over a left-aligned draw (same combo as the
    // main toolbar and flashcard toolbar).
    DWORD tbEx2 = TbGetExtendedStyle(hwndToolbar2);
    tbEx2 |= TBSTYLE_EX_MIXEDBUTTONS;
    TbSetExtendedStyle(hwndToolbar2, tbEx2);

    // Unconditionally strip comctl32 v6 themes so NM_CUSTOMDRAW clrText/font are honored under any Windows theme
    SetWindowTheme(hwndToolbar2, L"", L"");

    if (UseDarkModeLib()) {
        dmlib::setWindowNotifyCustomDrawSubclass(win->archTools.hwndReBar2);
    }
    // Custom-draw subclass runs AFTER dmlib (LIFO → first). Wipes comctl's
    // white button face + label for Arch text-only buttons before re-drawing
    // with theme colors. Without this, TBSTYLE_LIST buttons appear white.
    ToolbarSubclassSecondaryRebar(win, win->archTools.hwndReBar2);

    // Add 5 buttons: Scale, Measure, Clean lines, Reset Scale, Clean All
    struct ToolbarButtonInfo2 {
        TbIcon bmpIndex;
        int cmdId;
        Str toolTip;
    };
    static ToolbarButtonInfo2 gToolbar2Buttons[] = {
        {TbIcon::Text, CmdArchScale, _TRN("Scale")},          {TbIcon::Text, CmdArchMeasure, _TRN("Measure")},
        {TbIcon::Text, CmdArchMeasureRadius, _TRN("Radius")}, {TbIcon::Text, CmdArchRefLine, _TRN("Ref Line")},
        {TbIcon::Text, CmdArchClear, _TRN("Clean lines")},    {TbIcon::Text, CmdArchResetScale, _TRN("Reset Scale")},
        {TbIcon::Text, CmdArchCleanAll, _TRN("Clean All")},
    };
    constexpr int kToolbar2ButtonsCount = dimof(gToolbar2Buttons);

    TBBUTTON tbButtons2[kToolbar2ButtonsCount];
    for (int i = 0; i < kToolbar2ButtonsCount; i++) {
        const ToolbarButtonInfo2& bi = gToolbar2Buttons[i];
        TBBUTTON b{};
        b.idCommand = bi.cmdId;
        b.iBitmap = (int)bi.bmpIndex;
        b.fsState = TBSTATE_ENABLED;
        b.fsStyle = BTNS_BUTTON;
        // Measure/Radius/Ref Line buttons are toggles — need BTNS_CHECK
        if (bi.cmdId == CmdArchMeasure || bi.cmdId == CmdArchMeasureRadius || bi.cmdId == CmdArchRefLine) {
            b.fsStyle |= BTNS_CHECK;
        }
        if (bi.bmpIndex == TbIcon::Text) {
            b.fsStyle |= BTNS_SHOWTEXT;
            b.fsStyle |= BTNS_AUTOSIZE;
        }
        Str s = trans::GetTranslation(bi.toolTip);
        b.iString = (INT_PTR)CWStrTemp(s);
        tbButtons2[i] = b;
    }
    TbAddButtons(hwndToolbar2, kToolbar2ButtonsCount, tbButtons2);

    // Post-add text-button sizing for Arch toolbar buttons (label + pad).
    PostAddTextButtonSizing(win, hwndToolbar2);

    // Use same icon size as main toolbar
    int iconSize = DpiScale(hwndParent, gGlobalPrefs->toolbarSize);
    iconSize = RoundUp(iconSize, 4);
    TbSetBitmapSize(hwndToolbar2, Size(iconSize, iconSize));
    TbSetButtonSize(hwndToolbar2, Size(iconSize, iconSize));

    Rect rc = TbGetItemRect(hwndToolbar2, 0);

    ShowWindow(hwndToolbar2, SW_SHOW);

    REBARBANDINFOW rbBand{};
    rbBand.cbSize = sizeof(REBARBANDINFOW);
    rbBand.fMask = RBBIM_STYLE | RBBIM_CHILD | RBBIM_CHILDSIZE;
    // same wrap-on-narrow behavior as the main toolbar (SetToolbarBandToRowHeight)
    rbBand.fStyle = RBBS_FIXEDSIZE | RBBS_VARIABLEHEIGHT;
    if (IsAppThemed() && IsCurrentThemeDefault()) {
        rbBand.fStyle |= RBBS_CHILDEDGE;
    }
    rbBand.hbmBack = nullptr;
    rbBand.lpText = (WCHAR*)L"Arch Tools Toolbar"; // NOLINT
    rbBand.hwndChild = hwndToolbar2;
    rbBand.cxMinChild = rc.dx;
    rbBand.cyMinChild = rc.dy + (2 * rc.y);
    rbBand.cx = 0;
    SendMessageW(win->archTools.hwndReBar2, RB_INSERTBAND, (WPARAM)-1, (LPARAM)&rbBand);

    // Size rebar to frame width so toolbar wraps at correct width (like main toolbar).
    // v1.0.12 pattern: size rebar to frame width but only toolbar height initially.
    {
        Rect rcFrame = HwndClientRect(hwndParent);
        SetWindowPos(win->archTools.hwndReBar2, nullptr, 0, 0, rcFrame.dx, rc.dy + (2 * rc.y),
                     SWP_NOZORDER | SWP_NOMOVE);
        // Toolbar receives WM_SIZE and wraps naturally; band height updated in RelayoutFrame
        // via SetToolbarBandToRowHeight when rebar receives WM_SIZE.
    }
    // Second pass after rebar resize once the real wrap width is known.
    PostAddTextButtonSizing(win, hwndToolbar2);

    // Initially hidden
    ShowWindow(win->archTools.hwndReBar2, SW_HIDE);

    // Paint subclass handles dark-theme button redraw. Do NOT install
    // WndProcToolbar (SetWindowLongPtr) on secondary toolbars: mixing it with
    // the SetWindowSubclass-based paint subclass on one HWND recurses forever
    // through the shared DefWndProcToolbar (stack overflow, READ s36). The
    // Flashcard toolbar (working precedent) never installs WndProcToolbar.
    // Paint subclass runs after comctl paints → wipe white faces, re-draw text
    ToolbarSubclassPaint(win, win->archTools.hwndToolbar2);
}

// ORDERING RULE (see FLOW/toolbar-critical-ordering.dot): SetWindowTheme
// MUST run BEFORE TbAddButtons on a secondary toolbar. A theme strip AFTER
// TbAddButtons invalidates comctl's per-button layout (TB_GETITEMRECT starts
// failing -> ReportIf terminates the app) and paints the band blank.
// ToolbarSetupSecondaryRebar strips the theme first, before any buttons are
// added — see ToolbarApplyThemeToRebar (deleted, s68) for the old, wrong order.
void ToolbarSetupSecondaryRebar(HWND hwndRebar) {
    SetWindowSubclass(hwndRebar, ReBarWndProc, 0, 0);
    REBARINFO rbi{};
    rbi.cbSize = sizeof(REBARINFO);
    rbi.fMask = 0;
    rbi.himl = (HIMAGELIST) nullptr;
    SendMessageW(hwndRebar, RB_SETBARINFO, 0, (LPARAM)&rbi);
    SendMessageW(hwndRebar, RB_SETBKCOLOR, 0, ThemeControlBackgroundColor());
    if (UseDarkModeLib()) {
        dmlib::setWindowNotifyCustomDrawSubclass(hwndRebar);
    }
}

// Subclass ID for Arch/Edit rebar custom-draw subclass. Unique (not 0) to
// avoid colliding with ReBarWndProc (also ID 0) installed on the main rebar.
constexpr UINT_PTR kArchEditRebarSubclassId = 42;

// Dedicated rebar subclass for Arch/Edit secondary toolbars. Handles
// NM_CUSTOMDRAW directly with wipe+redraw in ITEMPOSTPAINT, bypassing dmlib's
// interception of item-level custom draw on the rebar. Modeled after
// FlashcardReBarSubclassProc (FlashcardToolbar.cpp:146) which works because
// it's installed after dmlib (LIFO → first) and consumes NM_CUSTOMDRAW for
// its own toolbar HWND only.
//
// IMPORTANT: in NM_CUSTOMDRAW, dwItemSpec is the COMMAND ID, not a button
// index. It must be mapped to a button index via TB_COMMANDTOINDEX before
// being passed to TbGetButtonInfo/TB_GETITEMRECT (flashcard toolbar
// precedent, FlashcardToolbar.cpp:225). If TB_COMMANDTOINDEX returns -1
// (command not found), the handler bails with CDRF_DODEFAULT.
//
// Installed AFTER dmlib::setWindowNotifyCustomDrawSubclass on the rebar so
// this subclass runs first (LIFO). Everything not matching Arch/Edit falls
// through to DefSubclassProc → dmlib → ReBarWndProc, so main toolbar and
// other rebars are unaffected.
static LRESULT CALLBACK ToolbarArchEditRebarSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                                         UINT_PTR uIdSubclass, DWORD_PTR /*dwRefData*/) {
    if (uMsg == WM_NOTIFY) {
        NMHDR* hdr = (NMHDR*)lParam;
        MainWindow* win = FindMainWindowByHwnd(hWnd);
        if (win && hdr && hdr->code == NM_CUSTOMDRAW) {
            HWND chwnd = hdr->hwndFrom;
            if (chwnd == win->archTools.hwndToolbar2 || chwnd == win->editTools.hwndToolbarEdit) {
                auto* custDraw = (NMTBCUSTOMDRAW*)hdr;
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
                        // NM_CUSTOMDRAW dwItemSpec is the command ID, not a
                        // button index — map via TB_COMMANDTOINDEX (flashcard
                        // toolbar precedent). Unknown command -> bail out.
                        int btnCmd = (int)custDraw->nmcd.dwItemSpec;
                        int btnIdx = (int)SendMessageW(hwndToolbar, TB_COMMANDTOINDEX, btnCmd, 0);
                        if (btnIdx < 0) {
                            return CDRF_DODEFAULT;
                        }
                        bool isCheckedToggle = false;
                        bool isTextBtn = false;
                        TBBUTTONINFOW bi1{};
                        bi1.cbSize = sizeof(bi1);
                        bi1.dwMask = TBIF_BYINDEX | TBIF_COMMAND | TBIF_STYLE | TBIF_TEXT;
                        WCHAR tbuf1[256]{};
                        bi1.pszText = tbuf1;
                        bi1.cchText = dimof(tbuf1);
                        // TB_GETBUTTONINFOW returns the button INDEX — button 0
                        // is falsy, so a truthy test skips it (see the same trap
                        // in EnforceToolbarTextButtonWidths). Failure is negative.
                        if (TbGetButtonInfo(hwndToolbar, btnIdx, &bi1) >= 0) {
                            if (bi1.idCommand > 0 && SendMessageW(hwndToolbar, TB_ISBUTTONCHECKED, bi1.idCommand, 0)) {
                                col = ThemeWindowTextColor();
                                SelectObject(custDraw->nmcd.hdc, GetAppTreeFontEx(hwndToolbar, true, false));
                                isCheckedToggle = true;
                            }
                            if (!isCheckedToggle && (bi1.fsStyle & BTNS_SHOWTEXT) && tbuf1[0]) {
                                isTextBtn = true;
                            }
                        }
                        custDraw->clrText = col;
                        SetTextColor(custDraw->nmcd.hdc, col);
                        return isTextBtn ? CDRF_NEWFONT | CDRF_NOTIFYPOSTPAINT : CDRF_NEWFONT;
                    }
                    case CDDS_ITEMPOSTPAINT: {
                        HWND hwndToolbar2 = custDraw->nmcd.hdr.hwndFrom;
                        // NM_CUSTOMDRAW dwItemSpec is the command ID, not a
                        // button index — map via TB_COMMANDTOINDEX (flashcard
                        // toolbar precedent). Unknown command -> bail out.
                        int btnCmd2 = (int)custDraw->nmcd.dwItemSpec;
                        int idx2 = (int)SendMessageW(hwndToolbar2, TB_COMMANDTOINDEX, btnCmd2, 0);
                        if (idx2 < 0) {
                            return CDRF_DODEFAULT;
                        }
                        TBBUTTONINFOW bi2{};
                        bi2.cbSize = sizeof(bi2);
                        bi2.dwMask = TBIF_BYINDEX | TBIF_STYLE | TBIF_TEXT | TBIF_COMMAND;
                        WCHAR txtBuf[256]{};
                        bi2.pszText = txtBuf;
                        bi2.cchText = dimof(txtBuf);
                        if (TbGetButtonInfo(hwndToolbar2, idx2, &bi2) < 0) {
                            return CDRF_DODEFAULT;
                        }
                        if (!(bi2.fsStyle & BTNS_SHOWTEXT) || !txtBuf[0]) return CDRF_DODEFAULT;
                        RECT rcBtn{};
                        SendMessageW(hwndToolbar2, TB_GETITEMRECT, idx2, (LPARAM)&rcBtn);
                        UINT st = custDraw->nmcd.uItemState;
                        COLORREF bg = (st & CDIS_HOT) ? ThemeHotBackgroundColor() : ThemeControlBackgroundColor();
                        HBRUSH bgBr = CreateSolidBrush(bg);
                        FillRect(custDraw->nmcd.hdc, &rcBtn, bgBr);
                        DeleteObject(bgBr);
                        SetTextColor(custDraw->nmcd.hdc, (st & (CDIS_DISABLED | CDIS_GRAYED))
                                                             ? ThemeWindowTextDisabledColor()
                                                             : ThemeWindowTextColor());
                        HFONT fnt = (HFONT)SendMessageW(hwndToolbar2, WM_GETFONT, 0, 0);
                        HGDIOBJ oldF = SelectObject(custDraw->nmcd.hdc, fnt);
                        SetBkMode(custDraw->nmcd.hdc, TRANSPARENT);
                        // labels carry leading spaces that reserve the pad (see
                        // EnforceToolbarTextButtonWidths) — draw the real label
                        WCHAR* txt2 = txtBuf;
                        while (*txt2 == L' ') {
                            txt2++;
                        }
                        DrawTextW(custDraw->nmcd.hdc, txt2, -1, &rcBtn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                        SelectObject(custDraw->nmcd.hdc, oldF);
                        return CDRF_DODEFAULT;
                    }
                    default:
                        break;
                }
            }
        }
    }
    if (WM_NCDESTROY == uMsg) {
        RemoveWindowSubclass(hWnd, ToolbarArchEditRebarSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

// Install the Arch/Edit rebar custom-draw subclass. Must run AFTER
// dmlib::setWindowNotifyCustomDrawSubclass so this subclass runs first (LIFO).
void ToolbarSubclassSecondaryRebar(MainWindow* win, HWND hwndRebar) {
    if (!win || !hwndRebar) {
        return;
    }
    SetWindowSubclass(hwndRebar, ToolbarArchEditRebarSubclassProc, kArchEditRebarSubclassId, 0);
}

// Install the paint subclass on Arch/Edit toolbar windows. Runs after comctl
// paints, so we can wipe white button faces and re-draw with theme colors.
static LRESULT CALLBACK ToolbarPaintSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                                 UINT_PTR uIdSubclass, DWORD_PTR /*dwRefData*/);
void ToolbarSubclassPaint(MainWindow* win, HWND hwndToolbar) {
    if (!win || !hwndToolbar) {
        return;
    }
    SetWindowSubclass(hwndToolbar, ToolbarPaintSubclassProc, 0, 0);
}

static LRESULT CALLBACK ToolbarPaintSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                                 UINT_PTR uIdSubclass, DWORD_PTR /*dwRefData*/) {
    if (uMsg == WM_PAINT) {
        LRESULT res = DefSubclassProc(hWnd, uMsg, wParam, lParam);
        MainWindow* win = FindMainWindowByHwnd(hWnd);
        if (win && !win->isBeingClosed &&
            (hWnd == win->archTools.hwndToolbar2 || hWnd == win->editTools.hwndToolbarEdit ||
             hWnd == win->hwndTocToolbar)) {
            // NOTE: DefSubclassProc already validated the update region, so
            // BeginPaint would return an empty rect. Use GetDC instead to
            // paint over comctl's output.
            HDC hdc = GetDC(hWnd);
            if (hdc) {
                int count = (int)SendMessageW(hWnd, TB_BUTTONCOUNT, 0, 0);
                for (int i = 0; i < count; i++) {
                    TBBUTTONINFOW bi{};
                    bi.cbSize = sizeof(bi);
                    bi.dwMask = TBIF_BYINDEX | TBIF_STATE | TBIF_STYLE | TBIF_TEXT | TBIF_COMMAND;
                    WCHAR tbuf[256]{};
                    bi.pszText = tbuf;
                    bi.cchText = dimof(tbuf);
                    // TbGetButtonInfo, not a raw TB_GETBUTTONINFO: the raw
                    // constant is the ANSI message, which comctl answers from
                    // the ANSI struct — the wide query comes back empty, every
                    // button looked text-less here and this wipe+re-draw never
                    // ran (comctl's own ellipsized label stood instead)
                    if (TbGetButtonInfo(hWnd, i, &bi) < 0) continue;
                    if (!(bi.fsStyle & BTNS_SHOWTEXT) || !tbuf[0]) continue;
                    RECT rc{};
                    if (!SendMessageW(hWnd, TB_GETITEMRECT, i, (LPARAM)&rc)) continue;
                    // Wipe comctl's button face
                    HBRUSH bgBr = CreateSolidBrush(ThemeControlBackgroundColor());
                    FillRect(hdc, &rc, bgBr);
                    DeleteObject(bgBr);
                    // Draw text centered
                    SetTextColor(hdc, ThemeWindowTextColor());
                    SetBkMode(hdc, TRANSPARENT);
                    HFONT fnt = (HFONT)SendMessageW(hWnd, WM_GETFONT, 0, 0);
                    HGDIOBJ oldF = SelectObject(hdc, fnt);
                    // labels carry leading spaces that reserve the pad (see
                    // EnforceToolbarTextButtonWidths) — draw the real label
                    WCHAR* txt = tbuf;
                    while (*txt == L' ') {
                        txt++;
                    }
                    DrawTextW(hdc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(hdc, oldF);
                    // checked-state 3px underline (white text color in dark theme)
                    if (bi.fsState & TBSTATE_CHECKED) {
                        RECT rcLine = {rc.left + 2, rc.bottom - 3, rc.right - 2, rc.bottom};
                        HBRUSH br = CreateSolidBrush(ThemeWindowTextColor());
                        FillRect(hdc, &rcLine, br);
                        DeleteObject(br);
                    }
                }
                ReleaseDC(hWnd, hdc);
            }
        }
        return res;
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

void DestroyToolbar2(MainWindow* win) {
    if (win->archTools.hwndReBar2) {
        HwndDestroyWindowSafe(&win->archTools.hwndToolbar2);
        HwndDestroyWindowSafe(&win->archTools.hwndReBar2);
    }
}

void UpdateToolbar2State(MainWindow* win) {
    if (!win->archTools.hwndToolbar2) return;
    // Update Measure button checked state based on archToolMode
    SetToolbarButtonCheckedState(win, CmdArchMeasure, win->archTools.toolMode == 2);
    SetToolbarButtonCheckedState(win, CmdArchMeasureRadius, win->archTools.toolMode == 3);
    SetToolbarButtonCheckedState(win, CmdArchRefLine, win->archTools.toolMode == 4);
    // Crop Align moved to Edit toolbar — synced via ToolbarUpdateStateForWindow
    // Scale button is not a toggle (it opens dialog), so no checked state needed
    // Reset Scale is a push button, no checked state
}

static int MenuBarToolbarIdealDy(MainWindow* win) {
    HFONT font = GetAppMenuFont(win->hwndFrame);
    int dy = FontDyPx(win->hwndFrame, font) + DpiScale(win->hwndFrame, 4);
    int minDy = DpiScale(win->hwndFrame, kTabBarDy);
    return std::max(dy, minDy);
}

int GetMenuBarRebarHeight(MainWindow* win) {
    HWND hwnd = win ? win->hwndMenuReBar : nullptr;
    if (!hwnd || !::IsWindow(hwnd)) {
        return 0;
    }
    // RB_GETBARHEIGHT underreports by 1px without WS_BORDER
    int dy = (int)SendMessageW(hwnd, RB_GETBARHEIGHT, 0, 0) + 1;
    if (dy > 1) {
        if (IsRunningOnWine()) {
            logf("GetMenuBarRebarHeight: rebar=%p RB_GETBARHEIGHT=%d\n", win->hwndMenuReBar, dy);
        }
        return dy;
    }
    int ideal = MenuBarToolbarIdealDy(win);
    if (IsRunningOnWine()) {
        logf("GetMenuBarRebarHeight: rebar=%p RB_GETBARHEIGHT=%d fallbackIdeal=%d\n", win->hwndMenuReBar, dy, ideal);
    }
    return ideal;
}

// --- Menu bar as rebar control (used when tabs are in titlebar) ---

static LRESULT CALLBACK MenuBarReBarWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass,
                                            DWORD_PTR /*dwRefData*/) {
    if (WM_ERASEBKGND == uMsg) {
        // always paint background with theme color to avoid gray strips in light theme
        HDC hdc = (HDC)wParam;
        COLORREF bgCol = ThemeControlBackgroundColor();
        auto* bgBrush = CreateSolidBrush(bgCol);
        HdcFillRect(hdc, HwndClientRect(hWnd), bgBrush);
        DeleteObject(bgBrush);
        return 1;
    }
    if (WM_NOTIFY == uMsg) {
        auto* win = FindMainWindowByHwnd(hWnd);
        NMHDR* hdr = (NMHDR*)lParam;
        if (win && hdr->code == NM_CUSTOMDRAW && hdr->hwndFrom == win->hwndMenuToolbar) {
            NMTBCUSTOMDRAW* custDraw = (NMTBCUSTOMDRAW*)hdr;
            switch (custDraw->nmcd.dwDrawStage) {
                case CDDS_PREPAINT:
                    return CDRF_NOTIFYITEMDRAW;
                case CDDS_ITEMPREPAINT: {
                    auto col = ThemeWindowTextColor();
                    UINT itemState = custDraw->nmcd.uItemState;
                    if (itemState & CDIS_DISABLED) {
                        col = ThemeWindowTextDisabledColor();
                    }
                    custDraw->clrText = col;
                    return CDRF_DODEFAULT;
                }
                default:
                    break;
            }
        }
    }
    if (WM_NCDESTROY == uMsg) {
        RemoveWindowSubclass(hWnd, MenuBarReBarWndProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

static LRESULT CALLBACK MenuBarToolbarWndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass,
                                              DWORD_PTR /*dwRefData*/) {
    if (WM_ERASEBKGND == uMsg) {
        // don't erase background here; toolbar paints its own background during WM_PAINT
        // filling here causes visible flicker (erase then paint) during window resize
        return 1;
    }
    if (WM_NCDESTROY == uMsg) {
        RemoveWindowSubclass(hWnd, MenuBarToolbarWndProc, uIdSubclass);
    }
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

constexpr int kMenuBarCmdFirst = 50000;
constexpr int kMenuBarCmdLast = 50020;

struct MenuBarPopupNav {
    MainWindow* win = nullptr;
    HMENU rootMenu = nullptr;
    HMENU currentMenu = nullptr;
    UINT currentFlags = 0;
    int nextMenuIdx = -1;
};

static MenuBarPopupNav gMenuBarPopupNav;

// track when a menu popup was last dismissed so a second click on the same
// menu bar button closes the popup instead of immediately reopening it
static int gMenuBarLastDismissedIdx = -1;
static u64 gMenuBarLastDismissedTick = 0;

static bool ShouldSwitchCustomMenuBarPopup(UINT vk) {
    if (!gMenuBarPopupNav.win || !gMenuBarPopupNav.rootMenu) {
        return false;
    }
    if (!gMenuBarPopupNav.currentMenu || gMenuBarPopupNav.currentMenu != gMenuBarPopupNav.rootMenu) {
        return false;
    }
    if (bit::IsMaskSet(gMenuBarPopupNav.currentFlags, (UINT)MF_POPUP)) {
        return false;
    }

    int menuCount = GetMenuItemCount(gMenuBarPopupNav.win->menu);
    if (menuCount <= 1) {
        return false;
    }

    int step = 0;
    if (vk == VK_LEFT) {
        step = -1;
    } else if (vk == VK_RIGHT) {
        step = 1;
    }
    if (step == 0) {
        return false;
    }

    gMenuBarPopupNav.nextMenuIdx += step;
    if (gMenuBarPopupNav.nextMenuIdx < 0) {
        gMenuBarPopupNav.nextMenuIdx = menuCount - 1;
    } else if (gMenuBarPopupNav.nextMenuIdx >= menuCount) {
        gMenuBarPopupNav.nextMenuIdx = 0;
    }
    return true;
}

// check if mouse is over a different toolbar button and switch to it
static bool ShouldSwitchMenuBarOnMouseMove() {
    if (!gMenuBarPopupNav.win || !gMenuBarPopupNav.win->hwndMenuToolbar) {
        return false;
    }
    HWND hwndTb = gMenuBarPopupNav.win->hwndMenuToolbar;

    Point pt = HwndGetCursorPos(hwndTb);

    // hit-test the toolbar
    int btnCount = TbGetButtonCount(hwndTb);
    for (int i = 0; i < btnCount; i++) {
        Rect rc = TbGetItemRect(hwndTb, i);
        if (rc.Contains(pt.x, pt.y)) {
            TBBUTTON tb{};
            SendMessageW(hwndTb, TB_GETBUTTON, i, (LPARAM)&tb);
            int menuIdx = tb.idCommand - kMenuBarCmdFirst;
            if (menuIdx != gMenuBarPopupNav.nextMenuIdx) {
                gMenuBarPopupNav.nextMenuIdx = menuIdx;
                return true;
            }
            return false;
        }
    }
    return false;
}

static LRESULT CALLBACK MenuBarMsgFilterHook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == MSGF_MENU && gMenuBarPopupNav.win) {
        MSG* msg = (MSG*)lParam;
        if ((msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN) &&
            ShouldSwitchCustomMenuBarPopup((UINT)msg->wParam)) {
            EndMenu();
            return 1;
        }
        if (msg->message == WM_MOUSEMOVE && ShouldSwitchMenuBarOnMouseMove()) {
            EndMenu();
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void UpdateCustomMenuBarMenuSelect(MainWindow* win, WPARAM wp, LPARAM lp) {
    if (gMenuBarPopupNav.win != win) {
        return;
    }

    UINT flags = HIWORD(wp);
    HMENU menu = (HMENU)lp;
    if (flags == 0xFFFF && !menu) {
        gMenuBarPopupNav.currentMenu = nullptr;
        gMenuBarPopupNav.currentFlags = 0;
        return;
    }

    gMenuBarPopupNav.currentMenu = menu;
    gMenuBarPopupNav.currentFlags = flags;
}

void RebuildMenuBarButtons(MainWindow* win) {
    HWND hwndMb = win->hwndMenuToolbar;
    if (!hwndMb) {
        return;
    }

    // remove existing buttons
    while (SendMessageW(hwndMb, TB_DELETEBUTTON, 0, 0)) {
    }

    HMENU menu = win->menu;
    int count = GetMenuItemCount(menu);
    if (count <= 0) {
        return;
    }

    MENUITEMINFOW mii{};
    mii.cbSize = sizeof(MENUITEMINFOW);
    mii.fMask = MIIM_SUBMENU | MIIM_STRING;

    for (int i = 0; i < count && i < (kMenuBarCmdLast - kMenuBarCmdFirst); i++) {
        mii.dwTypeData = nullptr;
        mii.cch = 0;
        GetMenuItemInfoW(menu, i, TRUE, &mii);
        if (!mii.hSubMenu || !mii.cch) {
            continue;
        }
        mii.cch++;
        WCHAR* name = AllocArrayTemp<WCHAR>((int)mii.cch);
        mii.dwTypeData = name;
        GetMenuItemInfoW(menu, i, TRUE, &mii);

        TBBUTTON b{};
        b.iBitmap = I_IMAGENONE;
        b.idCommand = kMenuBarCmdFirst + i;
        b.fsState = TBSTATE_ENABLED;
        b.fsStyle = BTNS_AUTOSIZE | BTNS_SHOWTEXT;
        b.iString = (INT_PTR)name;
        TbAddButtons(hwndMb, 1, &b);
    }

    TbAutosIZE(hwndMb);

    if (win->hwndMenuReBar) {
        Rect rc = TbGetItemRect(hwndMb, 0);
        int menuBarDy = MenuBarToolbarIdealDy(win);
        if (rc.dy > 0) {
            menuBarDy = rc.dy + (2 * rc.y);
        }
        REBARBANDINFOW rbBand{};
        rbBand.cbSize = sizeof(REBARBANDINFOW);
        rbBand.fMask = RBBIM_CHILDSIZE;
        rbBand.cyChild = menuBarDy;
        rbBand.cyMinChild = menuBarDy;
        SendMessageW(win->hwndMenuReBar, RB_SETBANDINFO, 0, (LPARAM)&rbBand);
    }
}

void CreateMenuBarRebar(MainWindow* win) {
    if (!win || win->hwndMenuReBar) {
        return;
    }
    // embedded hosts (TC lister) must not get titlebar menu rebar chrome
    if (gMyWindowWasEmbedded) {
        return;
    }
    HWND hwndParent = win->hwndFrame;
    if (!hwndParent || !::IsWindow(hwndParent)) {
        return;
    }

    bool isRtl = IsUIRtl();
    HINSTANCE hinst = GetModuleHandle(nullptr);

    // create hidden; caller shows after the scheduled relayout positions it
    // no WS_BORDER (avoids 1px gap) and no RBS_BANDBORDERS (avoids gray band separators)
    DWORD style = WS_CHILD | WS_CLIPCHILDREN | RBS_VARHEIGHT;
    style |= CCS_NODIVIDER | CCS_NOPARENTALIGN;
    DWORD exStyle = WS_EX_TOOLWINDOW;
    if (isRtl) {
        exStyle |= WS_EX_LAYOUTRTL;
    }

    win->hwndMenuReBar = CreateWindowExW(exStyle, REBARCLASSNAME, nullptr, style, 0, 0, 0, 0, hwndParent,
                                         (HMENU)IDC_MENUBAR_REBAR, hinst, nullptr);
    SetWindowSubclass(win->hwndMenuReBar, MenuBarReBarWndProc, 0, 0);

    REBARINFO rbi{};
    rbi.cbSize = sizeof(REBARINFO);
    SendMessageW(win->hwndMenuReBar, RB_SETBARINFO, 0, (LPARAM)&rbi);
    SendMessageW(win->hwndMenuReBar, RB_SETBKCOLOR, 0, ThemeControlBackgroundColor());

    style = WS_CHILD | WS_CLIPSIBLINGS | TBSTYLE_FLAT | TBSTYLE_LIST;
    style |= CCS_NODIVIDER | CCS_NOPARENTALIGN;
    // menu bar toolbar transparency removed (s36-an revert)
    exStyle = 0;
    if (isRtl) {
        exStyle |= WS_EX_LAYOUTRTL;
    }

    win->hwndMenuToolbar = CreateWindowExW(exStyle, TOOLBARCLASSNAME, nullptr, style, 0, 0, 0, 0, win->hwndMenuReBar,
                                           (HMENU)IDC_MENUBAR, hinst, nullptr);
    SetWindowSubclass(win->hwndMenuToolbar, MenuBarToolbarWndProc, 0, 0);
    TbSetButtonStructSize(win->hwndMenuToolbar, sizeofi(TBBUTTON));

    if (!UseDarkModeLib() || !dmlib::isEnabled()) {
        if (!IsCurrentThemeDefault()) {
            SetWindowTheme(win->hwndMenuToolbar, L"", L"");
        }
    }

    HFONT font = GetAppMenuFont(win->hwndFrame);
    HwndSetFont(win->hwndMenuToolbar, font);

    DWORD tbExStyle = TbGetExtendedStyle(win->hwndMenuToolbar);
    tbExStyle |= TBSTYLE_EX_MIXEDBUTTONS;
    TbSetExtendedStyle(win->hwndMenuToolbar, tbExStyle);

    RebuildMenuBarButtons(win);

    Rect rc = TbGetItemRect(win->hwndMenuToolbar, 0);
    int menuBarDy = rc.dy + (2 * rc.y);
    if (menuBarDy <= 0) {
        menuBarDy = MenuBarToolbarIdealDy(win);
    }

    ShowWindow(win->hwndMenuToolbar, SW_SHOW);

    REBARBANDINFOW rbBand{};
    rbBand.cbSize = sizeof(REBARBANDINFOW);
    rbBand.fMask = RBBIM_STYLE | RBBIM_CHILD | RBBIM_CHILDSIZE;
    rbBand.fStyle = RBBS_FIXEDSIZE;
    rbBand.hwndChild = win->hwndMenuToolbar;
    rbBand.cxMinChild = 0;
    rbBand.cyMinChild = menuBarDy;
    rbBand.cx = 0;
    SendMessageW(win->hwndMenuReBar, RB_INSERTBAND, (WPARAM)-1, (LPARAM)&rbBand);

    if (UseDarkModeLib()) {
        dmlib::setWindowNotifyCustomDrawSubclass(win->hwndMenuReBar);
        dmlib::setChildCtrlsSubclassAndTheme(win->hwndMenuReBar);
    }
}

void ShowMenuBarRebar(MainWindow* win) {
    HWND hwnd = win ? win->hwndMenuReBar : nullptr;
    if (hwnd && ::IsWindow(hwnd)) {
        ShowWindow(hwnd, SW_SHOW);
    }
}

void DestroyMenuBarRebar(MainWindow* win) {
    if (!win) {
        return;
    }
    // clear fields first so re-entrant layout/paint cannot SetWindowPos them
    HWND hwndTb = win->hwndMenuToolbar;
    HWND hwndRb = win->hwndMenuReBar;
    win->hwndMenuToolbar = nullptr;
    win->hwndMenuReBar = nullptr;
    // hide before destroy so nested paint is less likely to walk half-torn
    // rebar/toolbar scroll-arrow state (comctl32!DrawScrollBar AV)
    if (hwndRb && ::IsWindow(hwndRb)) {
        ShowWindow(hwndRb, SW_HIDE);
    }
    if (hwndTb && ::IsWindow(hwndTb)) {
        ShowWindow(hwndTb, SW_HIDE);
        DestroyWindow(hwndTb);
    }
    if (hwndRb && ::IsWindow(hwndRb)) {
        DestroyWindow(hwndRb);
    }
}

bool IsShowingMenuBarRebar(MainWindow* win) {
    if (!win) {
        return false;
    }
    HWND hwnd = win->hwndMenuReBar;
    if (!hwnd || !::IsWindow(hwnd)) {
        return false;
    }
    // host reparented us as WS_CHILD: menu rebar is being (or about to be)
    // torn down; treat as not showing so layout does not SetWindowPos it
    if (gMyWindowWasEmbedded) {
        return false;
    }
    if (win->presentation) {
        return false;
    }
    return true;
}

bool HandleMenuBarCommand(MainWindow* win, int cmdId) {
    if (cmdId < kMenuBarCmdFirst || cmdId >= kMenuBarCmdLast) {
        return false;
    }
    if (!win->hwndMenuToolbar) {
        return false;
    }

    int menuCount = GetMenuItemCount(win->menu);
    int menuIdx = cmdId - kMenuBarCmdFirst;

    // if same button was clicked shortly after dismissing its popup, treat as toggle-close
    u64 now = GetTickCount64();
    if (menuIdx == gMenuBarLastDismissedIdx && (now - gMenuBarLastDismissedTick) < 500) {
        gMenuBarLastDismissedIdx = -1;
        return true;
    }

    UINT flags = TPM_LEFTALIGN | TPM_TOPALIGN;
    if (IsUIRtl()) {
        flags = TPM_RIGHTALIGN | TPM_TOPALIGN;
    }

    for (;;) {
        HMENU subMenu = GetSubMenu(win->menu, menuIdx);
        if (!subMenu) {
            return true;
        }

        // get button rect in screen coordinates
        int btnCmdId = kMenuBarCmdFirst + menuIdx;
        int btnIdx = (int)SendMessageW(win->hwndMenuToolbar, TB_COMMANDTOINDEX, btnCmdId, 0);
        Rect btnRect = TbGetItemRect(win->hwndMenuToolbar, btnIdx);
        btnRect = HwndMapRectToWindow(btnRect, win->hwndMenuToolbar, HWND_DESKTOP);

        gMenuBarPopupNav.win = win;
        gMenuBarPopupNav.rootMenu = subMenu;
        gMenuBarPopupNav.currentMenu = subMenu;
        gMenuBarPopupNav.currentFlags = 0;
        gMenuBarPopupNav.nextMenuIdx = menuIdx;

        HHOOK hook = SetWindowsHookExW(WH_MSGFILTER, MenuBarMsgFilterHook, nullptr, GetCurrentThreadId());
        TrackPopupMenu(subMenu, flags, btnRect.x, btnRect.y + btnRect.dy, 0, win->hwndFrame, nullptr);
        if (hook) {
            UnhookWindowsHookEx(hook);
        }

        int nextMenuIdx = gMenuBarPopupNav.nextMenuIdx;
        gMenuBarPopupNav = {};
        if (nextMenuIdx == menuIdx || menuCount <= 1) {
            gMenuBarLastDismissedIdx = menuIdx;
            gMenuBarLastDismissedTick = GetTickCount64();
            break;
        }
        menuIdx = nextMenuIdx;
    }

    return true;
}

// Activate a menu bar button by accelerator key (Alt+letter).
// If accel is 0, activate the first menu item.
// Returns true if handled.
bool ActivateMenuBarByAccel(MainWindow* win, WCHAR accel) {
    if (!win->hwndMenuToolbar || !win->menu) {
        return false;
    }

    int count = GetMenuItemCount(win->menu);
    if (count <= 0) {
        return false;
    }

    // if accel is 0 (bare Alt press), open the first menu
    if (accel == 0) {
        return HandleMenuBarCommand(win, kMenuBarCmdFirst);
    }

    // normalize to uppercase for matching
    if (accel >= 'a' && accel <= 'z') {
        accel -= 'a' - 'A';
    }

    // find the menu item whose text has &<accel>
    MENUITEMINFOW mii{};
    mii.cbSize = sizeof(MENUITEMINFOW);
    mii.fMask = MIIM_STRING;

    for (int i = 0; i < count && i < (kMenuBarCmdLast - kMenuBarCmdFirst); i++) {
        mii.dwTypeData = nullptr;
        mii.cch = 0;
        GetMenuItemInfoW(win->menu, i, TRUE, &mii);
        if (!mii.cch) {
            continue;
        }
        mii.cch++;
        WCHAR* name = AllocArrayTemp<WCHAR>((int)mii.cch);
        mii.dwTypeData = name;
        GetMenuItemInfoW(win->menu, i, TRUE, &mii);

        // look for &X where X matches accel
        WStr menuName(name, len(WStr(name)));
        for (int off = 0; off < menuName.len; off++) {
            if (menuName.s[off] == L'&' && off + 1 < menuName.len) {
                WCHAR ch = menuName.s[off + 1];
                if (ch >= 'a' && ch <= 'z') {
                    ch -= 'a' - 'A';
                }
                if (ch == accel) {
                    return HandleMenuBarCommand(win, kMenuBarCmdFirst + i);
                }
                break;
            }
        }
    }

    return false;
}
