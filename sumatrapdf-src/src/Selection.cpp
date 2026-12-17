/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/Pixmap.h"
#include <uiautomationcore.h>
#include "base/Dpi.h"
#include "base/ScopedWin.h"
#include "base/Win.h"

#include "wingui/UIModels.h"

#include "Settings.h"
#include "DocController.h"
#include "EngineBase.h"
#include "GlobalPrefs.h"
#include "ChmModel.h"
#include "MarkdownModel.h"
#include "DisplayModel.h"
#include "TextSelection.h"
#include "Notifications.h"
#include "SumatraConfig.h"
#include "SumatraPDF.h"
#include "Canvas.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "Selection.h"
#include "SelectionToolbar.h"
#include "Commands.h"
#include "SelectTextKeyboard.h"
#include "Toolbar.h"
#include "AutoScroll.h"
#include "Translations.h"
#include "uia/Provider.h"

SelectionOnPage::SelectionOnPage(int pageNo, const RectF* const rect) {
    this->pageNo = pageNo;
    if (rect) {
        this->rect = *rect;
    } else {
        this->rect = RectF();
    }
}

Rect SelectionOnPage::GetRect(DisplayModel* dm) const {
    // if the page is not visible, we return an empty rectangle
    // NOTE: trim offset is applied centrally in CvtToScreen, not here
    RectF adjustedRect = rect;
    // pageNo is PHYSICAL (comes from TextSel); map to the virtual page that
    // owns this rect (left/right column) before CvtToScreen (which is virtual
    // and column-aware). Non-v2: identity.
    int virtualPageNo = dm->PhysicalToVirtualForRect(pageNo, adjustedRect, &adjustedRect);
    PageInfo* pageInfo = dm->GetPageInfo(virtualPageNo);
    if (!pageInfo || pageInfo->visibleRatio <= 0.0) {
        return Rect();
    }
    return dm->CvtToScreen(virtualPageNo, adjustedRect);
}

Vec<SelectionOnPage>* SelectionOnPage::FromRectangle(DisplayModel* dm, Rect rect) {
    Vec<SelectionOnPage>* sel = new Vec<SelectionOnPage>();

    for (int pageNo = dm->PageCount(); pageNo >= 1; --pageNo) {
        PageInfo* pi = dm->GetPageInfo(pageNo);
        ReportIf(!(!pi || 0.0 == pi->visibleRatio || pi->isShown));
        if (!pi || !pi->isShown) {
            continue;
        }

        Rect intersect = rect.Intersect(pi->pageOnScreen);
        if (intersect.IsEmpty()) {
            continue;
        }

        /* selection intersects with a page <pageNo> on the screen */
        RectF isectD = dm->CvtFromScreen(intersect, pageNo);
        // pageNo here is VIRTUAL (we iterated PageCount()=VirtualPageCount under TC2).
        // Engine-bound callers (FlashcardCreateHighlightAnnot, MakeAnnotationsFromSelection,
        // GetTextInRegion, PhysicalToVirtualForRect) all expect PHYSICAL pageNo — convert
        // here so SelectionOnPage.pageNo is physical regardless of how the selection was made.
        sel->Append(SelectionOnPage(dm->VirtualToPhysical(pageNo), &isectD));
    }
    VecReverse(*sel);

    if (len(*sel) == 0) {
        delete sel;
        return nullptr;
    }
    return sel;
}

Vec<SelectionOnPage>* SelectionOnPage::FromTextSelect(TextSel* textSel) {
    Vec<SelectionOnPage>* sel = new Vec<SelectionOnPage>();
    VecReserve(*sel, textSel->len);

    for (int i = textSel->len - 1; i >= 0; i--) {
        RectF rect = ToRectF(textSel->rects[i]);
        sel->Append(SelectionOnPage(textSel->pages[i], &rect));
    }
    VecReverse(*sel);

    if (len(*sel) == 0) {
        delete sel;
        return nullptr;
    }
    return sel;
}

void DeleteOldSelectionInfo(MainWindow* win, bool alsoTextSel) {
    HideSelectionToolbar(win);
    win->selection.showSelection = false;
    win->selection.selectionMeasure = SizeF();
    win->selection.selectionDragEdge = SelectionDragEdge::None;
    win->selection.rectSelection = false;
    WindowTab* tab = win->CurrentTab();
    if (!tab) {
        return;
    }

    delete tab->selectionOnPage;
    tab->selectionOnPage = nullptr;
    if (alsoTextSel && tab->AsFixed()) {
        tab->AsFixed()->textSelection->Reset();
    }
    // an Alt+drag parks the previous regions in altAccum before clearing the
    // live selection — don't wipe the accumulation mid-drag
    if (!win->selection.altSelecting) {
        delete win->selection.altAccum;
        win->selection.altAccum = nullptr;
    }
    // Ctrl+Alt rectangle accumulation persists across selections until the user
    // creates a flashcard with 's' (CmdFlashcardAdd clears it explicitly) or
    // starts a new plain selection (OnSelectionStart clears it explicitly).
    // Do NOT clear it here — callers that need to clear it do so explicitly.
}

// Rectangular (Ctrl+drag) selection: move/resize after it exists.
bool IsRectangularSelection(MainWindow* win) {
    if (!win || !win->selection.showSelection) {
        return false;
    }
    WindowTab* tab = win->CurrentTab();
    if (!tab || !tab->selectionOnPage || len(*tab->selectionOnPage) == 0) {
        return false;
    }
    DisplayModel* dm = tab->AsFixed();
    if (!dm || !dm->textSelection) {
        return false;
    }
    // Ctrl+Alt rectangle accumulation is NOT a single rectangular selection
    // (it is multiple separate rectangles). Return false so the per-rect
    // paint path is used instead of the union path.
    if (win->selection.ctrlAltAccum && len(*win->selection.ctrlAltAccum) > 0) {
        return false;
    }
    // explicit rectSelection flag wins: a genuine Ctrl+drag selection is
    // rectangular even if stale text-selection glyphs remain in the model.
    // A real text selection has rectSelection == false and result.len > 0.
    return win->selection.rectSelection || dm->textSelection->result.len == 0;
}

Rect GetRectangularSelectionScreenRect(MainWindow* win) {
    Rect bounds;
    if (!IsRectangularSelection(win)) {
        return bounds;
    }
    DisplayModel* dm = win->AsFixed();
    bool first = true;
    for (SelectionOnPage& sel : *win->CurrentTab()->selectionOnPage) {
        Rect r = sel.GetRect(dm);
        if (r.IsEmpty()) {
            continue;
        }
        if (first) {
            bounds = r;
            first = false;
        } else {
            bounds = bounds.Union(r);
        }
    }
    return bounds;
}

static Rect NormalizeScreenRect(Rect r) {
    if (r.dx < 0) {
        r.x += r.dx;
        r.dx = -r.dx;
    }
    if (r.dy < 0) {
        r.y += r.dy;
        r.dy = -r.dy;
    }
    return r;
}

// Apply edge/corner/move drag to an original normalized rect (screen coords).
static Rect ApplySelectionEdgeDrag(Rect orig, SelectionDragEdge edge, int dx, int dy) {
    int x = orig.x;
    int y = orig.y;
    int w = orig.dx;
    int h = orig.dy;

    if (edge == SelectionDragEdge::Move) {
        return Rect(x + dx, y + dy, w, h);
    }

    if (edge == SelectionDragEdge::Left || edge == SelectionDragEdge::TopLeft ||
        edge == SelectionDragEdge::BottomLeft) {
        x = orig.x + dx;
        w = orig.dx - dx;
    }
    if (edge == SelectionDragEdge::Right || edge == SelectionDragEdge::TopRight ||
        edge == SelectionDragEdge::BottomRight) {
        w = orig.dx + dx;
    }
    if (edge == SelectionDragEdge::Top || edge == SelectionDragEdge::TopLeft || edge == SelectionDragEdge::TopRight) {
        y = orig.y + dy;
        h = orig.dy - dy;
    }
    if (edge == SelectionDragEdge::Bottom || edge == SelectionDragEdge::BottomLeft ||
        edge == SelectionDragEdge::BottomRight) {
        h = orig.dy + dy;
    }

    // minimum 1px (same idea as crop dialog)
    if (w < 1) {
        w = 1;
        if (edge == SelectionDragEdge::Left || edge == SelectionDragEdge::TopLeft ||
            edge == SelectionDragEdge::BottomLeft) {
            x = orig.x + orig.dx - 1;
        } else {
            x = orig.x;
        }
    }
    if (h < 1) {
        h = 1;
        if (edge == SelectionDragEdge::Top || edge == SelectionDragEdge::TopLeft ||
            edge == SelectionDragEdge::TopRight) {
            y = orig.y + orig.dy - 1;
        } else {
            y = orig.y;
        }
    }
    return Rect(x, y, w, h);
}

SelectionDragEdge HitTestRectangularSelection(MainWindow* win, int mx, int my) {
    if (!IsRectangularSelection(win)) {
        return SelectionDragEdge::None;
    }
    Rect r = GetRectangularSelectionScreenRect(win);
    if (r.IsEmpty()) {
        return SelectionDragEdge::None;
    }
    int t = DpiScale(win->hwndCanvas, 6);
    int left = r.x;
    int right = r.x + r.dx;
    int top = r.y;
    int bottom = r.y + r.dy;

    bool onLeft = (mx >= left - t && mx <= left + t);
    bool onRight = (mx >= right - t && mx <= right + t);
    bool onTop = (my >= top - t && my <= top + t);
    bool onBottom = (my >= bottom - t && my <= bottom + t);
    bool inVertRange = (my >= top - t && my <= bottom + t);
    bool inHorzRange = (mx >= left - t && mx <= right + t);

    if (onLeft && onTop) {
        return SelectionDragEdge::TopLeft;
    }
    if (onRight && onTop) {
        return SelectionDragEdge::TopRight;
    }
    if (onLeft && onBottom) {
        return SelectionDragEdge::BottomLeft;
    }
    if (onRight && onBottom) {
        return SelectionDragEdge::BottomRight;
    }
    if (onLeft && inVertRange) {
        return SelectionDragEdge::Left;
    }
    if (onRight && inVertRange) {
        return SelectionDragEdge::Right;
    }
    if (onTop && inHorzRange) {
        return SelectionDragEdge::Top;
    }
    if (onBottom && inHorzRange) {
        return SelectionDragEdge::Bottom;
    }
    if (mx > left + t && mx < right - t && my > top + t && my < bottom - t) {
        return SelectionDragEdge::Move;
    }
    return SelectionDragEdge::None;
}

LPWSTR CursorIdForSelectionEdge(SelectionDragEdge edge) {
    switch (edge) {
        case SelectionDragEdge::Left:
        case SelectionDragEdge::Right:
            return IDC_SIZEWE;
        case SelectionDragEdge::Top:
        case SelectionDragEdge::Bottom:
            return IDC_SIZENS;
        case SelectionDragEdge::TopLeft:
        case SelectionDragEdge::BottomRight:
            return IDC_SIZENWSE;
        case SelectionDragEdge::TopRight:
        case SelectionDragEdge::BottomLeft:
            return IDC_SIZENESW;
        case SelectionDragEdge::Move:
            return IDC_SIZEALL;
        default:
            return IDC_ARROW;
    }
}

bool StartRectangularSelectionEdit(MainWindow* win, int x, int y, SelectionDragEdge edge) {
    if (!win || edge == SelectionDragEdge::None || !IsRectangularSelection(win)) {
        return false;
    }
    Rect bounds = GetRectangularSelectionScreenRect(win);
    if (bounds.IsEmpty()) {
        return false;
    }
    win->selection.selectionDragEdge = edge;
    win->selection.selectionEditOrig = NormalizeScreenRect(bounds);
    win->selection.selectionRect = win->selection.selectionEditOrig;
    win->dragStart = Point(x, y);
    win->dragStartPending = true;
    win->selection.showSelection = true;
    win->selection.selectingByWord = false;
    win->mouseAction = MouseAction::Selecting;
    win->linkOnLastButtonDown = nullptr;
    win->textDragPending = false;
    win->imageDragPending = false;
    SetCapture(win->hwndCanvas);
    SetTimer(win->hwndCanvas, SMOOTHSCROLL_TIMER_ID, SMOOTHSCROLL_DELAY_IN_MS, nullptr);
    ScheduleRepaint(win, 0);
    return true;
}

void UpdateRectangularSelectionEdit(MainWindow* win, int x, int y) {
    if (!win || win->selection.selectionDragEdge == SelectionDragEdge::None) {
        return;
    }
    int dx = x - win->dragStart.x;
    int dy = y - win->dragStart.y;
    win->selection.selectionRect =
        ApplySelectionEdgeDrag(win->selection.selectionEditOrig, win->selection.selectionDragEdge, dx, dy);
    win->selection.selectionMeasure =
        win->AsFixed() ? win->AsFixed()->CvtFromScreen(win->selection.selectionRect).Size() : SizeF();
}

void PaintTransparentRectangles(HDC hdc, Rect screenRc, Vec<Rect>& rects, COLORREF selectionColor, u8 alpha, int pad,
                                bool drawBorder, bool forceSharpBorder) {
    // create path from rectangles
    Gdiplus::GraphicsPath path(Gdiplus::FillModeWinding);
    screenRc.Inflate(pad, pad);
    int nonEmpty = 0;
    Rect lastRc;
    for (int i = 0; i < len(rects); i++) {
        Rect rc = rects[i];
        if (pad > 0) {
            rc.Inflate(pad, pad);
        }
        rc = rc.Intersect(screenRc);
        if (!rc.IsEmpty()) {
            path.AddRectangle(ToGdipRect(rc));
            nonEmpty++;
            lastRc = rc;
        }
    }

    Gdiplus::Graphics gs(hdc);
    u8 r, g, b;
    UnpackColor(selectionColor, r, g, b);
    Gdiplus::Color c(alpha, r, g, b);
    Gdiplus::SolidBrush tmpBrush(c);
    gs.FillPath(&tmpBrush, &path);
    if (drawBorder && pad > 0) {
        // black outline around the filled region (only the selection asks for this;
        // find-match and read-aloud highlights stay borderless)
        // path.Outline() converts the path to a stroked approximation whose edges are
        // curves — that rounds the corners. For a rectangular selection (Ctrl+drag)
        // or when forceSharpBorder is set, draw a sharp rectangle border instead;
        // keep the curved union outline for multi-rect text selections.
        if (forceSharpBorder || nonEmpty == 1) {
            Gdiplus::Pen tmpPen(Gdiplus::Color(alpha, 0, 0, 0), (float)pad);
            gs.DrawRectangle(&tmpPen, ToGdipRect(lastRc));
        } else {
            path.Outline(nullptr, 0.2f);
            Gdiplus::Pen tmpPen(Gdiplus::Color(alpha, 0, 0, 0), (float)pad);
            gs.DrawPath(&tmpPen, &path);
        }
    }
}

// Touch selection handles: a dot under each end of the selection, big enough
// to grab with a fingertip. kTouchSelHandleDip is the dot's diameter; the
// touchable area around it is padded so a slightly-off tap still lands.
constexpr int kTouchSelHandleDip = 14;
constexpr int kTouchSelHandleHitPadDip = 10;

bool GetTouchSelHandleRects(MainWindow* win, Rect& startOut, Rect& endOut) {
    DisplayModel* dm = win->AsFixed();
    WindowTab* tab = win->CurrentTab();
    if (!dm || !tab || !tab->selectionOnPage) {
        return false;
    }
    Vec<SelectionOnPage>& sel = *tab->selectionOnPage;
    int n = len(sel);
    if (n == 0) {
        return false;
    }
    // the selection runs first rect -> last rect, so the handles belong under
    // the bottom-left of the first and the bottom-right of the last
    Rect first = sel[0].GetRect(dm);
    Rect last = sel[n - 1].GetRect(dm);
    int dxy = DpiScale(win->hwndCanvas, kTouchSelHandleDip);
    int r = dxy / 2;
    startOut = Rect(first.x - r, first.y + first.dy, dxy, dxy);
    endOut = Rect(last.x + last.dx - r, last.y + last.dy, dxy, dxy);
    return true;
}

TouchSelHandle HitTestTouchSelHandle(MainWindow* win, int x, int y) {
    if (!win->selection.touchSelHandles) {
        return TouchSelHandle::None;
    }
    Rect start, end;
    if (!GetTouchSelHandleRects(win, start, end)) {
        return TouchSelHandle::None;
    }
    int pad = DpiScale(win->hwndCanvas, kTouchSelHandleHitPadDip);
    start.Inflate(pad, pad);
    end.Inflate(pad, pad);
    Point pt(x, y);
    // the end handle wins a tie: it's the one a reader adjusts most
    if (end.Contains(pt)) {
        return TouchSelHandle::End;
    }
    if (start.Contains(pt)) {
        return TouchSelHandle::Start;
    }
    return TouchSelHandle::None;
}

void HideTouchSelHandles(MainWindow* win) {
    if (!win->selection.touchSelHandles) {
        return;
    }
    win->selection.touchSelHandles = false;
    win->selection.touchSelDragging = TouchSelHandle::None;
    ScheduleRepaint(win, 0);
}

static void PaintTouchSelHandles(MainWindow* win, HDC hdc) {
    Rect start, end;
    if (!win->selection.touchSelHandles || !GetTouchSelHandleRects(win, start, end)) {
        return;
    }
    ParsedColor* parsedCol = GetPrefsColor(gGlobalPrefs->fixedPageUI.selectionColor);
    COLORREF col = parsedCol->col;
    AutoDeleteBrush brush(CreateSolidBrush(col));
    AutoDeletePen pen(CreatePen(PS_SOLID, DpiScale(win->hwndCanvas, 1), col));
    ScopedSelectObject restoreBrush(hdc, brush);
    ScopedSelectObject restorePen(hdc, pen);
    for (const Rect& r : {start, end}) {
        Ellipse(hdc, r.x, r.y, r.x + r.dx, r.y + r.dy);
    }
}

void PaintSelection(MainWindow* win, HDC hdc) {
    ReportIf(!win->AsFixed());

    Vec<Rect> rects;
    bool paintingAccum = false;
    bool isRectSel = false;
    // isAccum is true when the rectangles being painted come from the
    // Ctrl+Alt rectangle accumulation (multiple separate rectangles, not a
    // single union rect). This is true both when painting directly from
    // ctrlAltAccum (paintingAccum) AND when painting from selectionOnPage that
    // was rebuilt from the accumulation after a drag completes.
    bool isAccum = win->selection.ctrlAltAccum && len(*win->selection.ctrlAltAccum) > 0;

    if (win->mouseAction == MouseAction::Selecting) {
        // during rectangle selection
        Rect selRect = win->selection.selectionRect;
        if (selRect.dx < 0) {
            selRect.x += selRect.dx;
            selRect.dx *= -1;
        }
        if (selRect.dy < 0) {
            selRect.y += selRect.dy;
            selRect.dy *= -1;
        }

        rects.Append(selRect);
        isRectSel = true;
    } else {
        // during text selection or after selection is done
        if (MouseAction::SelectingText == win->mouseAction) {
            // double/triple-click set the glyph range immediately; only extend
            // on repaint when the pointer has actually moved (issue #5712).
            int endX = win->selection.selectionRect.x + win->selection.selectionRect.dx;
            int endY = win->selection.selectionRect.y + win->selection.selectionRect.dy;
            bool dragged = IsDragDistance(win->selection.selectionRect.x, endX, win->selection.selectionRect.y, endY);
            UpdateTextSelection(win, dragged);
            if (!win->CurrentTab()->selectionOnPage) {
                // prevent the selection from disappearing while the
                // user is still at it (OnSelectionStop removes it
                // if it is still empty at the end)
                win->CurrentTab()->selectionOnPage = new Vec<SelectionOnPage>();
                win->selection.showSelection = true;
            }
        }

        ReportDebugIf(!win->CurrentTab()->selectionOnPage);
        // Paint from selectionOnPage if it exists; otherwise, if there's a
        // Ctrl+Alt rectangle accumulation, paint that so the user sees the
        // accumulated rectangles while not actively dragging.
        Vec<SelectionOnPage>* source = win->CurrentTab()->selectionOnPage;
        if (!source && win->selection.ctrlAltAccum && len(*win->selection.ctrlAltAccum) > 0) {
            source = win->selection.ctrlAltAccum;
            paintingAccum = true;
        }
        if (!source) {
            return;
        }

        // For a rectangular selection (Ctrl+drag), the selectionOnPage contains
        // one entry per intersected page. But the drawn rectangle is a SINGLE
        // rect in screen coords. Use GetRectangularSelectionScreenRect to get
        // the union (the drawn rectangle) so the border is drawn once around
        // the whole thing, not once per page. For text selection and accumulation,
        // keep the per-page rects (text selection may be disjoint; accumulation
        // is multiple rectangles).
        if (IsRectangularSelection(win)) {
            Rect drawnRect = GetRectangularSelectionScreenRect(win);
            if (!drawnRect.IsEmpty()) {
                rects.Append(drawnRect);
                isRectSel = true;
            }
        } else {
            for (SelectionOnPage& sel : *source) {
                rects.Append(sel.GetRect(win->AsFixed()));
            }
        }

        // When painting the accumulation, it's a rectangular selection (sharp borders)
        if (paintingAccum || isAccum) {
            win->selection.showSelection = true;
        }
    }

    ParsedColor* parsedCol = GetPrefsColor(gGlobalPrefs->fixedPageUI.selectionColor);
    // honor the alpha channel of SelectionColor (#aarrggbb): a smaller alpha makes
    // the overlay more transparent so the selected text stays crisp (issue #3209).
    // Fall back to the historical default when no alpha is given (e.g. #rrggbb).
    u8 alpha = GetAlpha(parsedCol->col);
    if (alpha == 0) {
        alpha = kSelectionDefaultAlpha;
    }
    // Accumulated rectangles (Ctrl+Alt drag) are individual rectangles that
    // should have sharp borders, not the soft text-selection border.
    bool forceSharpBorder = isRectSel || isAccum;
    PaintTransparentRectangles(hdc, win->canvasRc, rects, parsedCol->col, alpha, 2, /*drawBorder*/ true,
                               forceSharpBorder);
    PaintTouchSelHandles(win, hdc);
}

void UpdateTextSelection(MainWindow* win, bool select) {
    if (!win->AsFixed()) {
        return;
    }

    // logf("UpdateTextSelection: select: %d\n", (int)select);
    DisplayModel* dm = win->AsFixed();
    if (select) {
        // followup-25 item 5: the drag-extent point gets the SAME anchor-frozen band offset as
        // the anchor — selectionRect.x/y stays the anchor for the whole drag, so a drag that
        // crossed the line extends in preview space and never mixes two viewports. 0 when no
        // band is painted (autoroller off / row below the line): behavior unchanged.
        const Point brRaw = win->selection.selectionRect.BR();
        const int bandOffsetY = AutorollerBandOffsetY(win, win->selection.selectionRect.y);
        const Point br{brRaw.x, brRaw.y + bandOffsetY};
        int pageNo = dm->GetPageNoByPoint(br);
        if (win->ctrl->ValidPageNo(pageNo)) {
            PointF pt = dm->CvtFromScreen(br, pageNo);
            // textSelection is engine-bound: pass the PHYSICAL pageNo
            int physPageNo = dm->VirtualToPhysical(pageNo);
            if (win->selection.selectingByWord) {
                // double-click-drag: extend a whole word at a time (issue #4761)
                dm->textSelection->SelectWordsUpTo(physPageNo, pt.x, pt.y);
            } else {
                dm->textSelection->SelectUpTo(physPageNo, pt.x, pt.y);
            }
        }
    }

    DeleteOldSelectionInfo(win);
    win->CurrentTab()->selectionOnPage = SelectionOnPage::FromTextSelect(&dm->textSelection->result);
    // Alt-additive drag: merge the accumulated regions into the live
    // selection so all disjoint regions render together (and S groups them
    // into one flashcard). altAccum stays alive until the drag ends.
    if (win->selection.altSelecting && win->selection.altAccum) {
        Vec<SelectionOnPage>* merged = win->CurrentTab()->selectionOnPage;
        if (!merged) {
            merged = new Vec<SelectionOnPage>();
            win->CurrentTab()->selectionOnPage = merged;
        }
        for (auto& accum : *win->selection.altAccum) {
            merged->Append(accum);
        }
        logf("UpdateTextSelection: alt merge: %d accumulated entries -> %d total\n", len(*win->selection.altAccum),
             len(*merged));
    }
    win->selection.showSelection = win->CurrentTab()->selectionOnPage != nullptr;

    if (win->uiaProvider) {
        win->uiaProvider->OnSelectionChanged();
    }
}

// isTextSelectionOut is set to true if this is text-only selection (as opposed to
// rectangular selection)
TempStr GetSelectedTextTemp(WindowTab* tab, Str lineSep, bool& isTextOnlySelectionOut) {
    if (!tab || !tab->selectionOnPage) {
        return {};
    }
    if (len(*tab->selectionOnPage) == 0) {
        return {};
    }
    DisplayModel* dm = tab->AsFixed();
    ReportIf(!dm);
    if (!dm) {
        return {};
    }
    if (dm->GetEngine()->IsImageCollection()) {
        return {};
    }

    isTextOnlySelectionOut = dm->textSelection->result.len > 0;
    if (isTextOnlySelectionOut) {
        Str s = dm->textSelection->ExtractText(lineSep);
        TempStr res = str::DupTemp(s);
        str::Free(s);
        return res;
    }
    StrVec selections;
    for (SelectionOnPage& sel : *tab->selectionOnPage) {
        // selection may reference pages that no longer exist after a reload
        if (!dm->ValidPageNo(sel.pageNo)) {
            continue;
        }
        Str text = dm->GetTextInRegion(sel.pageNo, sel.rect);
        if (text) {
            selections.Append(text);
        }
    }
    if (len(selections) == 0) {
        return {};
    }
    TempStr s = JoinTemp(&selections, lineSep);
    return s;
}

void CopySelectionToClipboard(MainWindow* win) {
    WindowTab* tab = win->CurrentTab();
    ReportIf(len(*tab->selectionOnPage) == 0 && win->mouseAction != MouseAction::SelectingText);

    if (!OpenClipboardForUpdate()) {
        return;
    }
    AutoCall closeClipboard(CloseClipboardAfterUpdate);

    DisplayModel* dm = win->AsFixed();
    TempStr selText = nullptr;
    bool isTextOnlySelectionOut = false;
    if (!gDisableDocumentRestrictions && (dm && !dm->GetEngine()->AllowsCopyingText())) {
        NotificationCreateArgs args;
        args.hwndParent = win->hwndCanvas;
        args.msg = _TRA("Copying text was denied (copying as image only)");
        ShowNotification(args);
    } else {
        selText = GetSelectedTextTemp(tab, "\r\n", isTextOnlySelectionOut);
    }

    if (len(selText) > 0) {
        AppendTextToClipboard(selText);
    }

    if (isTextOnlySelectionOut) {
        // don't also copy the first line of a text selection as an image
        return;
    }

    if (!dm || !tab->selectionOnPage || len(*tab->selectionOnPage) == 0) {
        return;
    }
    /* also copy a screenshot of the current selection to the clipboard */
    SelectionOnPage* selOnPage = &(*tab->selectionOnPage)[0];
    if (!dm->ValidPageNo(selOnPage->pageNo)) {
        return;
    }
    float zoom = dm->GetZoomReal(selOnPage->pageNo);
    int rotation = dm->GetRotation();
    RenderPageArgs args(selOnPage->pageNo, zoom, rotation, &selOnPage->rect, RenderTarget::Export);
    Pixmap* bmp = dm->GetEngine()->RenderPage(args);
    if (!bmp) {
        logf("CopySelectionToClipboard: RenderPage(page %d) failed\n", selOnPage->pageNo);
        return;
    }
    // EngineImages (image files, cbz/cbr) renders sub-rects through GDI+ and
    // returns a malloc-backed Pixmap with no DIB section, so bmp->hbmp is null.
    // RenderedBitmapFromPixmap() makes one when needed (and consumes bmp).
    RenderedBitmap* rbmp = RenderedBitmapFromPixmap(bmp);
    if (!rbmp) {
        logf("CopySelectionToClipboard: RenderedBitmapFromPixmap() failed\n");
        return;
    }
    if (!CopyImageToClipboard(rbmp->GetBitmap(), true)) {
        logf("CopySelectionToClipboard: CopyImageToClipboard() failed\n");
    }
    delete rbmp;
}

void OnSelectAll(MainWindow* win, bool textOnly) {
    if (!HasPermission(Perm::CopySelection)) {
        return;
    }

    if (HwndIsFocused(win->hwndFindEdit) || HwndIsFocused(win->hwndPageEdit)) {
        EditSelectAll(GetFocus());
        return;
    }

    if (win->AsChm()) {
        win->AsChm()->SelectAll();
    } else if (win->AsMarkdown()) {
        win->AsMarkdown()->SelectAll();
        return;
    }
    if (!win->AsFixed()) {
        return;
    }

    DisplayModel* dm = win->AsFixed();
    if (textOnly) {
        int pageNo;
        for (pageNo = 1; !dm->PageShown(pageNo); pageNo++) {
            ;
        }
        dm->textSelection->StartAt(dm->VirtualToPhysical(pageNo), 0);
        for (pageNo = win->ctrl->PageCount(); !dm->PageShown(pageNo); pageNo--) {
            ;
        }
        dm->textSelection->SelectUpTo(dm->VirtualToPhysical(pageNo), -1);
        win->selection.selectionRect = Rect::FromXY(INT_MIN / 2, INT_MIN / 2, INT_MAX, INT_MAX);
        UpdateTextSelection(win);
    } else {
        DeleteOldSelectionInfo(win, true);
        win->selection.selectionRect = Rect::FromXY(INT_MIN / 2, INT_MIN / 2, INT_MAX, INT_MAX);
        win->CurrentTab()->selectionOnPage = SelectionOnPage::FromRectangle(dm, win->selection.selectionRect);
    }

    win->selection.showSelection = win->CurrentTab()->selectionOnPage != nullptr;
    ScheduleRepaint(win, 0);
}

#define SELECT_AUTOSCROLL_AREA_WIDTH DpiScale(win->hwndFrame, 15)
#define SELECT_AUTOSCROLL_STEP_LENGTH DpiScale(win->hwndFrame, 10)

bool NeedsSelectionEdgeAutoscroll(MainWindow* win, int x, int y) {
    return x < SELECT_AUTOSCROLL_AREA_WIDTH || x > win->canvasRc.dx - SELECT_AUTOSCROLL_AREA_WIDTH ||
           y < SELECT_AUTOSCROLL_AREA_WIDTH || y > win->canvasRc.dy - SELECT_AUTOSCROLL_AREA_WIDTH;
}

// Horizontal auto-scroll while selecting text exists to reveal text the
// selection has reached. Once the selected text's leading edge is on screen
// there is nothing left to reveal, and scrolling on just pans the page out from
// under the user: at high zoom the cursor sits in the right margin long before
// the line ends, so the view runs away while the selection stays put (#5497).
// Vertical auto-scroll is untouched - there the next line really is off screen.
// Returns how much of `dx` is still needed, 0 once the selection is visible.
static int LimitTextSelectionAutoscrollDx(MainWindow* win, int dx) {
    DisplayModel* dm = win->AsFixed();
    if (!dm || !dm->textSelection) {
        return dx;
    }
    TextSel* sel = &dm->textSelection->result;
    if (sel->len == 0 || !sel->pages || !sel->rects) {
        return dx;
    }
    int selLeft = INT_MAX;
    int selRight = INT_MIN;
    for (int i = 0; i < sel->len; i++) {
        int pageNo = sel->pages[i]; // physical
        RectF vrect;
        int virtualPageNo = dm->PhysicalToVirtualForRect(pageNo, ToRectF(sel->rects[i]), &vrect);
        if (!dm->PageVisible(virtualPageNo)) {
            continue;
        }
        Rect rc = dm->CvtToScreen(virtualPageNo, vrect);
        selLeft = std::min(selLeft, rc.x);
        selRight = std::max(selRight, rc.x + rc.dx);
    }
    if (selLeft > selRight) {
        return dx; // nothing selected on a visible page
    }
    int margin = SELECT_AUTOSCROLL_AREA_WIDTH;
    if (dx > 0) {
        int needed = selRight - (win->canvasRc.dx - margin);
        return limitValue(needed, 0, dx);
    }
    int needed = selLeft - margin;
    return limitValue(needed, dx, 0);
}

void OnSelectionEdgeAutoscroll(MainWindow* win, int x, int y) {
    int dx = 0, dy = 0;

    if (x < SELECT_AUTOSCROLL_AREA_WIDTH) {
        dx = -SELECT_AUTOSCROLL_STEP_LENGTH;
    } else if (x > win->canvasRc.dx - SELECT_AUTOSCROLL_AREA_WIDTH) {
        dx = SELECT_AUTOSCROLL_STEP_LENGTH;
    }
    if (y < SELECT_AUTOSCROLL_AREA_WIDTH) {
        dy = -SELECT_AUTOSCROLL_STEP_LENGTH;
    } else if (y > win->canvasRc.dy - SELECT_AUTOSCROLL_AREA_WIDTH) {
        dy = SELECT_AUTOSCROLL_STEP_LENGTH;
    }

    ReportIf(NeedsSelectionEdgeAutoscroll(win, x, y) != (dx != 0 || dy != 0));
    // after the assert: clamping can legitimately leave dx at 0 while the
    // cursor is still in the auto-scroll strip
    if (dx != 0 && MouseAction::SelectingText == win->mouseAction) {
        dx = LimitTextSelectionAutoscrollDx(win, dx);
    }
    if (dx != 0 || dy != 0) {
        ReportIf(!win->AsFixed());
        DisplayModel* dm = win->AsFixed();
        Point oldOffset = dm->GetViewPort().TL();
        win->MoveDocBy(dx, dy);

        dx = dm->GetViewPort().x - oldOffset.x;
        dy = dm->GetViewPort().y - oldOffset.y;
        if (win->selection.selectionDragEdge != SelectionDragEdge::None) {
            // move/resize: keep the selection fixed on the document as the view pans
            win->selection.selectionEditOrig.x -= dx;
            win->selection.selectionEditOrig.y -= dy;
            win->dragStart.x -= dx;
            win->dragStart.y -= dy;
            win->selection.selectionRect.x -= dx;
            win->selection.selectionRect.y -= dy;
        } else {
            // new selection: keep the start corner fixed on the document
            win->selection.selectionRect.x -= dx;
            win->selection.selectionRect.y -= dy;
            win->selection.selectionRect.dx += dx;
            win->selection.selectionRect.dy += dy;
        }
    }
}

void OnSelectionStart(MainWindow* win, int x, int y, WPARAM key) {
    ReportIf(!win->AsFixed());
    bool isShift = IsShiftPressed();
    bool isCtrl = IsCtrlPressed();
    // Alt+drag: ADDITIVE text selection — the regions selected before are
    // kept and merged with the new drag (multiple disjoint selections, e.g.
    // to group into one flashcard with S). Alt alone: Ctrl still forces the
    // rectangular selection. Physical Alt via GetKeyState; the MK_ALT wParam
    // bit mirrors Canvas.cpp and enables synthetic (test) input.
    bool isAlt = (IsAltPressed() || (LOWORD(key) & MK_ALT)) && !isCtrl;
    // Ctrl+Alt+drag: rectangle accumulation (image occlusion). Each drag adds
    // a drawn rectangle to the accumulation list. Ctrl+Alt forces rectangular
    // selection like Ctrl alone. Mutually exclusive with Alt-only text accumulation.
    bool isCtrlAlt = (IsAltPressed() || (LOWORD(key) & MK_ALT)) && isCtrl && !isShift;
    logf("OnSelectionStart: alt=%d ctrlAlt=%d at (%d,%d)\n", (int)isAlt, (int)isCtrlAlt, x, y);
    win->selection.altSelecting = isAlt;
    win->selection.ctrlAltSelecting = isCtrlAlt;
    if (isAlt) {
        // park the current selection entries before the wipe below frees
        // them; each drag update merges them back into selectionOnPage
        WindowTab* tabAlt = win->CurrentTab();
        delete win->selection.altAccum; // drop any stale accumulation
        win->selection.altAccum = tabAlt ? tabAlt->selectionOnPage : nullptr;
        if (tabAlt) {
            tabAlt->selectionOnPage = nullptr;
        }
        // Alt and Ctrl+Alt are mutually exclusive: clear any rectangle accumulation
        delete win->selection.ctrlAltAccum;
        win->selection.ctrlAltAccum = nullptr;
    }
    if (isCtrlAlt) {
        // Keep existing ctrlAltAccum (if any) — each drag ADDS to it.
        // Do NOT clear it here. Just ensure we're in accumulation mode.
    }
    // Plain selection (no Alt, no Ctrl+Alt): clear any rectangle accumulation
    if (!isAlt && !isCtrlAlt) {
        delete win->selection.ctrlAltAccum;
        win->selection.ctrlAltAccum = nullptr;
    }
    // selecting with the mouse takes over: leave keyboard selection mode so its
    // caret and help bar don't linger over a mouse selection
    StopSelectTextWithKeyboard(win);
    DeleteOldSelectionInfo(win, true);

    win->selection.selectionDragEdge = SelectionDragEdge::None;
    win->selection.selectionRect = Rect(x, y, 0, 0);
    win->selection.showSelection = true;
    win->selection.selectingByWord = false;
    win->mouseAction = MouseAction::Selecting;
    // plain Ctrl+drag (not Ctrl+Alt accumulation, not text) is a rectangular selection
    win->selection.rectSelection = isCtrl && !isShift && !isCtrlAlt;

    // Ctrl+drag (or Ctrl+Alt+drag) forces a rectangular selection
    if (!isCtrl || isShift) {
        DisplayModel* dm = win->AsFixed();
        // followup-25 item 5: a press in the preview band hit-tests the PREVIEW content (the
        // band paints the viewport shifted one cycle step); the offset comes from the ANCHOR
        // row and is reused for every point of the drag (anchor-frozen space — see
        // UpdateTextSelection below). 0 when no band is painted: behavior unchanged.
        const int bandOffsetY = AutorollerBandOffsetY(win, y);
        int pageNo = dm->GetPageNoByPoint(Point(x, y + bandOffsetY));
        if (dm->ValidPageNo(pageNo)) {
            PointF pt = dm->CvtFromScreen(Point(x, y + bandOffsetY), pageNo);
            // textSelection is engine-bound: pass the PHYSICAL pageNo
            dm->textSelection->StartAt(dm->VirtualToPhysical(pageNo), pt.x, pt.y);
            win->mouseAction = MouseAction::SelectingText;
        }
    }

    SetCapture(win->hwndCanvas);
    SetTimer(win->hwndCanvas, SMOOTHSCROLL_TIMER_ID, SMOOTHSCROLL_DELAY_IN_MS, nullptr);
    ScheduleRepaint(win, 0);
}

void OnSelectionStop(MainWindow* win, int x, int y, bool aborted) {
    if (GetCapture() == win->hwndCanvas) {
        ReleaseCapture();
    }
    KillTimer(win->hwndCanvas, SMOOTHSCROLL_TIMER_ID);

    bool editingRect =
        win->selection.selectionDragEdge != SelectionDragEdge::None && win->mouseAction == MouseAction::Selecting;

    // update the text selection before changing the selection.selectionRect
    if (MouseAction::SelectingText == win->mouseAction) {
        // double/triple-click set the glyph range immediately; a tiny mouse jitter
        // while the button is held still updates selection.selectionRect.dx/dy. Only extend
        // the selection on mouse-up when the pointer actually moved (issue #5712).
        bool dragged = IsDragDistance(win->selection.selectionRect.x, x, win->selection.selectionRect.y, y);
        UpdateTextSelection(win, dragged);
    }

    if (editingRect) {
        if (aborted) {
            // click without drag on a handle: keep previous selection
            win->selection.selectionRect = win->selection.selectionEditOrig;
        } else {
            UpdateRectangularSelectionEdit(win, x, y);
            win->selection.selectionRect = NormalizeScreenRect(win->selection.selectionRect);
        }
        delete win->CurrentTab()->selectionOnPage;
        win->CurrentTab()->selectionOnPage =
            SelectionOnPage::FromRectangle(win->AsFixed(), win->selection.selectionRect);
        win->selection.showSelection = win->CurrentTab()->selectionOnPage != nullptr;
        if (win->selection.showSelection) {
            win->selection.selectionMeasure = win->AsFixed()->CvtFromScreen(win->selection.selectionRect).Size();
        } else {
            win->selection.selectionMeasure = SizeF();
        }
        win->selection.selectionDragEdge = SelectionDragEdge::None;
    } else {
        win->selection.selectionRect =
            Rect::FromXY(win->selection.selectionRect.x, win->selection.selectionRect.y, x, y);
        if (aborted || (MouseAction::Selecting == win->mouseAction ? win->selection.selectionRect.IsEmpty()
                                                                   : !win->CurrentTab()->selectionOnPage)) {
            if (win->selection.altSelecting && win->selection.altAccum) {
                // Alt+click without a drag: restore the regions parked at
                // drag start instead of losing the accumulated selection
                delete win->CurrentTab()->selectionOnPage;
                win->CurrentTab()->selectionOnPage = win->selection.altAccum;
                win->selection.altAccum = nullptr;
                win->selection.showSelection = true;
            } else if (win->selection.ctrlAltSelecting && win->selection.ctrlAltAccum) {
                // Ctrl+Alt+click without a drag: keep the accumulation intact
                // (do not clear it). The user can continue adding rectangles.
                // Selection is cleared but accumulation stays.
                DeleteOldSelectionInfo(win, false); // don't wipe ctrlAltAccum
            } else {
                DeleteOldSelectionInfo(win, true);
            }
        } else if (win->mouseAction == MouseAction::Selecting) {
            win->selection.selectionRect = NormalizeScreenRect(win->selection.selectionRect);
            win->CurrentTab()->selectionOnPage =
                SelectionOnPage::FromRectangle(win->AsFixed(), win->selection.selectionRect);
            win->selection.showSelection = win->CurrentTab()->selectionOnPage != nullptr;

            // Ctrl+Alt rectangle accumulation: add the completed rectangle to
            // the accumulation list. The drawn rectangle becomes one entry per
            // page it intersects (like regular rectangular selection).
            if (win->selection.ctrlAltSelecting && win->CurrentTab()->selectionOnPage) {
                if (!win->selection.ctrlAltAccum) {
                    win->selection.ctrlAltAccum = new Vec<SelectionOnPage>();
                }
                for (SelectionOnPage& sel : *win->CurrentTab()->selectionOnPage) {
                    win->selection.ctrlAltAccum->Append(sel);
                }
                // Rebuild live selection from accumulation (so each accumulated
                // rectangle appears exactly once, in order). This replaces the
                // previous selectionOnPage content.
                delete win->CurrentTab()->selectionOnPage;
                win->CurrentTab()->selectionOnPage = new Vec<SelectionOnPage>();
                for (SelectionOnPage& accum : *win->selection.ctrlAltAccum) {
                    win->CurrentTab()->selectionOnPage->Append(accum);
                }
            }
        }
        win->selection.selectionDragEdge = SelectionDragEdge::None;
    }
    win->selection.selectingByWord = false;
    // the additive drag ended: the accumulated regions are already merged
    // into selectionOnPage — release the parking buffer
    win->selection.altSelecting = false;
    delete win->selection.altAccum;
    win->selection.altAccum = nullptr;
    // Ctrl+Alt accumulation persists across drags until user presses 's' or
    // clears it (Esc, click elsewhere without Ctrl+Alt, new plain selection).
    win->selection.ctrlAltSelecting = false;
    // refresh selection-dependent toolbar buttons once, when the selection is
    // finalized, rather than on every repaint while dragging (UpdateTextSelection
    // runs from PaintSelection on each frame, which flickered the toolbar)
    ToolbarUpdateStateForWindow(win, false);
    ScheduleRepaint(win, 0);

    // show the floating selection toolbar for a finished text selection
    // (self-guards: needs a non-empty on-screen text selection)
    if (!aborted || editingRect) {
        ShowSelectionToolbar(win);
    }
}
