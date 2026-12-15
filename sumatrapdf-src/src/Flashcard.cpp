/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/Crypto.h"
#include "base/File.h"
#include "SumatraConfig.h"

extern "C" {
#include <mupdf/pdf.h>
}

#include "Annotation.h"
#include "Settings.h"
#include "GlobalPrefs.h"
#include "DisplayMode.h"
#include "DocController.h"
#include "DocProperties.h"
#include "TreeModel.h"
#include "EngineBase.h"
#include "DisplayModel.h"
#include "EngineMupdf.h"
#include "base/GuessFileType.h"
#include "base/Win.h"
#include "EngineAll.h"
#include "WindowTab.h"
#include "AppTools.h"
#include "ProfileData.h"
#include "Flashcard.h"
#include "SidecarContainer.h"
#include "Commands_Flashcard.h"

// Stable card key: FNV-1a hash of page + quantized bounds. MuPDF can renumber
// annotation objects on save (pdf_to_num is not stable), so we key study state
// by position instead. Bounds are quantized to 0.01 page units so the key does
// not change across zoom levels.
u64 FlashcardKey(int pageNo, const RectF& b) {
    u64 h = 14695981039346656037ULL; // FNV-1a offset basis
    auto mix = [&](u64 v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix((u64)(u32)pageNo);
    mix((u64)(i32)(int)(b.x * 100.0f));
    mix((u64)(i32)(int)(b.y * 100.0f));
    mix((u64)(i32)(int)(b.dx * 100.0f));
    mix((u64)(i32)(int)(b.dy * 100.0f));
    return h;
}

// Prefix every flashcard annotation's author starts with. A cross-page cloze
// appends "#<8 hex>" (the group token) so its per-page annotations are
// re-grouped into one card at load; a single-page card keeps the bare prefix.
static Str FlashcardAuthorPrefix() {
    return StrL("TumatraPDF-Flashcard");
}

// Separator between the optional group token and the star level.
// ASCII pipe '|' — chosen for zero encoding risk (the owner may change it here).
static const Str FLASHCARD_AUTHOR_SEPARATOR = StrL("|");

// Deterministic group token for a cross-page cloze: hash of the FIRST page's
// first mask rect. Never 0 (0 is reserved for "single-page card").
u64 FlashcardGroupToken(int firstPageNo, Vec<RectF>& firstPageRects) {
    RectF r;
    if (len(firstPageRects) > 0) {
        r = firstPageRects[0];
    }
    u64 t = FlashcardKey(firstPageNo, r);
    return t ? t : 1;
}

// Parse the optional "#<hex>" group token that follows the author prefix.
// Returns 0 for a bare prefix (single-page card) or a malformed suffix.
static u32 FlashcardAuthorToken(Str author) {
    int prefixLen = len(FlashcardAuthorPrefix());
    if (len(author) <= prefixLen + 1 || author.s[prefixLen] != '#') {
        return 0;
    }
    u32 v = 0;
    bool any = false;
    for (int i = prefixLen + 1; i < len(author) && i - prefixLen <= 8; i++) {
        char ch = author.s[i];
        int d = -1;
        if (ch >= '0' && ch <= '9') {
            d = ch - '0';
        } else if (ch >= 'a' && ch <= 'f') {
            d = ch - 'a' + 10;
        } else if (ch >= 'A' && ch <= 'F') {
            d = ch - 'A' + 10;
        } else {
            break;
        }
        v = v * 16 + (u32)d;
        any = true;
    }
    if (!any) {
        return 0;
    }
    return v ? v : 1;
}

// Parse the optional "|<digit>" star suffix from the annotation author.
// Returns level 0..3; absent/malformed/out-of-range = 2 (default).
// The separator is ASCII pipe '|' — chosen for zero encoding risk.
// Level 2 is the default and is NOT written (suffix omitted for backward compat).
static int FlashcardAuthorStars(Str author) {
    const int defaultStars = 2;
    // Find the pipe separator after the optional #token
    // The token parser stops at first non-hex (including '|'), so we can
    // safely search for '|' from the end of the token or from prefix.
    int prefixLen = len(FlashcardAuthorPrefix());
    if (len(author) <= prefixLen) {
        return defaultStars;
    }
    // Find the LAST '|' in the string (after any #token)
    int pipeIdx = -1;
    for (int i = len(author) - 1; i >= prefixLen; i--) {
        if (author.s[i] == '|') {
            pipeIdx = i;
            break;
        }
    }
    if (pipeIdx < 0 || pipeIdx + 1 >= len(author)) {
        return defaultStars; // no suffix
    }
    char ch = author.s[pipeIdx + 1];
    if (ch >= '0' && ch <= '3') {
        return ch - '0';
    }
    return defaultStars; // malformed digit
}

// Binary search helper: finds the index of a StateEntry with the given key
// in a SORTED Vec<StateEntry>. Returns the index if found, otherwise -1.
// If not found, *outInsertIdx (if non-null) receives the index where the
// key would be inserted to maintain sorted order.
int FlashcardStateFindIdx(const Vec<FlashcardStudyDoc::StateEntry>& states, u64 key, int* outInsertIdx) {
    int lo = 0;
    int hi = len(states) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        u64 midKey = states[mid].key;
        if (midKey == key) {
            return mid;
        }
        if (midKey < key) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (outInsertIdx) {
        *outInsertIdx = lo;
    }
    return -1;
}

// Iterate all annotations on all pages and extract flashcards.
// Flashcards are Highlight annotations whose author starts with
// "TumatraPDF-Flashcard". A cross-page cloze is stored as one Highlight per
// page sharing an author group token ("...-Flashcard#<hex>"): the pages are
// merged here into ONE card (primary = lowest page, the rest in extraPages).
// Cloze is positional: the highlight quad-points are the mask over existing
// PDF text and the annotation content stays empty (no text duplication).
Vec<Flashcard> FlashcardLoadFromDocument(EngineMupdf* engine) {
    logf("[fc] FlashcardLoadFromDocument - scanning document annotations\n");
    Vec<Flashcard> result;
    if (!engine || !engine->pdfdoc) {
        return result;
    }

    fz_context* ctx = engine->Ctx();
    ScopedRecursiveMutex cs(&engine->docLock);

    // Raw per-annotation tags, collected page by page, then grouped by token.
    struct TaggedAnnot {
        u32 token = 0;
        int annotId = -1;
        int pageNo = -1;
        RectF bounds;
        Vec<RectF> rects;
        int stars = 2; // importance level from author suffix
    };
    Vec<TaggedAnnot> tagged;

    int pageCount = 0;
    fz_try(ctx) {
        pageCount = fz_count_pages(ctx, engine->_doc);
    }
    fz_catch(ctx) {
        fz_report_error(ctx);
        return result;
    }
    for (int pageIdx = 0; pageIdx < pageCount; pageIdx++) {
        // Fast /Annots pre-filter: most pages have no annotations, and
        // fz_load_page (page struct + annot parse) is this scan's dominant
        // cost on big books. Resolving just the page object (borrowed ref,
        // O(1) after mupdf's one-time lazy page-tree pass) and checking its
        // "Annots" entry skips annot-free pages without building an fz_page.
        // The skip continues AFTER fz_catch — never jump out of fz_try (setjmp).
        bool hasAnnots = false;
        fz_try(ctx) {
            pdf_obj* pageObj = pdf_lookup_page_obj(ctx, engine->pdfdoc, pageIdx);
            pdf_obj* annots = pageObj ? pdf_dict_get(ctx, pageObj, PDF_NAME(Annots)) : nullptr;
            hasAnnots = annots != nullptr && (pdf_is_array(ctx, annots) ? pdf_array_len(ctx, annots) > 0 : true);
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
        }
        if (!hasAnnots) {
            continue;
        }

        fz_page* page = nullptr;
        pdf_page* pdfpage = nullptr;
        fz_try(ctx) {
            page = fz_load_page(ctx, engine->_doc, pageIdx);
            if (!page) {
                continue;
            }
            pdfpage = pdf_page_from_fz_page(ctx, page);
            if (!pdfpage) {
                fz_drop_page(ctx, page);
                continue;
            }

            for (pdf_annot* annot = pdf_first_annot(ctx, pdfpage); annot; annot = pdf_next_annot(ctx, annot)) {
                int annotType = pdf_annot_type(ctx, annot);
                if (annotType != PDF_ANNOT_HIGHLIGHT) {
                    continue;
                }

                // Only load annotations authored by our flashcard system
                const char* author = pdf_annot_author(ctx, annot);
                if (!author || !str::StartsWith(Str(author), FlashcardAuthorPrefix())) {
                    continue;
                }
                u32 token = FlashcardAuthorToken(Str(author));
                int stars = FlashcardAuthorStars(Str(author));

                // A single corrupt annotation must not abort the whole scan (an
                // uncaught fz_throw here crashes the app). pdf_annot_rect() must NOT
                // be used: markup annotations are excluded from rect_subtypes and
                // throw "Highlight annotations have no Rect property". pdf_bound_annot()
                // computes the bbox from quad-points and works for all types.
                TaggedAnnot ta;
                ta.token = token;
                ta.pageNo = pageIdx + 1; // 1-based
                ta.stars = stars;
                bool ok = false;
                fz_try(ctx) {
                    ta.annotId = pdf_to_num(ctx, pdf_annot_obj(ctx, annot));
                    fz_rect rect = pdf_bound_annot(ctx, annot);
                    ta.bounds = RectF(PointF(rect.x0, rect.y0), PointF(rect.x1, rect.y1));
                    // Per-quad subrects so a multi-line cloze masks exactly the
                    // highlighted text (not the union bbox). pdf_annot_quad_point
                    // ALREADY applies the page transform (cropbox + rotation) —
                    // same space as pdf_bound_annot. Do NOT transform again: the
                    // former extra pageCtm here double-transformed the rects and
                    // displaced the mask on pages whose ctm isn't identity
                    // (cropbox offset / rotation), while the native highlight
                    // rendered correctly.
                    int nQuads = pdf_annot_quad_point_count(ctx, annot);
                    for (int i = 0; i < nQuads; i++) {
                        fz_quad q = pdf_annot_quad_point(ctx, annot, i);
                        fz_rect qr = fz_rect_from_quad(q);
                        ta.rects.Append(RectF(PointF(qr.x0, qr.y0), PointF(qr.x1, qr.y1)));
                    }
                    if (len(ta.rects) == 0) {
                        ta.rects.Append(ta.bounds);
                    }
                    ok = true;
                }
                fz_catch(ctx) {
                    fz_report_error(ctx);
                }
                if (!ok) {
                    continue;
                }
                tagged.Append(ta);
            }

            fz_drop_page(ctx, page);
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
            if (page) fz_drop_page(ctx, page);
            continue;
        }
    }

    // Group by token: token 0 = standalone card; a non-zero token merges every
    // page of the same cross-page cloze into one card (primary = lowest page).
    Vec<u32> groupTokens; // parallel to result
    for (int i = 0; i < len(tagged); i++) {
        TaggedAnnot& ta = tagged[i];
        // Cloze is positional: the highlight rect is the mask over existing PDF
        // text, so no content is stored (no duplicated text in the document).
        if (ta.token == 0) {
            Flashcard card;
            card.annotId = ta.annotId;
            card.pageNo = ta.pageNo;
            card.bounds = ta.bounds;
            card.rects = ta.rects;
            card.key = FlashcardKey(card.pageNo, card.bounds);
            card.stars = ta.stars;
            result.Append(card);
            groupTokens.Append(0);
            continue;
        }

        int idx = -1;
        for (int k = 0; k < len(groupTokens); k++) {
            if (groupTokens[k] == ta.token) {
                idx = k;
                break;
            }
        }
        if (idx < 0) {
            Flashcard card;
            card.annotId = ta.annotId;
            card.pageNo = ta.pageNo;
            card.bounds = ta.bounds;
            card.rects = ta.rects;
            card.key = FlashcardKey(card.pageNo, card.bounds);
            card.stars = ta.stars; // primary page's stars becomes card's stars
            result.Append(card);
            groupTokens.Append(ta.token);
            continue;
        }

        Flashcard& card = result[idx];
        FlashcardPageGroup g;
        g.pageNo = ta.pageNo;
        g.bounds = ta.bounds;
        g.rects = ta.rects;
        g.annotId = ta.annotId; // capture annotId for this page
        // If pages of a cross-page card disagree on stars, log mismatch and keep primary's value
        if (ta.stars != card.stars) {
            logf("[fc] Cross-page card token %08X: page %d stars=%d differs from primary stars=%d\n",
                 ta.token, ta.pageNo, ta.stars, card.stars);
        }
        if (ta.pageNo < card.pageNo) {
            // this page becomes the new primary; demote the old one
            FlashcardPageGroup old;
            old.pageNo = card.pageNo;
            old.bounds = card.bounds;
            old.rects = card.rects;
            old.annotId = card.annotId; // preserve old primary's annotId
            card.pageNo = ta.pageNo;
            card.bounds = ta.bounds;
            card.rects = ta.rects;
            card.annotId = ta.annotId;
            card.key = FlashcardKey(card.pageNo, card.bounds);
            card.stars = ta.stars; // new primary's stars becomes card's stars
            card.extraPages.Append(old);
        } else {
            card.extraPages.Append(g);
        }
    }

    logf("[fc] FlashcardLoadFromDocument - found %d flashcards\n", len(result));
    return result;
}

// Count-only scan: how many flashcards a document holds WITHOUT materialising
// card objects, quads, study state or any tab state (the Filter dialog uses it
// for tabs whose cards were never lazy-loaded). Mirrors the page loop, the
// /Annots pre-filter and the grouping rule of FlashcardLoadFromDocument: a
// non-zero author group token merges the annots of a cross-page cloze into
// ONE card; token 0 counts each annot as one card. Runs under the engine's
// doc lock; returns 0 for a null/non-PDF engine.
int FlashcardCountInDocument(EngineMupdf* engine) {
    if (!engine || !engine->pdfdoc) {
        return 0;
    }
    fz_context* ctx = engine->Ctx();
    ScopedRecursiveMutex cs(&engine->docLock);

    int count = 0;
    Vec<u32> groupTokens; // distinct non-zero tokens seen; each = one card
    int pageCount = 0;
    fz_try(ctx) {
        pageCount = fz_count_pages(ctx, engine->_doc);
    }
    fz_catch(ctx) {
        fz_report_error(ctx);
        return 0;
    }
    for (int pageIdx = 0; pageIdx < pageCount; pageIdx++) {
        // Same fast /Annots pre-filter as the loader: skip annot-free pages
        // without building an fz_page. The skip continues AFTER fz_catch —
        // never jump out of fz_try (setjmp).
        bool hasAnnots = false;
        fz_try(ctx) {
            pdf_obj* pageObj = pdf_lookup_page_obj(ctx, engine->pdfdoc, pageIdx);
            pdf_obj* annots = pageObj ? pdf_dict_get(ctx, pageObj, PDF_NAME(Annots)) : nullptr;
            hasAnnots = annots != nullptr && (pdf_is_array(ctx, annots) ? pdf_array_len(ctx, annots) > 0 : true);
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
        }
        if (!hasAnnots) {
            continue;
        }

        fz_page* page = nullptr;
        pdf_page* pdfpage = nullptr;
        fz_try(ctx) {
            page = fz_load_page(ctx, engine->_doc, pageIdx);
            if (!page) {
                continue;
            }
            pdfpage = pdf_page_from_fz_page(ctx, page);
            if (!pdfpage) {
                fz_drop_page(ctx, page);
                continue;
            }

            for (pdf_annot* annot = pdf_first_annot(ctx, pdfpage); annot; annot = pdf_next_annot(ctx, annot)) {
                if (pdf_annot_type(ctx, annot) != PDF_ANNOT_HIGHLIGHT) {
                    continue;
                }
                const char* author = pdf_annot_author(ctx, annot);
                if (!author || !str::StartsWith(Str(author), FlashcardAuthorPrefix())) {
                    continue;
                }
                u32 token = FlashcardAuthorToken(Str(author));
                if (token == 0) {
                    count++; // single-page card: one annot = one card
                    continue;
                }
                bool seen = false;
                for (int k = 0; k < len(groupTokens); k++) {
                    if (groupTokens[k] == token) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    groupTokens.Append(token); // first annot of this cross-page cloze
                    count++;
                }
            }

            fz_drop_page(ctx, page);
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
            if (page) fz_drop_page(ctx, page);
            continue;
        }
    }

    logf("[fc] FlashcardCountInDocument - %d cards\n", count);
    return count;
}

// Build per-page card index for fast visible-page iteration in PaintFlashcardMasks.
// Maps physical page number (1-based) -> list of card indices that have a mask
// on that page (primary page or any extraPages). Clears and rebuilds
// tabState.cardIndicesByPage.
void FlashcardBuildPageIndex(FlashcardTabState& tabState) {
    tabState.cardIndicesByPage.Reset();
    if (len(tabState.cards) == 0) {
        return;
    }
    // Find max physical page number to size the index
    int maxPageNo = 0;
    for (int i = 0; i < len(tabState.cards); i++) {
        const Flashcard& card = tabState.cards[i];
        if (card.pageNo > maxPageNo) maxPageNo = card.pageNo;
        for (int g = 0; g < len(card.extraPages); g++) {
            if (card.extraPages[g].pageNo > maxPageNo) maxPageNo = card.extraPages[g].pageNo;
        }
    }
    // Resize index: 1-based physical page number -> vector of card indices
    tabState.cardIndicesByPage.AppendBlanks(maxPageNo + 1);
    for (int i = 0; i < len(tabState.cards); i++) {
        const Flashcard& card = tabState.cards[i];
        // Primary page
        if (card.pageNo >= 1 && card.pageNo <= maxPageNo) {
            tabState.cardIndicesByPage[card.pageNo].Append(i);
        }
        // Extra pages (cross-page clozes)
        for (int g = 0; g < len(card.extraPages); g++) {
            int p = card.extraPages[g].pageNo;
            if (p >= 1 && p <= maxPageNo) {
                tabState.cardIndicesByPage[p].Append(i);
            }
        }
    }
}

// Compute which card indices are candidates for painting based on visible pages.
// Includes active card and Lista-selected card even if their pages are not visible.
Vec<int> FlashcardVisibleCardIndices(const DisplayModel* dm, const Vec<Flashcard>& cards,
                                     const Vec<Vec<int>>& pageIndex, int studyCardIdx, int listCardIdx) {
    Vec<int> result;
    if (!dm || len(cards) == 0) {
        return result;
    }

    // Build set of visible physical pages from the layout
    Vec<int> visiblePhysPages;
    int vPageCount = dm->PageCount();
    if (vPageCount > 0 && dm->pagesInfo) {
        int maxPhysPage = 0;
        for (int vPage = 1; vPage <= vPageCount; vPage++) {
            const PageInfo* pi = dm->GetPageInfo(vPage);
            if (pi && pi->physicalPageNo > maxPhysPage) {
                maxPhysPage = pi->physicalPageNo;
            }
        }
        if (maxPhysPage > 0) {
            Vec<char> physPageVisible;
            physPageVisible.AppendBlanks(maxPhysPage + 1);
            for (int vPage = 1; vPage <= vPageCount; vPage++) {
                const PageInfo* pi = dm->GetPageInfo(vPage);
                if (pi && pi->visibleRatio > 0.0f && pi->physicalPageNo >= 1) {
                    physPageVisible[pi->physicalPageNo] = 1;
                }
            }
            // Always include the active card's pages
            if (studyCardIdx >= 0 && studyCardIdx < len(cards)) {
                int p = cards[studyCardIdx].pageNo;
                if (p >= 1 && p <= maxPhysPage) physPageVisible[p] = 1;
                for (int g = 0; g < len(cards[studyCardIdx].extraPages); g++) {
                    int ep = cards[studyCardIdx].extraPages[g].pageNo;
                    if (ep >= 1 && ep <= maxPhysPage) physPageVisible[ep] = 1;
                }
            }
            // Always include the Lista-selected card's pages
            if (listCardIdx >= 0 && listCardIdx < len(cards)) {
                int p = cards[listCardIdx].pageNo;
                if (p >= 1 && p <= maxPhysPage) physPageVisible[p] = 1;
                for (int g = 0; g < len(cards[listCardIdx].extraPages); g++) {
                    int ep = cards[listCardIdx].extraPages[g].pageNo;
                    if (ep >= 1 && ep <= maxPhysPage) physPageVisible[ep] = 1;
                }
            }
            for (int p = 1; p <= maxPhysPage; p++) {
                if (physPageVisible[p]) {
                    visiblePhysPages.Append(p);
                }
            }
        }
    }

    // Use page index if available, otherwise return all cards (fallback)
    if (len(pageIndex) > 0) {
        for (int pi = 0; pi < len(visiblePhysPages); pi++) {
            int physPage = visiblePhysPages[pi];
            if (physPage < len(pageIndex)) {
                const Vec<int>& cardIndices = pageIndex[physPage];
                for (int ci = 0; ci < len(cardIndices); ci++) {
                    int cardIdx = cardIndices[ci];
                    if (cardIdx >= 0 && cardIdx < len(cards)) {
                        result.Append(cardIdx);
                    }
                }
            }
        }
    } else {
        // Fallback: all cards
        for (int i = 0; i < len(cards); i++) {
            result.Append(i);
        }
    }
    return result;
}

// Create a flashcard Highlight annotation covering the given PAGE-space rects:
// cloze is positional (content stays empty), author TumatraPDF-Flashcard, gray
// 0.5 color, 0.4 opacity — the exact recipe of CmdFlashcardAdd, extracted so
// the import merge can create cards the same way. groupToken != 0 tags the
// annotation as one page of a cross-page cloze: the token is appended to the
// author ("#<8 hex>") so the loader re-groups all its pages into one card.
// stars: importance level 0..3; default 2 = omit suffix (backward compat).
Annotation* FlashcardCreateHighlightAnnot(EngineBase* engine, int pageNo, Vec<RectF>& rects, u64 groupToken, int stars) {
    if (!engine || len(rects) == 0) {
        return nullptr;
    }
    AnnotCreateArgs args{};
    args.annotType = AnnotationType::Highlight;
    Str content; // empty: the highlight rect IS the card (no text duplication)
    args.content = content;
    args.setContentToSelection = false;
    Annotation* annot = EngineMupdfCreateAnnotation(engine, pageNo, PointF{}, &args);
    if (!annot) {
        logf("[fc] CreateHighlightAnnot - ERROR: EngineMupdfCreateAnnotation failed (page %d)\n", pageNo);
        return nullptr;
    }
    EngineMupdf* epdf = AsEngineMupdf(engine);
    if (!epdf) {
        return annot;
    }
    fz_context* ctx = epdf->Ctx();
    ScopedRecursiveMutex cs(&epdf->docLock);
    fz_try(ctx) {
        // Build author string: PREFIX + optional #token + optional separator + stars
        // Level 2 is default and omitted for backward compatibility
        TempStr author;
        if (groupToken) {
            if (stars != 2) {
                author = fmt("%s#%08X%s%d", FlashcardAuthorPrefix(), (int)(u32)groupToken, FLASHCARD_AUTHOR_SEPARATOR, stars);
            } else {
                author = fmt("%s#%08X", FlashcardAuthorPrefix(), (int)(u32)groupToken);
            }
        } else {
            if (stars != 2) {
                author = fmt("%s%s%d", FlashcardAuthorPrefix(), FLASHCARD_AUTHOR_SEPARATOR, stars);
            } else {
                author = FlashcardAuthorPrefix();
            }
        }
        pdf_set_annot_author(ctx, annot->pdfannot, CStrTemp(author));
        float gray[3] = {0.5f, 0.5f, 0.5f};
        pdf_set_annot_color(ctx, annot->pdfannot, 3, gray);
        // base opacity 0.1 (user 2026-10-26): the highlight that saves into the
        // PDF must stay subtle — it is a card marker, not reading emphasis;
        // the study overlay paints its own per-state mask colors on top
        pdf_set_annot_opacity(ctx, annot->pdfannot, 0.1f);
    }
    fz_catch(ctx) {
        fz_report_error(ctx);
    }
    SetQuadPointsAsRect(annot, rects);
    annot->bounds = GetBounds(annot);
    return annot;
}

// Set the star level (0..3) of a flashcard by rewriting the annotation author
// on ALL pages of the card (primary + extraPages for cross-page clozes).
// The author format: PREFIX + optional #<8 hex> group token + optional |<digit>.
// Level 2 (default) is omitted from the author for backward compatibility.
// Marks the document as modified (via EngineMupdf::modifiedAnnotations).
// The annotation content stays empty (per flashcard convention).
// Returns true on success, false on failure (e.g., invalid level, engine error).
bool FlashcardSetCardStars(EngineMupdf* engine, Flashcard& card, int stars) {
    if (!engine || stars < 0 || stars > 3) {
        return false;
    }

    // No change needed
    if (card.stars == stars) {
        return true;
    }

    EngineMupdf* epdf = engine;
    fz_context* ctx = epdf->Ctx();
    ScopedRecursiveMutex cs(&epdf->docLock);

    // ---- Phase 1: Find all annotations and the group token ----
    // We must preserve the existing group token from the primary page's annotation
    // (not recompute from rects, which can drift after save/reopen).
    // Annotations are matched by page + bounds (stable across save), NOT by annotId
    // (unstable across save).

    struct PageAnnotInfo {
        int pageNo;
        pdf_annot* annot = nullptr;
        RectF bounds;
        u32 token = 0; // parsed from author (0 = single-page card)
    };
    Vec<PageAnnotInfo> pageAnnots;

    // Helper: find annotation on a page by bounds match, return annot + parsed token
    auto findAnnotByBounds = [&](int pageNo, const RectF& bounds, u32& outToken) -> pdf_annot* {
        // MuPDF's fz_catch pops the error stack as the CONDITION of a separate `if`
        // (fz_do_caught): a `return` inside the fz_try skips that evaluation and leaves
        // the stack pushed -> the assert at the context drop (mupdf/source/fitz/context.c:212).
        // So the try block NEVER returns early: it sets `found` and breaks out of the loop.
        pdf_annot* found = nullptr;
        fz_try(ctx) {
            pdf_page* pdfpage = pdf_load_page(ctx, epdf->pdfdoc, pageNo - 1);
            if (pdfpage) {
                for (pdf_annot* a = pdf_first_annot(ctx, pdfpage); a; a = pdf_next_annot(ctx, a)) {
                    if (pdf_annot_type(ctx, a) != PDF_ANNOT_HIGHLIGHT) {
                        continue;
                    }
                    fz_rect rect = pdf_bound_annot(ctx, a);
                    RectF abounds = RectF(PointF(rect.x0, rect.y0), PointF(rect.x1, rect.y1));
                    if (FlashcardCardPageBoundsMatch(card, pageNo, abounds)) {
                        const char* author = pdf_annot_author(ctx, a);
                        if (author && str::StartsWith(Str(author), FlashcardAuthorPrefix())) {
                            outToken = FlashcardAuthorToken(Str(author));
                            found = a;
                            break;
                        }
                    }
                }
                fz_drop_page(ctx, (fz_page*)pdfpage);
            }
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
        }
        return found;
    };

    // Find primary page annotation
    u32 primaryToken = 0;
    pdf_annot* primaryAnnot = findAnnotByBounds(card.pageNo, card.bounds, primaryToken);
    if (!primaryAnnot) {
        logf("[fc] SetCardStars - primary annot not found on page %d\n", card.pageNo);
        return false;
    }
    pageAnnots.Append({card.pageNo, primaryAnnot, card.bounds, primaryToken});

    // Find extra pages annotations
    for (FlashcardPageGroup& g : card.extraPages) {
        u32 extraToken = 0;
        pdf_annot* extraAnnot = findAnnotByBounds(g.pageNo, g.bounds, extraToken);
        if (!extraAnnot) {
            logf("[fc] SetCardStars - extra annot not found on page %d\n", g.pageNo);
            return false;
        }
        // Sanity: all pages of a cross-page card must share the same token
        if (primaryToken != 0 && extraToken != primaryToken) {
            logf("[fc] SetCardStars - token mismatch: primary=%u extra=%u on page %d\n", primaryToken, extraToken, g.pageNo);
            return false;
        }
        pageAnnots.Append({g.pageNo, extraAnnot, g.bounds, extraToken});
    }

    // The group token is the primary token (0 for single-page cards)
    u64 groupToken = primaryToken;

    // ---- Phase 2: Rewrite all annotations atomically (all or nothing) ----
    for (PageAnnotInfo& pi : pageAnnots) {
        fz_try(ctx) {
            // Build author string: PREFIX + optional #token + optional separator + stars
            // Level 2 is default and omitted for backward compatibility
            TempStr author;
            if (groupToken) {
                if (stars != 2) {
                    author = fmt("%s#%08X%s%d", FlashcardAuthorPrefix(), (int)(u32)groupToken, FLASHCARD_AUTHOR_SEPARATOR, stars);
                } else {
                    author = fmt("%s#%08X", FlashcardAuthorPrefix(), (int)(u32)groupToken);
                }
            } else {
                if (stars != 2) {
                    author = fmt("%s%s%d", FlashcardAuthorPrefix(), FLASHCARD_AUTHOR_SEPARATOR, stars);
                } else {
                    author = FlashcardAuthorPrefix();
                }
            }
            pdf_set_annot_author(ctx, pi.annot, CStrTemp(author));
            // Content must stay empty (non-empty content becomes page tooltip/comment)
            pdf_set_annot_contents(ctx, pi.annot, "");
        }
        fz_catch(ctx) {
            fz_report_error(ctx);
            logf("[fc] SetCardStars - failed to write author on page %d\n", pi.pageNo);
            return false;
        }
    }

    // Update in-memory stars
    card.stars = stars;

    // Mark document as modified (canonical path for annotation edits)
    epdf->modifiedAnnotations = true;

    return true;
}

// True when `card` covers page `pageNo` with bounds within 1pt on x/y/dx/dy
// (checks the primary page and all extraPages cross-page groups).
// Uses the same `nearF` technique as FlashcardImportFromPdf.
bool FlashcardCardPageBoundsMatch(const Flashcard& card, int pageNo, const RectF& bounds) {
    auto nearF = [](float a, float b) {
        float d = a - b;
        return d < 0 ? -d : d;
    };
    // check primary page
    if (card.pageNo == pageNo) {
        if (nearF(card.bounds.x, bounds.x) < 1.0f && nearF(card.bounds.y, bounds.y) < 1.0f &&
            nearF(card.bounds.dx, bounds.dx) < 1.0f && nearF(card.bounds.dy, bounds.dy) < 1.0f) {
            return true;
        }
    }
    // check extraPages (cross-page cloze groups)
    for (const FlashcardPageGroup& g : card.extraPages) {
        if (g.pageNo == pageNo) {
            if (nearF(g.bounds.x, bounds.x) < 1.0f && nearF(g.bounds.y, bounds.y) < 1.0f &&
                nearF(g.bounds.dx, bounds.dx) < 1.0f && nearF(g.bounds.dy, bounds.dy) < 1.0f) {
                return true;
            }
        }
    }
    return false;
}

// Import the NEW flashcards from another copy of the SAME document (e.g. a
// study partner's PDF): loads the friend's card annotations, skips the ones
// we already have (same page + same mask, 1pt tolerance — identical text
// selections produce identical quads) and creates the missing ones in our
// document. Study HISTORY is not touched: imported cards are "new" cards.
// Returns the number of cards created.
int FlashcardImportFromPdf(EngineMupdf* dstEngine, Vec<Flashcard>& existing, const char* srcPath) {
    if (!dstEngine || !srcPath) {
        return 0;
    }
    EngineBase* srcBase = CreateEngineMupdfFromFile(Str(srcPath), FileType::PDF, 0, nullptr);
    if (!srcBase) {
        logf("[fc] Import - ERROR: cannot open '%s'\n", Str(srcPath));
        return 0;
    }
    EngineMupdf* srcEngine = AsEngineMupdf(srcBase);
    if (!srcEngine || !srcEngine->pdfdoc) {
        logf("[fc] Import - ERROR: '%s' is not a PDF (engine mismatch)\n", Str(srcPath));
        srcBase->Release();
        return 0;
    }
    Vec<Flashcard> theirs = FlashcardLoadFromDocument(srcEngine);
    logf("[fc] Import - source '%s' has %d card(s)\n", Str(srcPath), len(theirs));
    int imported = 0;
    int dupes = 0;
    // 'near' is a legacy windows.h macro — name it nearF
    auto nearF = [](float a, float b) {
        float d = a - b;
        return d < 0 ? -d : d;
    };
    for (int i = 0; i < len(theirs); i++) {
        Flashcard& tc = theirs[i];
        // duplicate when one of OUR cards on the same page has (nearly) the
        // same mask — the friend highlighted the same text we already have
        bool dup = false;
        for (int j = 0; j < len(existing); j++) {
            const Flashcard& ec = existing[j];
            if (ec.pageNo != tc.pageNo) {
                continue;
            }
            if (nearF(ec.bounds.x, tc.bounds.x) < 1.0f && nearF(ec.bounds.y, tc.bounds.y) < 1.0f &&
                nearF(ec.bounds.dx, tc.bounds.dx) < 1.0f && nearF(ec.bounds.dy, tc.bounds.dy) < 1.0f) {
                dup = true;
                break;
            }
        }
        if (dup) {
            dupes++;
            continue;
        }
        // A cross-page card creates one annotation per page, all sharing a
        // group token (minted here from the primary page) so the exported
        // document re-groups them into ONE card too.
        u64 token = 0;
        if (len(tc.extraPages) > 0) {
            token = FlashcardGroupToken(tc.pageNo, tc.rects);
        }
        Annotation* annot = FlashcardCreateHighlightAnnot(dstEngine, tc.pageNo, tc.rects, token, tc.stars);
        if (!annot) {
            logf("[fc] Import - ERROR: failed to create card on page %d\n", tc.pageNo);
            continue;
        }
        for (int g = 0; g < len(tc.extraPages); g++) {
            FlashcardPageGroup& pg = tc.extraPages[g];
            if (!FlashcardCreateHighlightAnnot(dstEngine, pg.pageNo, pg.rects, token, tc.stars)) {
                logf("[fc] Import - ERROR: failed to create card page %d\n", pg.pageNo);
            }
        }
        imported++;
    }
    srcBase->Release();
    logf("[fc] Import - imported %d new card(s), skipped %d duplicate(s)\n", imported, dupes);
    return imported;
}

// Dry-run half of FlashcardImportFromPdf: counts how many of the source's
// flashcard-tagged highlights we DON'T have yet (same dedupe rule: same page
// + bounds within 1pt) without creating anything. *srcCountOut gets the
// source's total card count. Used by the Import window's comparison table.
int FlashcardImportDiffCount(Vec<Flashcard>& existing, const char* srcPath, int* srcCountOut) {
    if (srcCountOut) {
        *srcCountOut = 0;
    }
    if (!srcPath) {
        return 0;
    }
    EngineBase* srcBase = CreateEngineMupdfFromFile(Str(srcPath), FileType::PDF, 0, nullptr);
    if (!srcBase) {
        logf("[fc] Import diff - ERROR: cannot open '%s'\n", Str(srcPath));
        return -1;
    }
    EngineMupdf* srcEngine = AsEngineMupdf(srcBase);
    if (!srcEngine || !srcEngine->pdfdoc) {
        logf("[fc] Import diff - ERROR: '%s' is not a PDF (engine mismatch)\n", Str(srcPath));
        srcBase->Release();
        return -1;
    }
    Vec<Flashcard> theirs = FlashcardLoadFromDocument(srcEngine);
    int srcTotal = len(theirs);
    if (srcCountOut) {
        *srcCountOut = srcTotal;
    }
    logf("[fc] Import diff - source '%s' has %d card(s)\n", Str(srcPath), srcTotal);
    auto nearF = [](float a, float b) {
        float d = a - b;
        return d < 0 ? -d : d;
    };
    int diff = 0;
    for (int i = 0; i < srcTotal; i++) {
        Flashcard& tc = theirs[i];
        bool dup = false;
        for (int j = 0; j < len(existing); j++) {
            const Flashcard& ec = existing[j];
            if (ec.pageNo != tc.pageNo) {
                continue;
            }
            if (nearF(ec.bounds.x, tc.bounds.x) < 1.0f && nearF(ec.bounds.y, tc.bounds.y) < 1.0f &&
                nearF(ec.bounds.dx, tc.bounds.dx) < 1.0f && nearF(ec.bounds.dy, tc.bounds.dy) < 1.0f) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            diff++;
        }
    }
    srcBase->Release();
    logf("[fc] Import diff - %d new card(s) vs current document\n", diff);
    return diff;
}

// Directory where the study-history JSONs are stored (s64-R9o unified
// storage): the user-configured flashcardStudyDir advanced setting acts as a
// LEGACY OVERRIDE only — when set it wins (per-book files keep resolving
// there, e.g. a cloud-synced folder; changing it migrates files), otherwise
// per-book JSONs live under the data root: <ProfileDataGetDataRootTemp()>\study.
// Changing the override via the Config window MIGRATES the existing files to
// the new dir (see FlashcardStudyMigrateFiles; files already in the target are
// kept). Legacy per-book files in the app-data "FlashcardStudy" dir are still
// READ as a fallback by FlashcardStudyLoad when the override is unset (no
// mass migration).
TempStr FlashcardStudyDir() {
    Str custom = gGlobalPrefs->flashcardStudyDir;
    if (custom && len(custom) > 0) {
        return (TempStr)custom.s;
    }
    TempStr root = ProfileDataGetDataRootTemp();
    return path::JoinTemp(root, StrL("study"));
}

// <dir>\<md5-of-path>.json — file name part only, so both the resolved study
// dir and the legacy app-data FlashcardStudy dir can be probed with it
static TempStr FlashcardStudyFileNameTemp(const char* filePath) {
    Str pathStr(filePath);
    u8 digest[16];
    CalcMD5Digest(pathStr, digest);
    TempStr md5Hex = str::MemToHexTemp(Str((const char*)digest, dimofi(digest)));
    return fmt("%s.json", md5Hex);
}

// Compute MD5 hash of filePath and return <study dir>\<md5>.json
TempStr FlashcardStudyPath(const char* filePath) {
    logf("[fc] FlashcardStudyPath - computing for %s\n", Str(filePath));
    if (!filePath) {
        return {};
    }
    TempStr dir = FlashcardStudyDir();
    return path::JoinTemp(dir, FlashcardStudyFileNameTemp(filePath));
}

void FlashcardStudyWriteJsonValue(FILE* f, const FlashcardStudyState& state) {
    fprintf(f,
            "      {\n"
            "        \"rating\": %d,\n"
            "        \"interval\": %d,\n"
            "        \"easeFactor\": %.4f,\n"
            "        \"lastReviewedAt\": %lld,\n"
            "        \"nextReviewAt\": %lld,\n"
            "        \"reviewCount\": %d\n"
            "      }",
            state.rating, state.interval, state.easeFactor, state.lastReviewedAt, state.nextReviewAt,
            state.reviewCount);
}

// Write s as a JSON string literal (escape backslash, quote and control
// chars) so a book name with quotes round-trips safely
void FlashcardStudyWriteJsonStringLit(FILE* f, Str s) {
    fputc('"', f);
    for (int i = 0; i < len(s); i++) {
        char c = s.s[i];
        if (c == '\\' || c == '"') {
            fputc('\\', f);
        }
        unsigned char u = (unsigned char)c;
        if (u < 0x20) {
            fprintf(f, "\\u%04x", u);
        } else {
            fputc(c, f);
        }
    }
    fputc('"', f);
}

// Shared JSON writer: writes the per-book study JSON to an already-open FILE*.
// Used by both the synchronous FlashcardStudySave and the async worker.
// Returns true on success, false on failure (I/O error during write).
bool FlashcardStudyWriteJsonToFile(FILE* f, int version, Str docName, Str docPath,
                                   const Vec<FlashcardStudyDoc::StateEntry>& states) {
    fprintf(f, "{\n  \"version\": %d,\n  \"docName\": ", version);
    FlashcardStudyWriteJsonStringLit(f, docName);
    fprintf(f, ",\n  \"docPath\": ");
    FlashcardStudyWriteJsonStringLit(f, docPath);
    fprintf(f, ",\n  \"states\": {\n");

    bool first = true;
    for (int i = 0; i < len(states); i++) {
        auto& entry = states[i];
        if (!first) {
            fprintf(f, ",\n");
        }
        first = false;
        fprintf(f, "    \"%llu\": ", (unsigned long long)entry.key);
        FlashcardStudyWriteJsonValue(f, entry.state);
    }

    fprintf(f,
            "\n  }\n"
            "}\n");

    // Check for write errors
    if (ferror(f)) {
        return false;
    }
    return true;
}

// Local rolling backups of the study dir: full copies of every *.json in
// backup\<slot>\ (1d / 3d / 7d). Refreshed after each successful save when the
// snapshot is older than the slot's age (cheap stamp-file guard, so a normal
// study session costs 3 tiny reads per rating, one copy burst per day).
static const struct {
    const char* slot;
    int ageDays;
} kFcBackupSlots[] = {
    {"1d", 1},
    {"3d", 3},
    {"7d", 7},
};

// copy every *.json of the study dir into backup\<slot>\ (after wiping the
// slot) and stamp it with the current time
static void FlashcardStudyBackupRefreshSlot(Str dir, Str slotDir) {
    dir::CreateAll(Str(slotDir));
    WIN32_FIND_DATAW fd{};
    // wipe the previous snapshot
    TempStr wipePat = fmt("%s\\*.json", Str(slotDir));
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(wipePat))), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue;
            }
            TempStr old = fmt("%s\\%s", Str(slotDir), ToUtf8Temp(WStr(fd.cFileName)));
            DeleteFileW(CWStrTemp(ToWStrTemp(Str(old))));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    // copy the current files in
    int copied = 0;
    TempStr pat = fmt("%s\\*.json", Str(dir));
    h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pat))), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue; // backup\ itself is never matched here
            }
            TempStr src = fmt("%s\\%s", Str(dir), ToUtf8Temp(WStr(fd.cFileName)));
            TempStr dst = fmt("%s\\%s", Str(slotDir), ToUtf8Temp(WStr(fd.cFileName)));
            if (file::Copy(Str(dst), Str(src), false)) {
                copied++;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

void FlashcardStudyMaybeBackup() {
    TempStr dir = FlashcardStudyDir();
    i64 now = (i64)time(nullptr) * 1000;
    for (auto& s : kFcBackupSlots) {
        TempStr slotDir = fmt("%s\\backup\\%s", Str(dir), Str(s.slot));
        TempStr stampPath = fmt("%s\\stamp.txt", Str(slotDir));
        i64 last = 0;
        Str stamp = file::ReadFile(Str(stampPath));
        if (stamp) {
            last = ParseInt(stamp);
        }
        if (last > 0 && now - last < (i64)s.ageDays * 24 * 60 * 60 * 1000) {
            continue; // snapshot still fresh enough
        }
        FlashcardStudyBackupRefreshSlot(dir, Str(slotDir));
        TempStr txt = fmt("%lld", (long long)now);
        file::WriteFile(Str(stampPath), Str(txt));
        logf("[fc] Backup - slot '%s' refreshed\n", Str(s.slot));
    }
}

// restore the NEWEST backup slot that has files (tries 1d -> 3d -> 7d) over
// the study dir. Returns the number of restored files (0 = no backup found).
// Called by the Config window's "Restore Backup" hold action.
int FlashcardStudyRecoverBackup() {
    TempStr dir = FlashcardStudyDir();
    for (auto& s : kFcBackupSlots) {
        TempStr slotDir = fmt("%s\\backup\\%s", Str(dir), Str(s.slot));
        int restored = 0;
        WIN32_FIND_DATAW fd{};
        TempStr pat = fmt("%s\\*.json", Str(slotDir));
        HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pat))), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue;
            }
            TempStr src = fmt("%s\\%s", Str(slotDir), ToUtf8Temp(WStr(fd.cFileName)));
            TempStr dst = fmt("%s\\%s", Str(dir), ToUtf8Temp(WStr(fd.cFileName)));
            if (file::Copy(Str(dst), Str(src), false)) {
                restored++;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        if (restored > 0) {
            logf("[fc] Backup - recovered %d file(s) from slot '%s'\n", restored, Str(s.slot));
            // rebuild the profile's book rows from the recovered disk state
            ProfileDataReimportStudyFiles();
            return restored;
        }
    }
    logf("[fc] Backup - recover: no backup slot has files\n");
    return 0;
}

// Comparator for u64 (card keys). Used with VecSort (qsort).
// VecSort expects: int (*)(const u64* a, const u64* b).
static int FlashcardU64Cmp(const u64* a, const u64* b) {
    if (*a < *b) return -1;
    if (*a > *b) return 1;
    return 0;
}

// Comparator for StateEntry by key (ascending), tie-break by newest lastReviewedAt.
// VecSort expects: int (*)(const StateEntry* a, const StateEntry* b).
static int FlashcardStudyStateKeyCmp(const FlashcardStudyDoc::StateEntry* a, const FlashcardStudyDoc::StateEntry* b) {
    if (a->key < b->key) return -1;
    if (a->key > b->key) return 1;
    // Duplicate keys: keep the one with the newest lastReviewedAt (higher wins).
    // This handles corrupted/duplicate JSON gracefully — the newer review wins.
    if (a->state.lastReviewedAt > b->state.lastReviewedAt) return -1;
    if (a->state.lastReviewedAt < b->state.lastReviewedAt) return 1;
    return 0;
}

// Sort StateEntry vec by key (ascending) using repo-native VecSort (qsort).
// Deduplicates duplicate keys by keeping the entry with the newest lastReviewedAt.
// Called after load/parse and after any bulk operation that might break the
// sorted invariant. Complexity: O(N log N).
static void FlashcardStudySortStates(Vec<FlashcardStudyDoc::StateEntry>& states) {
    if (len(states) > 1) {
        VecSort(states, FlashcardStudyStateKeyCmp);
        // VecSort keeps all entries; deduplicate adjacent equal keys (keep first,
        // which has the newest lastReviewedAt because the comparator sorts by
        // lastReviewedAt descending for equal keys).
        int write = 1;
        for (int read = 1; read < len(states); read++) {
            if (states[read].key != states[write - 1].key) {
                if (write != read) states[write] = states[read];
                write++;
            }
        }
        if (write < len(states)) {
            states.len = write;
        }
    }
}

// Verify the study states vector is sorted by key (ascending) and has no
// duplicate keys. O(S), no allocations. Debug builds only (gIsDebugBuild).
// On violation: logs an unmistakable error line with the offending keys and
// caller location. Returns true if sorted, false if violated.
bool FlashcardStudyVerifySorted(const Vec<FlashcardStudyDoc::StateEntry>& states, const char* where) {
    if (!gIsDebugBuild) {
        return true; // no-op in release
    }
    int n = len(states);
    Str whereStr = Str(where);
    for (int i = 1; i < n; i++) {
        u64 prevKey = states[i - 1].key;
        u64 curKey = states[i].key;
        if (curKey < prevKey) {
            logf("[fc] ERROR: study states NOT sorted (key=%llu after %llu) at %s [%s:%d]\n",
                 (unsigned long long)curKey, (unsigned long long)prevKey, whereStr, Str(__FILE__), __LINE__);
            return false;
        }
        if (curKey == prevKey) {
            logf("[fc] ERROR: study states DUPLICATE key=%llu at %s [%s:%d]\n", (unsigned long long)curKey, whereStr,
                 Str(__FILE__), __LINE__);
            return false;
        }
    }
    return true;
}

// Drop study states whose card no longer exists in the document. A card dies
// when its highlight annotation is deleted, but its SM-2 entry stayed in the
// JSON forever: every save wrote it back and the Config window counted states
// for cards that are not in the book. Returns how many entries were dropped.
// Complexity: O(C log C + S) where S = states, C = cards.
int FlashcardStudyPruneStates(FlashcardStudyDoc& doc, const Vec<Flashcard>& cards) {
    int nStates = len(doc.states);
    if (nStates == 0) {
        return 0;
    }
    int nCards = len(cards);
    if (nCards == 0) {
        int removed = nStates;
        doc.states.len = 0;
        return removed;
    }

    // Build a sorted array of card keys (cards are not sorted by key in memory;
    // they are in page order). We copy and sort keys for the merge pass.
    Vec<u64> cardKeys;
    VecResize(cardKeys, nCards);
    for (int i = 0; i < nCards; i++) {
        cardKeys[i] = cards[i].key;
    }
    // Sort card keys using repo-native VecSort (qsort) — O(C log C).
    VecSort(cardKeys, FlashcardU64Cmp);

    // Merge pass: both doc.states and cardKeys are sorted ascending by key.
    // Keep only states whose key exists in cardKeys.
    int kept = 0;
    int iState = 0;
    int iCard = 0;
    while (iState < nStates && iCard < nCards) {
        u64 stateKey = doc.states[iState].key;
        u64 cardKey = cardKeys[iCard];
        if (stateKey < cardKey) {
            // State has no matching card — drop it
            iState++;
        } else if (stateKey > cardKey) {
            // Card has no state (new card) — advance card pointer
            iCard++;
        } else {
            // Match — keep this state
            if (kept != iState) {
                doc.states[kept] = doc.states[iState];
            }
            kept++;
            iState++;
            iCard++;
        }
    }
    // Remaining states (if any) have keys > all card keys — drop them

    int removed = nStates - kept;
    if (removed > 0) {
        doc.states.len = kept;
    }
    // Verify the sorted invariant is preserved after prune (debug only)
    FlashcardStudyVerifySorted(doc.states, "FlashcardStudyPruneStates");
    return removed;
}

// Save flashcard study state to external JSON file (synchronous, used for
// adopt/resync/load paths where the caller needs to wait for the write)
void FlashcardStudySave(const char* filePath, const FlashcardStudyDoc& doc) {
    logf("[fc] FlashcardStudySave - saving to %s\n", Str(filePath));
    if (!filePath) {
        return;
    }

    TempStr path = FlashcardStudyPath(filePath);
    if (!path) {
        return;
    }

    // Ensure directory exists (kept for the loose legacy dir; harmless).
    TempStr dir = path::GetDirTemp(Str(path));
    if (dir) {
        dir::CreateAll(Str(dir));
    }

    // write the per-book study JSON to the .tmt container (canonical store);
    // the loose legacy file stays a frozen backup — never written.
    // FIX (mirror s93 profile fix): the temp file must live OUTSIDE the
    // synced data root (OS temp dir). A cloud sync (DriveFS) can truncate the
    // .tmp on read-back; we verify length + content before committing.
    TempStr osTmpDir = GetTempDirTemp();
    if (!osTmpDir) {
        logf("[fc] FlashcardStudySave - ERROR: failed to get OS temp dir\n");
        return;
    }
    WCHAR bodyTmpW[MAX_PATH]{};
    if (!GetTempFileNameW(CWStrTemp(ToWStrTemp(Str(osTmpDir))), L"fcst", 0, bodyTmpW)) {
        logf("[fc] FlashcardStudySave - ERROR: failed to create temp file in OS temp\n");
        return;
    }
    TempStr bodyTmp = ToUtf8Temp(WStr(bodyTmpW));

    FILE* f = _wfopen(CWStrTemp(ToWStrTemp(Str(bodyTmp))), L"wb");
    if (!f) {
        logf("[fc] FlashcardStudySave - ERROR: failed to open temp file %s\n", Str(bodyTmp));
        return;
    }

    Str docName = path::GetBaseNameTemp(Str(filePath));
    Str docPath = Str(filePath);
    bool okWrite = FlashcardStudyWriteJsonToFile(f, doc.version, docName, docPath, doc.states);

    fclose(f);

    if (!okWrite) {
        logf("[fc] FlashcardStudySave - ERROR: write failed for '%s'\n", Str(path));
        file::Delete(Str(bodyTmp));
        return;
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
            "[fc] FlashcardStudySave - ERROR: short/empty read-back of the temp study JSON (%d of %llu bytes) "
            "— ABORTING, keeping the old entry\n",
            jsonTemp.s ? len(jsonTemp) : -1, (unsigned long long)expectedLen);
        file::Delete(Str(bodyTmp));
        return;
    }
    file::Delete(Str(bodyTmp));

    TempStr entryName = fmt("study/%s", FlashcardStudyFileNameTemp(filePath));
    if (!sidecar::SidecarWrite(entryName.s, reinterpret_cast<const u8*>(jsonTemp.s), jsonTemp.len)) {
        logf("[fc] FlashcardStudySave - ERROR: container write failed for '%s'\n", Str(entryName));
    }

    logf("[fc] FlashcardStudySave - saved %d entries\n", len(doc.states));

    // rolling local backups (1d / 3d / 7d slots) — cheap stamp guard inside
    FlashcardStudyMaybeBackup();

    // stream the fresh states into the single-file profile store too
    ProfileDataUpdateStudyDoc(filePath, doc);
}

// Save flashcard study state to external JSON file asynchronously (worker thread).
// The caller provides a snapshot of the states (copied from studyDoc.states), the
// resolved file path, docName (base name of PDF), and docPath (full PDF path).
// The profile write (ProfileDataUpdateStudyDoc) is NOT included — the caller
// must do that separately on the UI thread.
// The backup (FlashcardStudyMaybeBackup) is also NOT included — caller must call it.
void FlashcardStudySaveAsync(const Vec<FlashcardStudyDoc::StateEntry>& states, const char* resolvedPath, Str docName,
                             Str docPath, int version) {
    // Enqueue to worker thread (implemented in Commands_Flashcard.cpp)
    FlashcardStudySaveAsyncWorker(states, resolvedPath, docName, docPath, version);
}

// Join the save worker at app exit with a bounded timeout (3s).
// Returns true if the worker stopped cleanly, false on timeout.
bool FlashcardSaveWorkerJoin() {
    return FlashcardSaveWorkerJoinWorker();
}

// Delete every study-history JSON in the study dir — the review histories
// of ALL books. Called by the Config window's 5s-hold "clear ALL books"
// action. Returns the number of files deleted.
int FlashcardDeleteAllStudyFiles() {
    TempStr dir = FlashcardStudyDir();
    TempStr pattern = path::JoinTemp(dir, StrL("*.json"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pattern))), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    int deleted = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        TempStr file = path::JoinTemp(dir, ToUtf8Temp(WStr(fd.cFileName)));
        if (DeleteFileW(CWStrTemp(ToWStrTemp(Str(file))))) {
            deleted++;
        } else {
            logf("[fc] FlashcardDeleteAllStudyFiles - ERROR: failed to delete '%s'\n", Str(file));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    logf("[fc] FlashcardDeleteAllStudyFiles - deleted %d study file(s)\n", deleted);
    // the profile's book rows go too (they mirror the legacy files)
    ProfileDataClearStudyDocs();
    return deleted;
}

// Move every study-history JSON from fromDir to toDir (Config window folder
// change). A file that already exists in toDir is KEPT there untouched (not
// overwritten) — a cloud-synced target dir may already hold the book's file
// from another machine, and the next FlashcardStudySave of an open book will
// write the up-to-date state there anyway. Cross-volume moves (local disk →
// cloud drive) need MOVEFILE_COPY_ALLOWED.
int FlashcardStudyMigrateFiles(Str fromDir, Str toDir) {
    if (!fromDir || !toDir || str::Eq(fromDir, toDir)) {
        return 0;
    }
    TempStr pattern = path::JoinTemp(Str(fromDir), StrL("*.json"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pattern))), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        logf("[fc] FlashcardStudyMigrateFiles - nothing to move from '%s'\n", Str(fromDir));
        return 0;
    }
    int moved = 0;
    int kept = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        TempStr src = path::JoinTemp(Str(fromDir), ToUtf8Temp(WStr(fd.cFileName)));
        TempStr dst = path::JoinTemp(Str(toDir), ToUtf8Temp(WStr(fd.cFileName)));
        if (GetFileAttributesW(CWStrTemp(ToWStrTemp(Str(dst)))) != INVALID_FILE_ATTRIBUTES) {
            kept++;
            logf("[fc] FlashcardStudyMigrateFiles - kept existing '%s' in target\n", Str(dst));
            continue;
        }
        if (MoveFileExW(CWStrTemp(ToWStrTemp(Str(src))), CWStrTemp(ToWStrTemp(Str(dst))),
                        MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH)) {
            moved++;
            logf("[fc] FlashcardStudyMigrateFiles - moved '%s' -> '%s'\n", Str(src), Str(dst));
        } else {
            logf("[fc] FlashcardStudyMigrateFiles - ERROR: move '%s' failed (lastError=%u)\n", Str(src),
                 (unsigned)GetLastError());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    logf("[fc] FlashcardStudyMigrateFiles - moved %d, kept %d existing (from '%s' to '%s')\n", moved, kept,
         Str(fromDir), Str(toDir));
    return moved;
}

// Stable per-tab name for [fc] logs: displayName is empty for cmdline-loaded
// docs until the UI assigns it — falls back to the file's base name
TempStr FlashcardTabLogName(WindowTab* tab) {
    if (!tab) {
        return StrL("(no tab)");
    }
    if (tab->displayName) {
        return tab->displayName;
    }
    if (tab->filePath) {
        return path::GetBaseNameTemp(tab->filePath);
    }
    return StrL("(no name)");
}

// Evaluate a page-filter expression into a per-page membership vector
// (pages[p-1] = 1 when page p is included). Syntax: tokens separated by ';'.
// A token is "N" or "N-M" (add pages) with an optional leading '-' to REMOVE
// pages instead. Tokens apply in order, so a later removal carves holes in an
// earlier range: "1-15;20-25;-22-23;" = pages 1-15 plus 20-25, minus 22-23.
// Values are clamped to [1, pageCount]; out-of-range tokens are ignored.
// Returns false when no valid token was found (caller treats that as "all
// pages" — an empty or garbage expression never hides every card).
bool FlashcardFilterEval(Str expr, int pageCount, Vec<u8>& pages) {
    pages.Reset();
    for (int i = 0; i < pageCount; i++) {
        pages.Append(0);
    }
    if (pageCount <= 0) {
        return false;
    }
    bool anyValid = false;
    int nSkipped = 0;
    int i = 0;
    int n = len(expr);
    while (i < n) {
        // skip separators / whitespace before a token
        while (i < n && (expr.s[i] == ';' || expr.s[i] == ' ' || expr.s[i] == '\t')) {
            i++;
        }
        if (i >= n) {
            break;
        }
        bool remove = false;
        if (expr.s[i] == '-') {
            remove = true;
            i++;
        }
        int v = 0;
        bool hasDigit = false;
        while (i < n && expr.s[i] >= '0' && expr.s[i] <= '9') {
            v = v * 10 + (expr.s[i] - '0');
            hasDigit = true;
            i++;
        }
        if (!hasDigit) {
            // garbage between separators: skip to the next ';' and continue
            nSkipped++;
            while (i < n && expr.s[i] != ';') {
                i++;
            }
            continue;
        }
        int from = v;
        int to = v;
        // optional "-M" range end ('-' right after the first number)
        if (i < n && expr.s[i] == '-') {
            i++;
            int w = 0;
            hasDigit = false;
            while (i < n && expr.s[i] >= '0' && expr.s[i] <= '9') {
                w = w * 10 + (expr.s[i] - '0');
                hasDigit = true;
                i++;
            }
            if (hasDigit) {
                to = w;
            }
        }
        if (from > to) {
            int t = from;
            from = to;
            to = t;
        }
        int lo = std::max(1, from);
        int hi = std::min(pageCount, to);
        if (hi >= lo) {
            for (int p = lo; p <= hi; p++) {
                pages[p - 1] = remove ? (u8)0 : (u8)1;
            }
        }
        anyValid = true;
        // skip trailing junk until the next separator
        while (i < n && expr.s[i] != ';') {
            if (expr.s[i] != ' ' && expr.s[i] != '\t') {
                nSkipped++;
            }
            i++;
        }
    }
    logf("[fc] FlashcardFilterEval - '%s' pageCount=%d -> %s (%d skipped)\n", expr, pageCount,
         anyValid ? StrL("valid") : StrL("no valid token"), nSkipped);
    return anyValid;
}

// Simple JSON parser for the flashcard study file.
// Only handles the specific format we write.
// Non-destructive whitespace trim over a slice of the study JSON.
// str::TrimWSInPlace rewrites the string it is given (memmove + NUL at the new
// end); applied to a slice of the whole document that NUL-terminates the buffer
// mid-parse, so every later Str built from a pointer (strlen) silently ends
// early and only the first state of the file could ever be parsed.
static bool IsJsonWs(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static Str SkipWsLeft(Str s) {
    int i = 0;
    while (i < len(s) && IsJsonWs(s.s[i])) {
        i++;
    }
    return Str(s.s + i, len(s) - i);
}

static Str TrimWsBoth(Str s) {
    s = SkipWsLeft(s);
    int n = len(s);
    while (n > 0 && IsJsonWs(s.s[n - 1])) {
        n--;
    }
    return Str(s.s, n);
}

static bool ParseJsonObject(Str json, Vec<FlashcardStudyDoc::StateEntry>* outStates) {
    // Find "states": {
    Str statesKey = StrL("\"states\"");
    int statesIdx = str::IndexOf(json, statesKey);
    if (statesIdx < 0) {
        return false;
    }
    const char* statesStart = json.s + statesIdx;
    Str afterStates = Str(statesStart + len(statesKey));
    afterStates = SkipWsLeft(afterStates);
    if (!afterStates || afterStates.s[0] != ':') {
        return false;
    }
    afterStates = Str(afterStates.s + 1);
    afterStates = SkipWsLeft(afterStates);
    if (!afterStates || afterStates.s[0] != '{') {
        return false;
    }
    afterStates = Str(afterStates.s + 1);

    // Helper: find index of any char in set
    auto findAnyChar = [](Str s, Str chars) -> int {
        for (int i = 0; i < len(s); i++) {
            if (str::IndexOfChar(chars, s.s[i]) >= 0) {
                return i;
            }
        }
        return -1;
    };

    // Parse key-value pairs: "annotId": { ... }
    while (afterStates && afterStates.s[0] != '}') {
        afterStates = SkipWsLeft(afterStates);
        if (!afterStates || afterStates.s[0] != '"') {
            break;
        }

        // Parse key (annotId)
        Str keyStart = Str(afterStates.s + 1);
        int keyEndIdx = str::IndexOf(keyStart, StrL("\""));
        if (keyEndIdx < 0) {
            break;
        }
        Str keyStr = Str(keyStart.s, keyEndIdx);
        u64 key = (u64)ParseInt64(keyStr);

        // Find the value object
        Str afterKey = Str(keyStart.s + keyEndIdx + 1);
        afterKey = SkipWsLeft(afterKey);
        if (!afterKey || afterKey.s[0] != ':') {
            break;
        }
        afterKey = Str(afterKey.s + 1);
        afterKey = SkipWsLeft(afterKey);
        if (!afterKey || afterKey.s[0] != '{') {
            break;
        }

        // Find matching '}' for the value object
        int braceCount = 1;
        Str valueStart = Str(afterKey.s + 1);
        Str valueEnd = valueStart;
        while (valueEnd && valueEnd.s[0] && braceCount > 0) {
            if (valueEnd.s[0] == '{') {
                braceCount++;
            } else if (valueEnd.s[0] == '}') {
                braceCount--;
            }
            valueEnd = Str(valueEnd.s + 1);
        }
        if (braceCount != 0) {
            break;
        }
        // valueEnd points past the closing '}', so step back
        valueEnd = Str(valueEnd.s - 1);
        Str valueJson = Str(valueStart.s, (int)(valueEnd.s - valueStart.s));

        // Parse the state fields
        FlashcardStudyState state = {};
        auto getField = [&](Str fieldName, auto& out, auto parser) {
            int fieldIdx = str::IndexOf(valueJson, fieldName);
            if (fieldIdx < 0) return;
            Str afterField = Str(valueJson.s + fieldIdx + len(fieldName));
            afterField = SkipWsLeft(afterField);
            // skip the key's closing quote: we searched the field NAME only
            // ("rating"), so s[0] is the '"' that ends the key, not the ':'
            if (afterField && afterField.s[0] == '"') {
                afterField = Str(afterField.s + 1);
                afterField = SkipWsLeft(afterField);
            }
            if (!afterField || afterField.s[0] != ':') return;
            afterField = Str(afterField.s + 1);
            afterField = SkipWsLeft(afterField);
            int valEndIdx = findAnyChar(afterField, StrL(",\n}"));
            if (valEndIdx < 0) return;
            Str valStr = Str(afterField.s, valEndIdx);
            valStr = TrimWsBoth(valStr);
            out = parser(valStr);
        };

        getField(StrL("rating"), state.rating, [](Str s) { return ParseInt(s); });
        getField(StrL("interval"), state.interval, [](Str s) { return ParseInt(s); });
        getField(StrL("easeFactor"), state.easeFactor, [](Str s) {
            char* end;
            float val = strtof(s.s, &end);
            return val;
        });
        getField(StrL("lastReviewedAt"), state.lastReviewedAt, [](Str s) { return ParseInt64(s); });
        getField(StrL("nextReviewAt"), state.nextReviewAt, [](Str s) { return ParseInt64(s); });
        getField(StrL("reviewCount"), state.reviewCount, [](Str s) { return ParseInt(s); });

        FlashcardStudyDoc::StateEntry entry;
        entry.key = key;
        entry.state = state;
        outStates->Append(entry);

        // valueEnd sits ON the '}' that closes the state object; step PAST it
        // before looking for the ',' that separates entries. Comparing the '}'
        // itself to ',' broke the loop, so only the FIRST state of a study file
        // was ever loaded and every other card came back as "new".
        valueEnd = Str(valueEnd.s + 1);
        valueEnd = SkipWsLeft(valueEnd);
        if (!valueEnd || valueEnd.s[0] != ',') {
            break;
        }
        afterStates = Str(valueEnd.s + 1);
    }

    return true;
}

// Load flashcard study state from external JSON file
static char* ParseJsonDocNameDup(Str json);
static Str FlashcardStudyAdoptByName(const char* filePath, Str dstPath);

// parse a study JSON (version + states) into doc; shared by StudyLoad and the
// manual resync. Ensures the sorted-by-key invariant.
void FlashcardStudyParseJsonInto(Str json, FlashcardStudyDoc& doc) {
    auto findAnyChar = [](Str s, Str chars) -> int {
        for (int i = 0; i < len(s); i++) {
            if (str::IndexOfChar(chars, s.s[i]) >= 0) {
                return i;
            }
        }
        return -1;
    };

    // Try to extract version
    int verIdx = str::IndexOf(json, StrL("\"version\""));
    if (verIdx >= 0) {
        Str afterVer = Str(json.s + verIdx + len(StrL("\"version\"")));
        str::TrimWSInPlace(afterVer, str::TrimOpt::Left);
        if (afterVer && afterVer.s[0] == ':') {
            afterVer = Str(afterVer.s + 1);
            str::TrimWSInPlace(afterVer, str::TrimOpt::Left);
            int verEndIdx = findAnyChar(afterVer, StrL(",\n}"));
            if (verEndIdx >= 0) {
                Str verStr = Str(afterVer.s, verEndIdx);
                str::TrimWSInPlace(verStr, str::TrimOpt::Both);
                doc.version = ParseInt(verStr);
            }
        }
    }

    ParseJsonObject(json, &doc.states);
    // Ensure sorted-by-key invariant for binary search.
    FlashcardStudySortStates(doc.states);
    FlashcardStudyVerifySorted(doc.states, "FlashcardStudyParseJsonInto");
}

FlashcardStudyDoc FlashcardStudyLoad(const char* filePath) {
    logf("[fc] FlashcardStudyLoad - loading from %s\n", Str(filePath));
    FlashcardStudyDoc doc;
    doc.version = 1;

    if (!filePath) {
        return doc;
    }

    TempStr studyPath = FlashcardStudyPath(filePath);
    if (!studyPath) {
        return doc;
    }

    // entry name inside the .tmt container: study/<md5>.json
    TempStr entryName = fmt("study/%s", FlashcardStudyFileNameTemp(filePath));

    // 1) container wins (canonical store): read verbatim from the .tmt file.
    Vec<u8> bytes;
    Str json;
    if (sidecar::SidecarRead(entryName.s, bytes)) {
        json = Str(reinterpret_cast<const char*>(bytes.els), (int)bytes.len);
    }
    // 2) frozen loose legacy fallback (read-only, never written back).
    if (!json) {
        json = file::ReadFile(Str(studyPath));
    }
    if (!json) {
        // s64-R9o: when the legacy override is unset, per-book files moved to
        // <root>\study — probe the OLD default location read-only as a
        // fallback before the by-name adopt (NO mass migration of files)
        Str custom = gGlobalPrefs->flashcardStudyDir;
        if (!(custom && len(custom) > 0)) {
            TempStr legacyDir = GetPathInAppDataDirTemp(StrL("FlashcardStudy"));
            TempStr legacyPath = path::JoinTemp(legacyDir, FlashcardStudyFileNameTemp(filePath));
            json = file::ReadFile(Str(legacyPath));
            if (json) {
                logf("[fc] FlashcardStudyLoad - read fallback from legacy '%s'\n", Str(legacyPath));
            }
        }
    }
    if (!json) {
        // no history under this md5: the book may have been MOVED on disk
        // (path changed, base name kept). Try to ADOPT a study JSON saved
        // under the old path that carries this book's base name
        json = FlashcardStudyAdoptByName(filePath, Str(studyPath));
        if (!json) {
            // still nothing: no legacy file (may have been deleted or never
            // existed on a new machine) — adopt from the profile store which
            // can hold the states synced from another machine
            ProfileDataGetStudyDoc(filePath, doc);
            // Profile states are NOT sorted; enforce the invariant before return.
            FlashcardStudySortStates(doc.states);
            FlashcardStudyVerifySorted(doc.states, "FlashcardStudyLoad:profile-only");
            logf("[fc] FlashcardStudyLoad - profile-only adopt: %d entries\n", len(doc.states));
            return doc;
        }
    }

    FlashcardStudyParseJsonInto(json, doc);
    // merge into the profile ALWAYS (not only on save): two machines converge
    // on the newest state per card key as soon as they load a book
    ProfileDataMergeStudyDoc(filePath, doc);

    // Ensure states are sorted by key for binary search lookups.
    // The JSON object order is not guaranteed; we sort in-place after load.
    FlashcardStudySortStates(doc.states);
    FlashcardStudyVerifySorted(doc.states, "FlashcardStudyLoad:file");

    logf("[fc] FlashcardStudyLoad - loaded %d entries\n", len(doc.states));
    return doc;
}

// Extract a "field": "..." string value from a study JSON (unescape \" and
// \\). Returns nullptr when the field is missing (legacy files written before
// the field existed).
char* FlashcardStudyParseJsonStringFieldDup(Str json, Str fieldName) {
    TempStr quotedT = fmt("\"%s\"", fieldName);
    Str quoted = Str(quotedT);
    int idx = str::IndexOf(json, quoted);
    if (idx < 0) {
        return nullptr;
    }
    Str s = Str(json.s + idx + len(quoted));
    str::TrimWSInPlace(s, str::TrimOpt::Left);
    if (!s || s.s[0] != ':') {
        return nullptr;
    }
    s = Str(s.s + 1);
    str::TrimWSInPlace(s, str::TrimOpt::Left);
    if (!s || s.s[0] != '"') {
        return nullptr;
    }
    s = Str(s.s + 1);
    char buf[512];
    int n = 0;
    while (n < dimofi(buf) - 1 && s.s[0] && s.s[0] != '"') {
        char c = s.s[0];
        if (c == '\\' && len(s) > 1) {
            s = Str(s.s + 1);
            char e = s.s[0];
            if (e == 'n') {
                c = '\n';
            } else if (e == 't') {
                c = '\t';
            } else {
                c = e; // covers \" and \\ (other escapes copied as-is)
            }
        }
        buf[n++] = c;
        s = Str(s.s + 1);
    }
    buf[n] = 0;
    return str::Dup(Str(buf, n)).s;
}

static char* ParseJsonDocNameDup(Str json) {
    return FlashcardStudyParseJsonStringFieldDup(json, StrL("docName"));
}

// RESYNC (automatic): no study JSON exists under filePath's md5, so the book
// was probably MOVED on disk (path changed, base name kept). Adopt the study
// JSON whose saved docName equals this book's base name: rename it to the
// current md5 path and hand its contents back to the caller. When several
// files match (same base name in different folders), the newest wins and all
// matches are logged.
static Str FlashcardStudyAdoptByName(const char* filePath, Str dstPath) {
    TempStr docName = path::GetBaseNameTemp(Str(filePath));
    if (!docName || !dstPath) {
        return nullptr;
    }
    TempStr dir = FlashcardStudyDir();
    TempStr pattern = path::JoinTemp(dir, StrL("*.json"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pattern))), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return nullptr;
    }
    TempStr bestFile = nullptr;
    FILETIME bestTime{};
    bool found = false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        TempStr file = path::JoinTemp(dir, ToUtf8Temp(WStr(fd.cFileName)));
        Str json = file::ReadFile(Str(file));
        if (!json) {
            continue;
        }
        char* name = ParseJsonDocNameDup(json);
        if (!name) {
            continue;
        }
        bool match = str::EqI(Str(name), Str(docName));
        ::free(name);
        if (!match) {
            continue;
        }
        logf("[fc] StudyLoad - RESYNC candidate: '%s' matches '%s'\n", Str(file), Str(docName));
        if (!found || CompareFileTime(&fd.ftLastWriteTime, &bestTime) > 0) {
            found = true;
            bestTime = fd.ftLastWriteTime;
            bestFile = file;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!found) {
        return nullptr;
    }
    // rename the old-md5 file to the CURRENT md5 path, then read it back
    BOOL ok =
        MoveFileExW(CWStrTemp(ToWStrTemp(Str(bestFile))), CWStrTemp(ToWStrTemp(dstPath)), MOVEFILE_REPLACE_EXISTING);
    if (!ok) {
        logf("[fc] StudyLoad - RESYNC ERROR: failed to rename '%s' (lastError=%u)\n", Str(bestFile),
             (unsigned)GetLastError());
        return nullptr;
    }
    logf("[fc] StudyLoad - RESYNC: adopted '%s' for '%s' (book moved on disk)\n", Str(bestFile), Str(docName));
    // re-save under the CURRENT path so the JSON's docPath (the sync-marker
    // source) stops pointing at the old location
    {
        Str adoptedJson = file::ReadFile(dstPath);
        if (adoptedJson) {
            FlashcardStudyDoc adopted;
            FlashcardStudyParseJsonInto(adoptedJson, adopted);
            FlashcardStudySave(filePath, adopted);
        }
    }
    return file::ReadFile(dstPath);
}

// RESYNC (manual, from the Config window): re-point an existing study JSON
// (its old md5 file name) at a new PDF path — the classic case is a book
// RENAMED on disk, where even the base name changed and the automatic
// adopt-by-docName cannot find it. Parses the old file, Save() rewrites it
// under the new md5 with a fresh docName, then the old file is deleted.
bool FlashcardStudyResync(const char* jsonPath, const char* newPdfPath) {
    if (!jsonPath || !newPdfPath) {
        return false;
    }
    Str json = file::ReadFile(Str(jsonPath));
    if (!json) {
        logf("[fc] RESYNC ERROR: cannot read '%s'\n", Str(jsonPath));
        return false;
    }
    FlashcardStudyDoc doc;
    FlashcardStudyParseJsonInto(json, doc);
    FlashcardStudySave(newPdfPath, doc);
    // delete the old file unless Save() already replaced it in place
    TempStr newPath = FlashcardStudyPath(newPdfPath);
    if (newPath && !str::Eq(Str(jsonPath), Str(newPath))) {
        DeleteFileW(CWStrTemp(ToWStrTemp(Str(jsonPath))));
    }
    logf("[fc] RESYNC: '%s' -> '%s' (%d states)\n", Str(jsonPath), Str(newPdfPath), len(doc.states));
    return true;
}

// Scan the study dir and summarize every *.json into out: name, card count,
// due count and last-review time. Sorted by lastReviewedAt (most recent
// first) so the Config window leads with the book the user is actually
// reviewing.
int FlashcardStudyListDocs(Vec<FlashcardStudyDocInfo>& out) {
    out.Reset();
    TempStr dir = FlashcardStudyDir();
    TempStr pattern = path::JoinTemp(dir, StrL("*.json"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pattern))), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        logf("[fc] FlashcardStudyListDocs - no study files in '%s'\n", Str(dir));
        return 0;
    }
    i64 now = (i64)time(nullptr) * 1000;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        TempStr file = path::JoinTemp(dir, ToUtf8Temp(WStr(fd.cFileName)));
        Str json = file::ReadFile(Str(file));
        if (!json) {
            continue;
        }
        FlashcardStudyDocInfo info{};
        info.fileName = str::Dup(ToUtf8Temp(WStr(fd.cFileName))).s;
        info.docName = ParseJsonDocNameDup(json);
        info.docPath = FlashcardStudyParseJsonStringFieldDup(json, StrL("docPath"));
        Vec<FlashcardStudyDoc::StateEntry> states;
        ParseJsonObject(json, &states);
        info.totalCards = len(states);
        for (int i = 0; i < len(states); i++) {
            const FlashcardStudyState& st = states[i].state;
            if (st.rating != 0 && st.nextReviewAt <= now) {
                info.dueCount++;
            }
            if (st.lastReviewedAt > info.lastReviewedAt) {
                info.lastReviewedAt = st.lastReviewedAt;
            }
        }
        if (!info.docName) {
            // legacy JSON without docName: show the md5 base so the row is
            // still identifiable
            info.docName = str::Dup(Str(info.fileName ? info.fileName : "")).s;
        }
        // sync marker: 1 = PDF found at the saved path, 2 = missing
        // (moved/renamed), 0 = legacy file without docPath (unknown)
        if (info.docPath && len(info.docPath) > 0) {
            info.syncStatus = file::Exists(Str(info.docPath)) ? 1 : 2;
        }
        TempStr syncStr =
            info.syncStatus == 1 ? StrL("ok") : (info.syncStatus == 2 ? StrL("MISSING") : StrL("unknown"));
        logf("[fc] StudyListDocs - %s: name='%s' cards=%d due=%d last=%lld sync=%s\n",
             Str(info.fileName ? info.fileName : "?"), Str(info.docName ? info.docName : "?"), info.totalCards,
             info.dueCount, info.lastReviewedAt, Str(syncStr));
        out.Append(info);
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    // merge profile-only books (study states live in the profile, no json file)
    // into the list, deduped by docPath against the json-derived rows; syncStatus
    // method unchanged. Config semantics preserved — only profile-only rows added.
    Vec<FlashcardStudyDocInfo> profileBooks;
    ProfileDataListBooks(profileBooks);
    for (int i = 0; i < len(profileBooks); i++) {
        FlashcardStudyDocInfo& pb = profileBooks[i];
        bool present = false;
        if (pb.docPath && len(pb.docPath) > 0) {
            for (int j = 0; j < len(out); j++) {
                if (out[j].docPath && len(out[j].docPath) > 0 && str::EqI(Str(pb.docPath), Str(out[j].docPath))) {
                    present = true;
                    break;
                }
            }
        }
        if (present) {
            ::free(pb.fileName);
            ::free(pb.docName);
            ::free(pb.docPath);
        } else {
            out.Append(pb);
        }
    }

    // sort by lastReviewedAt desc (insertion sort: the list is small)
    for (int i = 1; i < len(out); i++) {
        FlashcardStudyDocInfo key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].lastReviewedAt < key.lastReviewedAt) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = key;
    }
    logf("[fc] FlashcardStudyListDocs - %d document(s) in '%s'\n", len(out), Str(dir));
    return len(out);
}

// SM-2 algorithm (lite version) for spaced repetition
// rating: 1=Again, 2=Hard, 3=Good, 4=Easy
// stars: card's importance level (0..3). Default 2 = no transient effect.
// The star level creates a TRANSIENT effective ease used ONLY for Good/Easy
// interval computation: effectiveEase = clamp(storedEase + (2 - level) * 0.15, 1.3, 2.5).
// - Level 3 (important): -0.15 -> shorter interval (review sooner)
// - Level 2 (default): 0 -> no change (backward compatible)
// - Level 1: +0.15 -> longer interval
// - Level 0 (dash): +0.30 -> longest interval
// The STORED easeFactor is NEVER modified by the level (classic SM-2 updates apply).
// Hard/Again intervals are NOT affected by the level (they ignore ease entirely).
void FlashcardSm2Update(FlashcardStudyState& state, int rating, int stars) {
    logf("[fc] FlashcardSm2Update - rating=%d interval=%d ease=%.2f stars=%d\n", rating, state.interval, state.easeFactor, stars);
    i64 now = (i64)time(nullptr) * 1000; // milliseconds since epoch

    state.rating = rating;
    state.lastReviewedAt = now;
    state.reviewCount++;

    // Compute transient effective ease for Good/Easy interval computation
    // delta = (2 - level) * 0.15, clamped to [1.3, 2.5]
    float effectiveEase = state.easeFactor;
    if (rating == 3 || rating == 4) { // Good or Easy
        float delta = (2.0f - (float)stars) * 0.15f;
        effectiveEase = state.easeFactor + delta;
        // Clamp to SM-2 bounds [1.3, 2.5]
        if (effectiveEase < 1.3f) effectiveEase = 1.3f;
        if (effectiveEase > 2.5f) effectiveEase = 2.5f;
    }

    if (rating == 1) { // Again
        state.interval = 0;
        state.easeFactor = std::max(1.3f, state.easeFactor - 0.2f);
    } else if (rating == 2) { // Hard
        state.interval = std::max(1, (int)((float)state.interval * 1.2f));
        state.easeFactor = std::max(1.3f, state.easeFactor - 0.15f);
    } else if (rating == 3) { // Good
        if (state.interval == 0) {
            state.interval = 1;
        } else {
            state.interval = std::max(1, (int)((float)state.interval * effectiveEase));
        }
        // easeFactor unchanged
    } else if (rating == 4) { // Easy
        if (state.interval == 0) {
            state.interval = 1;
        } else {
            state.interval = std::max(1, (int)((float)state.interval * effectiveEase * 1.3f));
        }
        state.easeFactor += 0.15f;
    }

    // Clamp stored ease factor to the SM-2 range [1.3, 2.5]
    state.easeFactor = std::max(1.3f, std::min(2.5f, state.easeFactor));

    state.nextReviewAt = now + (i64)state.interval * 86400000LL; // interval days * 24*60*60*1000

    logf("[fc] FlashcardSm2Update - new interval=%d ease=%.2f (effective=%.2f)\n", state.interval, state.easeFactor, effectiveEase);
}
