# TODO

1. Open work ONLY.
2. Completed features/fixes live in [LOG.md](LOG.md) (per-session) + [CHANGELOG.md](CHANGELOG.md) (per-release).
3. User manual-test items = items only the user can validate.
4. Housekeeping (2026-10-20, s36-ae; re-triaged s36-at, s36-cu/cv): all `[x]` blocks archived — details live in LOG per session entry; this file lists open work only.

## USER validation queue

Items ONLY the user can verify live (real book / real build). Flat list; details in LOG per session.

- [ ] Shift+S capture tool (s39): rect capture at doc DPI → clipboard on a real book; auto-exit, ESC cancel, doc-close reset.
- [ ] Capture persistence: capture lifetime/behavior on a real book (no save-to-file yet — see Capture residual).
- [ ] Repair Document File (s42): right-click flagged PDF → Repair → badge gone, same filename, no `.repair-tmp` leftovers; reopen → still opens fine, warnings absent (LOG s42 steps).
- [ ] Repair flow verify: after repair, reopen file and confirm warnings stay absent; report which warnings (if any) survive via Show Errors.
- [ ] TOC Reorder crash path (s54-b / s52 / s53): selected bookmark + click items + Reorder toggle on real build/machine.
- [ ] Bookmark ghost-delete (s62): delete ghost bookmark + Ctrl+S once → ghost must vanish permanently; rename Enter (s61, watch `IDOK rawEditLen` log) + rename popup dark theme.
- [ ] Profile Sync dialog dark+light (s36-bn/bp/cs): theme bg/brush fix landed 2026-11-04 — verify on real build.
- [ ] Profile Backup dialog (fixed 2026-11-04, user verify): FillRect COLOR_WINDOW + brushes → theme bg.
- [ ] ImageSaveCropResize dialog (fixed 2026-11-04): `GetSysColorBrush(COLOR_BTNFACE)` erase/brush/class bg → theme color; verify dark + light.
- [ ] Profile dialogs dark (s36-cs original set): launch dark, open each dialog, all controls dark bg + readable text (7 P2.5 rows previously verified).
- [ ] Profile Sync dark cascade (s40): import/cloud-revert windows — theme check on real build.
- [ ] Storage unification Set Folder picker end-to-end (s64-R9o): Set Folder (FOS_PICKFOLDERS) → profileDataDir set → next-launch migration via ProfEnsureProfileDirAndMigrate; Sync dialog visuals (dialog visuals = user live check; 2 click attempts missed Home Sync target); reading-sidecar migration on first autoscroll tick (not exercised by probe).
- [ ] Flashcard Ctrl+Tab attribution (s64-R9n): study tick + rate credit the card's OWNING WindowTab (studyOrder[curIdx].tab), not the focused tab; verify with Ctrl+Tab mid-study on a real book. [verified code state: study tick/rate credit the OWNING tab: src/Commands_Flashcard.cpp:2144 passes e.tab, src/FlashcardStats.cpp:301 + :309 use the owning tab's window group and file path.]
- [ ] RandomOrder default feel (s64-R9q, fresh settings): verify default random-order behavior on a fresh settings/profile.
- [ ] Signalled from T2 census 2026-12-16 (T2 fixed correctly already; T1 fix for a future T1 agent): Repair Document File has NO pipe-drivable control command, so repair+replace is asserted only as (engine errors >= 1) + (command exists) — the actual re-serialize/swap/reload is NOT tested anywhere (`tests/ad-hoc-repair-replace.ts:3-8` self-declares this "honest gap"). Correct behavior is documented in that file (EngineMupdfSaveUpdated garbage=2/clean=1/non-incremental -> `.repair-tmp` -> MoveFileExW -> ReloadDocument). Fix: add a `TestRepair` `-dbg-control` command that drives HandleCmdRepairDocumentFile headlessly so repair+replace gets an E2E assertion.
- [ ] Signalled from T2 census 2026-12-16: `ad-hoc-jpeg-decode.ts` repro JPEGs live under `C:\Users\kjk\OneDrive\!sumatra\bugs` (private) and the test SKIPs anywhere else (`tests/ad-hoc-jpeg-decode.ts:17-19`). Fix: commit a small photographic JPEG fixture under `tests/fixtures/` so the decode test runs on any machine.
- [ ] Signalled from T2 census 2026-12-16 (area tabs/home/toolbar): `ad-hoc-update.ts` is not hermetic — it launches the release exe, downloads over the network, self-replaces the exe, and relaunches. Fix: split into a deterministic headless test (mocked transport) + an opt-in live e2e gated behind a `--live` flag.
- [ ] Signalled from T2 census 2026-12-16: `ad-hoc-tab-menu.ts` does not verify that the app's `-appdata` isolation actually isolates from the real profile. Fix: add a test asserting the real `tumatraPDF-data_1.json` is unchanged after a launch in a temp profile.
- [ ] Signalled from T2 census 2026-12-16: `ad-hoc-profile-live-writes.ts` documents its own honest-coverage gap but never fails on the missing doc row (the assert is deliberately a log). Fix: hard-assert the row is present OR register the file as a waived honest-coverage probe in the suite.
- [ ] Signalled from T2 census 2026-12-16: `ad-hoc-comprehensive.ts` / `ad-hoc-button-test.ts` / `ad-hoc-visibility-test.ts` / `ad-hoc-main-toolbar.ts` are exploratory probes that print to console and never fail — they are NOT regression tests. Fix: convert them to real assertions or move them to a dedicated `tests/exploratory/` directory with a header stating they are diagnostic, not gate-passing tests.
- [ ] Signalled from T2 census 2026-12-16 (fc/sessions area): `ad-hoc-fc-filter-crash.ts:3-5` treats a 10 s timeout (exit 143) as SUCCESS — any hang (deadlock, unrelated modal, blocked pipe) also exits 143 and passes, so the probe cannot distinguish "blocked at the expected modal" from "wedged". Fix: require the filter dialog window to exist (FindWindow by title/class) and/or the count-only scan log line before counting a timeout as success.
- [ ] Signalled from T2 census 2026-12-16: `ad-hoc-profile-backups-open.ts:4` sends `CMD_PROFILE_BACKUPS = 527`, but the runtime id is 532 (`src/Commands.h:343`). The test drives the wrong command (or is dead). Fix: align the test id to 532.
- [ ] Signalled from T2 census 2026-12-16: `ad-hoc-bookmark-reorder.ts:3-6` documents that the in-session GetToc tree is cached and does NOT reflect a move until reload, so reorder is verified only after a fresh reopen — masking a live-state bug. Fix: a bookmark move should mutate/invalidate the in-session outline tree so the live view reflects it immediately.
- [ ] Signalled from T2 census 2026-12-16: `ad-hoc-home-verify.ts:119-121` asserts `borderMismatches > 0` at month boundaries — codifying a heatmap rendering imperfection as success (fixing the rendering would fail the test). Fix: assert 0 after a rendering fix, or report the count only.
- [ ] Highlight boost (s64-R9k).
- [ ] HOME shipped s63: deep-scroll depth visual on real history (`-for-testing` has 0 files → `maxScrollY ≈ 0`; deep scroll UNTESTED); per-size check, empty vs populated.
- [ ] FC-X1 cross-page clozes (s36-m): user test on a real book (2-page passage).
- [ ] Image batch writeback s32-B: manual File > Save after an in-memory writeback to confirm on-disk persistence on a real book.
- [ ] Two Columns v2 autoscroll TC2 (s35): real book — autoscroll acceptance over TC2 (1L→1R→2L→2R, no jump), drag speed, OCR text selection per column (s35 fixes code-verified + E2E PASS — LOG s35/s36-l).
- [ ] BUG-3 remaining cases (s36-bw): user's exact steps (file + item) to reproduce anything still dead in the right-click image context menu.
- [ ] BUG-4 contrast one-shot (s36-az): first trim-config open after launch — does the contrast overlay still vanish? (Fix v2 deployed 2026-09-22; note: 2026-10-25 report was a separate save-reload wipe, FIXED.)
- [ ] TOC-first / torn sync s45/s46 (session-tabs): closed books not correctly removed from session — awaiting user validation (s45 pre-sync + s46 7 latent sync bugs).
- [ ] Flashcards — user live tests (queue): Filter window + global session (cross-tab jumping, per-book saves); List panel visual on real books; Settings window (folder picker + Drive backup, clear-selected, dark theme); bookmark-mirror on real TOC books (test PDF has none — automated test skipped the mirror).
- [ ] Flashcards — user live tests (s36-az batch): study-time + cards totals format on a real book; session-timer trio (checkbox/minutes edit/progress line/expiry beep+overlay) visual on light+dark; flashcard toolbar single centered labels + checked=bold+underline (no white face); home hides fc/arch toolbars and restores them.
- [ ] Stats: USER visual review — `tests/tmp/s36-f1-grid.png` + `s36-f1-graph.png` (dark); LIGHT theme pair added but UNVERIFIED (user: dark first, light later).
- [ ] Ctrl+click flashcard highlight opens List (s34-b): ctrl+click detects `TumatraPDF-Flashcard` author → sidebar; needs a book with flashcard highlights.
- [ ] s34-g user validation: Arch Measure Radius + Ref Line UX, resize-enlarge on a real book, flicker-free drag confirm (shipped + E2E 2026-10-11).
- [ ] TAB SYSTEM (s36-bu→s36-co, LOG): all dev done — revalidation on a real book.
- [ ] Design rules partial: TBSTYLE_EX_MIXEDBUTTONS (`Toolbar.cpp:2931/:3072`, `FlashcardToolbar.cpp:482`) + custom-draw POSTPAINT centering shipped — visual verify pending.
- [ ] Crop Align s64-R8 + s64-R9: Page Crop box cut == drawn region + nomacs overlay visual; GUI rotate-drag draws diagonal box + rotated handles (vision check).

- [ ] Loading fix (s64): on real launch confirm instant window with heavy books + logo-dots pulsing + white progress bar; evidence tests/tmp/s64/loading-heavy-*.png (dbg64; users get it via v1.0.19).
- [ ] Focus-refocus freeze observation (NOT reproduced): with study:on, switching to another app window and coming back froze the window ONCE; it could not be reproduced afterwards (the user is watching for a recurrence). The v1.0.22 fixes (the O(N^2) render-cache paint, the prewarm cap) already landed. Observe for recurrence on real build.
- [ ] Auto-update end-to-end proof: the installed v1.0.24 must show the "Install and relaunch" button (Help > Check for updates) and install/restart the next release; the automatic daily path must install silently. The code fix shipped in v1.0.22; the end-to-end proof is still open.

## Release gate (before every version tag)

- [ ] `README.es.md` re-synced with `README.md`: `bun scripts/readme-sync.ts` exits 0; new/renamed features translated, tool names left in English, `Última actualización` line + `<!-- readme-sync -->` token refreshed with `--update`.

## In progress / next

- [ ] Adaptive prewarm on a lighter machine (s64-R9p): warm jobs untested (dev box memory-degraded); verify no burden on a weaker machine / N degrade. LOG s90: the cross-tab background positioning now also switches the background tab to the card's PAGE.

### Autoroller

Same as autoscroll: reuse the SAME autoscroll toolbar button (with its `+` and `-` speed modifiers). A right-click on that button opens a dropdown with the option `Autoroller`, which REPLACES the `Autoscroll` button.

How it works:
when activated, draw a horizontal line across the FULL width of the screen, at the top of the screen. The line descends smoothly (per the speed) to the bottom of the screen; when it reaches the bottom of the viewport it reappears at the top and the cycle restarts.
While the line descends, ABOVE the line we render the CONTINUATION of the current page, with a 10px offset (to be made configurable somewhere) so the last line of text is not bitten; the render is STATIC, as if we were unrolling a parchment with the next page above the page we are reading.

Goal:
this other mode will probably work better on e-readers, and it removes the screen-moves-up effect that can cause vertigo in some people.

This system, like autoscroll, must be sensitive to the `Trim` and `Two Columns` settings. It must also predict the correct `ETA` calculation.

It will basically use the same commands too. F9 for start/stop, F7 decreases the speed, F8 increases it, Ctrl pauses, and it counts the time into the profile.

pdf
|1.pagina1|
|2.pagina1|
|3.pagina1|
|4.pagina1|
|5.pagina1|
===========
|1.pagina2|
|2.pagina2|
|3.pagina2|
|4.pagina2|
|5.pagina2|
===========
|1.pagina3|
|2.pagina3|
|3.pagina3|
|4.pagina3|
|5.pagina3|

viewport_step1 (visão do usuario - dependendo do ZOOM)
|2.pagina1|
|3.pagina1|
|4.pagina1|

autoroller=on ↓:
___________→|5.pagina1|→|5.pagina1|→|5.pagina1|→__________ →|3.pagina2|→|3.pagina2|→|3.pagina2|
|2.pagina1|→___________→|=========|→|=========|→|=========|→___________→|4.pagina2|→|4.pagina2|
|3.pagina1|→|3.pagina1|→___________→|1.pagina2|→|1.pagina2|→|1.pagina2|→___________→|5.pagina2|
|4.pagina1|→|4.pagina1|→|4.pagina1|→___________→|2.pagina2|→|2.pagina2|→|2.pagina2|→___________

user scrolou pra cima ↑:
→|3.pagina2|→|3.pagina2|→|3.pagina2|→__________ →|5.pagina1|→|5.pagina1|→|5.pagina1|→___________→|5.pagina1| (linha para no topo do documento)
→|4.pagina2|→|4.pagina2|→___________→|=========|→|=========|→|=========|→___________→|2.pagina1|→|2.pagina1|
→|5.pagina2|→___________→|1.pagina2|→|1.pagina2|→|1.pagina2|→___________→|3.pagina1|→|3.pagina1|→|3.pagina1|
→___________→|2.pagina2|→|2.pagina2|→|2.pagina2|→___________→|4.pagina1|→|4.pagina1|→|4.pagina1|→|4.pagina1|
___
representação visual de continuidade de páginas e recorte da viewport;
imagine que estamos vendo as páginas em continuidade por uma vista lateral, rotacionando a 90º. como se fossem páginas em sequencia em cima de uma mesa onde estamos vendo de forma lateral.

Viewport:
|user view|
|pag1========|pag2========|pag3========|pag4========|pag5========| Pages

Autoroller:on:

|user view|
|pag1========|pag2========|pag3========|pag4========|pag5========| Pages

       |`A`|user view2| → `AR`
|user view1|
|pag1========|pag2========|pag3========|pag4========|pag5========| Pages

                  |`A`|user view2| 
       |    user view1|
|pag1========|pag2========|pag3========|pag4========|pag5========| Pages

                             |`A`|user view2| 
                  |    user view1|
|pag1========|pag2========|pag3========|pag4========|pag5========| Pages

                                        |`A`|user view2| 
                             |    user view1|
|pag1========|pag2========|pag3========|pag4========|pag5========| Pages

`A` → offset (evitando perder/cortar) a ultima frase
`AR` → autoroller: desenrolando user view2 (render progressivo) top→bottom na tela

Pages: sensivel a outras ferramentas: `Trim`, `Two Columns`, `Selection`, Flashcard making.

        _______________________________________
       /                                      /
      /                                      /
     /                                      /
    /                                      /
   /                                      / ← viewport normal
  /                                      /
 /                                      /
/pag5                                  /
______________________________________/

autoroller:on
        ___/-----------------------------------/
       /  /↓tela2 sobrepondo progressivamente /
      /  /___________________________________/ ←linha descendente
     /                                      /
    /                                      /
   /                                      /
  /                                      /
 /                                      /
/pag5                                  /
______________________________________/

        ___/-----------------------------------/
       /  /↓tela2 sobrepondo progressivamente /
      /  /                                   /
     /  /pag6                               /
    /  /___________________________________/←linha descendente
   /                                      /
  /                                      /
 /                                      /
/pag5                                  /
______________________________________/

mouse scroll pra cima ↑↑↑↑↑:
        ___/-----------------------------------/
       /  /pag6      ↑tela2                   /
      /  /___________________________________/ ←linha ascendente
     /                                      /
    /                                      /
   /                                      /
  /                                      /
 /                                      /
/pag5                                  /
______________________________________/

        ______/---------------------------------/ (linha chegou no topo, a pag 5 que era tela1
       /     /                                 /   passa a ser uma tela2 de altura total)
      /     /                                 /
     /     /                                 /
    /     /                                 /
   /     /                                 /
  /     /                                 /
 /     /                                 /
/pag4 /pag5                             /
_____/_________________________________/

        ______/---------------------------------/
       /     /                                 /
      /     /                                 /
     /     /                                 /
    /     /                                 /
   /     / pag5 ↑ ↑ ↑                      /
  /     /_________________________________/ (pag 5 como tela2, diminui de baixo pra cima, exibindo a tela1 - pag4, por baixo)
 /                                       /
/pag4                                   /
_______________________________________/

**Status (2026-12-14)**: IMPLEMENTED - landed on `main`. The continuation is a VIRTUAL SUB-WINDOW: the normal render is repeated with the viewport shifted one viewport ahead, clipped to the band above the descending line (no bitmap overlay). The line sits EXACTLY on the render's cut edge (one origin) and is drawn in peru (#CD853F) in both themes; the offset `A` lives above the revealed content (the last sentence is never cut). The cycle advances ONE viewport height per cycle (a page boundary is crossed by itself in the continuous layout). Proven by `tests/ad-hoc-autoroller.ts`: the pixel proof with the grid fixture (the cells' colors decode to the exact position - the zoom case reads the cells one viewport below, the two-columns case the warm column on the left, the 8-page case an advance of exactly one viewport) + the pre-jump/post-jump pixel-for-pixel equivalence.

### Study preload

- [ ] Flashcard study preload: pre-load next cards' pages/annots during study=on (esp. cross-doc session) to cut card-to-card load time; ADAPTIVE lookahead (budget by measured render time; low-priority background; caps so weak machines not burdened). P1+P2 shipped s64-R9p (EWMA-driven N, BELOW_NORMAL worker, epoch invalidation, caps, silent N=0 degrade; probe mechanism-verified; warm jobs untested — dev box memory-degraded). P3 = opt-in setting only (`flashcardPreloadSessionBooks`, lazy-tab background load NOT implemented). LOG s90: cross-tab background scroll navigates the background tab to the card's virtual page before centering it. LOG s89: history sidecars now live in the `.tmt` container in the data root. Awaiting user live validation + lighter-machine check of warm-job path (see USER validation queue).

### Auditoria de otimizacao por guia PDF
vamos ler a referencia em PDF das 10 regras de código da nasa
`D:\1 Principal\4 Trabalhos\1 Projetos\00 EXECUTANDO\APPS\PDF Tools\10 rules of code.pdf`
vamos criar um plano de auditoria geral do código e identificar pontos de melhoria e redução de erros depois criar um plano de otimização do código com ordem de menor esforço/benefício.

## New bookmark-related open items

- [ ] **Bookmarks for documents WITHOUT an outline (user request, 2026-12-05)**: the bookmark button/command must stay VISIBLE and AVAILABLE even when the document has no TOC/outline, and creating the first bookmark must ADAPT the PDF so it can carry bookmarks (outline creation + the save path that persists it). Current gating to cite: `src/Menu.cpp:1905` and `src/Menu.cpp:2239` enable/disable the bookmark UI on `win->ctrl->HasToc()`; `src/CommandAvailability.cpp:693` + `:799` + `:804` HIDE the outline commands without a TOC; `src/SumatraPDF.cpp:8937` guards the outline panel on `HasToc()`. State the open technical question (MuPDF outline creation API + which save path persists a newly created outline — incremental vs full save) and the acceptance criteria (button visible+enabled; first bookmark works on a TOC-less PDF; the outline survives save/reopen).
## Tab system

Add a "Tab Group" button next to the main button at the top of the window, before the tabs begin (left of the document tabs). Goal: make the existing Tab Group dynamic. On click, show a dropdown listing the existing 'Tab groups'; clicking one closes all current documents and reopens all documents of the selected tab group; opening another document inside an open tab group auto-syncs (saves) for future sessions.

The app always restores the last tab group used by the user; if none exists, open `new`.

'Ctrl+n' opens a window with a `New` tab group — not synced. To save such a session as a tab group, add a `Save` button to the dropdown list; clicking it opens an editor/input to name the group; immediately after, the group auto-syncs on close or when documents are added to the session. Dragging a document out of a session removes it from that group automatically and moves it into a non-synced `new` tab group.

- [ ] Open (user action): TAB SYSTEM — all dev done s36-bu→s36-co (LOG), awaiting user revalidation on real book. Build 0/0; ad-hoc-tab-session.ts + ad-hoc-tab-session-e2e.ts + ad-hoc-tab-menu.ts PASS.

## Vertical tab list

Next to the minimize button, add a `🧾` button: show the list of open tabs as a vertical list, e.g.:

```
Tab1
Tab2
Tab3
```

Goal: make reading long file names easier. Clicking a tab in the list focuses that tab.

## Bugs open

- [ ] TOC Reorder / bookmark toolbar: click-nav FIXED (s51-d — WM_LBUTTONDOWN gated behind tocReorderMode, default OFF = pass-through); top bar (Add + Reorder toggle, accent underline when ON) DONE s51-e; rename/update/delete right-click-menu only. s52 crash FIXED (TOC custom-draw use-after-free; `IsTocItemInCurrentTree` guard + ReloadTocTree after OutlineEdit). s53 wedge FIXED (async debounced ReloadTocTree + O(1) ownerTree validity check). Build 0/0; regressions PASS. Details: LOG s51→s55. USER live validation pending — see queue.
- [ ] Session Tabs: closed books not correctly removed from session — [s45] MainWindowTabClosed pre-syncs active group on last-tab close; build 0/0, ad-hoc-tab-session PASS, ad-hoc-tab-menu PASS — awaiting USER validation (keep [ ]). ad-hoc-tab-session-e2e FAILS ("active is T1, expected GroupA") — pre-existing tab-group activation issue, unrelated to s85 (tab-session logic untouched). [s46] audited: 7 latent sync bugs fixed (RemoveTab choke point + suppression guard + MoveTab pinned guard + drag/reorder sync + boot-restore SaveSettings + SyncActiveGroupToEmpty suppression); #8 missing-file-at-restore = pending design decision (skip vs error). [code state: removal path covered (src/Tabs.cpp:159-194 RemoveTab → SyncActiveGroupToEmpty + UpdateActiveGroupAutoSave; src/Tabs.cpp:626-665 SyncActiveGroupToEmpty + post-close re-sync with IsMainWindowValid guard).]
- [ ] **BUG-3** right-click image context menu: s34 E2E confirmed Replace/Paint/Crop work + submenu visibility fixed; s36-ao live-checked the rest — `Image > Save` works, menus filter correctly, silent null-bitmap returns now notify (fdcafde). REMAINING: user's exact steps (file + item) to reproduce anything still dead — see queue.
- [ ] **BUG-4** Contrast × Trim Config ONE-SHOT vanish (first trim-config open after launch). Fix v2 (`EnsureContrastOverlayState` invariant + self-healing) deployed 2026-09-22 — awaiting user confirmation of the exact flow; `[contrast]` breadcrumbs in debug build. NOTE (s36-az): 2026-10-25 "contrast stopped working" = save-reload state wipe (FIXED — ReloadDocument preserves extras; LOG s36-az); if it still reproduces, it is a separate flow. [code state: self-healing invariant implemented (src/ContrastOverlay.cpp:132-150 EnsureContrastOverlayState) and called from trim-config save AND cancel paths (src/TrimConfigDialog.cpp:194, :223), plus doc load / reload / home paths.]
- [ ] **Ctrl+click flashcard highlight opens List** — implemented s34-b (Canvas ctrl+click detects `TumatraPDF-Flashcard` author → FlashcardSidebarShow; turns flashcard mode on if off). USER live-test pending — see queue.
- [ ] **s34-g user validation pending**: Arch Measure Radius + Ref Line UX, resize-enlarge on a real book, flicker-free drag confirm (shipped + E2E 2026-10-11) — see queue.
- [x] **Background-image drag blocks the page pan (user request, 2026-12-12) — FIXED 2026-12-16 (tiled-rule in IsFullPageImage: sum image rects >= 0.8*pageArea via non-blocking TryGetElements; tiled scans = 3-12 strips summing ~92%; LOG s103)**: in a scanned-book PDF (the page content is a background IMAGE) a click-and-drag on the background starts an image drag-out ("the click grabs the image as if it were being dropped somewhere") instead of panning the page. WANTED: a click on the background always pans the page, whether the background is an image or the page itself; the figure drag-out must stay only for a REAL figure inside a text page. CURRENT RULE: `IsFullPageImage` (src/Canvas.cpp) classifies a page as a scan when it has NO extractable text (then every image on it is a page background -> pan); a text PDF keeps the figure drag-out (s31; the same rule was shipped as fixed in s36-az item 5). THAT RULE MISSES THE USER'S CASE: a scanned book WITH an OCR text layer HAS text -> it is not classified as a scan -> the background image is still draggable; and the text extraction is LAZY (`HasTextForPage` only reads the engine's text cache, while `RequestTextExtraction` runs async from the Canvas WM_MOUSEMOVE), so a click without a prior hover (a touch tap, a synthetic probe) sees NotExtracted and falls back to the area rule for that click only. STATE THE OPEN QUESTION: which signal decides "this image IS the page background" (the 0.8 area ratio alone misses scans with margins/tiles; the OCR layer breaks the no-text rule) - candidates: (a) the image covers the page's content area (the area rule) REGARDLESS of the text layer, (b) the no-text rule plus an explicit user setting "always pan on the background", (c) the image is the page's only/first content and its bounds match the media box. ACCEPTANCE: on a scanned-book PDF (with AND without an OCR text layer) a click-drag on the background pans the page; a click-drag on a figure inside a text page still drag-outs that image; a probe covers both (the synthetic PDF needs /Encoding /WinAnsiEncoding or MuPDF extracts nothing silently, and the probe must post WM_MOUSEMOVE first to prime the lazy text cache).
- [ ] **Flashcard chapter label can stay hidden with study=on (user report, 2026-12-12)**: the floating chapter label (the pill with the previous chapter line + the current chapter line) did not appear while the flashcard study mode was on; it came back after a fullscreen (F11) round-trip back to windowed - i.e. any canvas WM_SIZE "unstuck" it. SUSPECTED MECHANISM: `UpdateChapterOverlayText` (src/FlashcardChapterPath.cpp:390) recomputes ONLY when the PHYSICAL page changed (`if (physPage == gLastPhysPage) return;` :422) and it HIDES the overlay when the TOC path is empty (:432-443) while caching that page. If the TOC tree is not ready yet when the flashcard mode turns on (the sidebar's tree is built asynchronously, and the fallback `tab->ctrl->GetToc()` can still be null), the overlay hides and NOTHING re-evaluates it until the page changes - so the label stays hidden for the whole study session. The F11 round-trip helps because the canvas WM_SIZE (Canvas.cpp:7539-7541) repositions the overlay and re-invalidates the canvas. NOTE: only ONE commit since v1.0.24 touched this file (`8044f27`, the Filter card counts) and the regression is not yet attributed - the repro needs the user's steps (the document + the exact sequence: study=on -> the label missing -> F11 -> it appears). STATE THE OPEN QUESTION: which events must invalidate the label's cache (the TOC arriving / the TOC being rebuilt / the flashcard mode toggling / the tab switching / the window mode changing) instead of keying it ONLY on the physical page. ACCEPTANCE: with study=on the label appears as soon as the TOC is available (no page change needed); it keeps following the study navigation (the per-card pages); a fullscreen round-trip does not change what the label shows; a probe covers the "the TOC arrives late" case (the label must appear without a page change).
- [ ] Revisar outros elementos com divergência .md vs PDF (padrão: PDF) — auditoria ampla ainda não feita; fixes pontuais desta sessão: home overlay + F (fullscreen).

## Planned features

## Image Occlusion cards — PLANNED (awaiting user decisions)

Boxes over images/diagrams as cards — same Highlight-annot + mask/reveal/rate pipeline as text clozes; only the DRAWING MODE at creation is new. 4 steps (IO-1 state `boxMode`+`pendingBoxes`; IO-2 canvas rubber-band before selection branches; IO-3 screen→page conversion like cloze rects; IO-4 `S` creates ONE Highlight with N quads, Esc/Box-off discards).

- [ ] **IO-D1** grouping: boxes session → 1 grouped card (recommended, matches Alt+multi-select) vs 1 card/box (Anki default)? — NOTE (s36-m): the cross-page cloze already ships this mechanism for multi-page (`FlashcardGroupToken` + `Flashcard::extraPages`); reuse it for box groups (same card, several rect groups on one page) instead of a second scheme.
- [ ] **IO-D2** mode entry: toolbar "Box" button only? key `B`? both?
- [ ] **IO-D3** scope: boxes cover image/diagram regions only (no text selection) — confirm.

## Flashcards

### Tests

- [ ] **FC-M1** tests: SM-2 (intervals/ease cap/relearn), study-JSON roundtrip, due filter — after Image Occlusion lands. See `FLASHCARD_ALGORITHM.md` (official SM-2 spec + the P0-P6 plan).

- [ ] **SM-2 completion**: the doc `FLASHCARD_ALGORITHM.md` exists at repo root: the official SuperMemo/SM-2 spec (with sources) + our scheduler map (file:line) + the completion plan. The plan is a PROPOSAL — nothing implemented yet. Real phases, in order: P0 test harness + deterministic clock seam + pure scheduler function (NOW BLOCKED: no deterministic clock seam today, `time(nullptr)` called directly, so reproducible scheduler test is impossible until P0 lands); P1 state schema v2 + v1→v2 migration; P2 faithful SM-2 core behind opt-in setting; P3 modern refinements as optional advanced settings; P4 session/queue integration; P5 UI feedback; P6 rollout. First real blocker: no deterministic clock seam (time called directly).
- [ ] **FC-M5** rate keys 1-4 have no visual hint (no rate buttons/tooltips on toolbar).

### Group / Ungroup / Duplicate

Toolbar replacing the redundant "Flashcards" title at the top of the List panel; Group / Ungroup / Duplicate buttons; Ctrl+hold multi-select of several list cards; Group merges the selected cards into ONE card; Ungroup dissolves a group back into its individual cards; Duplicate clones the selected card (independent copy + its own study state). Implementation anchors: `FlashcardGroupToken` (Flashcard.h:112), `Flashcard::extraPages` (Flashcard.h:38), `FlashcardCreateHighlightAnnot` (Flashcard.cpp:279), `FlashcardStudyPruneStates` (Flashcard.cpp:662). Open decisions: how the reverse mapping works from merged quads back to the original cards, what happens to the study state of merged cards (policy: keep primary / mark all new / average), whether grouping survives save/reload. Marked PLANNED / not implemented.

### Ranking (importance stars)

- [x] **Ranking (importance stars)** — SECOND PRIORITY of **v1.0.25** (the owner's definition: the release = the GitHub launch; the local build + the Compiled/ deploy are free). Status: **IMPLEMENTED** (the branch `feat/fc-ranking`, 11 commits: the format core, the control-protocol fix, the setter, the SM-2 modifier, the commands + the 7/8/9 keys, the toolbar group, the List column, the Filter selector, the session List + the tab switch, the cleanup), merged into the landing branch `feat/v1.0.25-landing` and LANDED on `main` as part of the v1.0.25 release; the gate FULL 17/17 green; the 41 probe tests pass (the P1-P8 groups, each with a fail-before). The cross-page regression (the setter recomputed the group token instead of preserving it) is fixed + proven by the new `ad-hoc-fc-crosspage-stars-save.ts` (a REAL save + reopen: the count stays 1, the extraPages stay 1, both pages keep the same `#<token>|3`).

**Spec (owner, 2026-12-13):**
- Levels 0..3 stars; the toolbar group `Ranking: [⭐][⭐⭐][⭐⭐⭐]` in the flashcard toolbar (`flashcards:on`), right after Reveal. Each button classifies the current card (1/2/3 stars) — the same as the shortcuts `7`/`8`/`9`.
- The group sits at the **LAST position of the flashcard toolbar, at the far right** (after every other button). Its title is a plain **Label "Ranking"** before the star buttons — NOT a toolbar button (no click, no hover, no truncation) and it must appear EXACTLY ONCE (no duplication with comctl's own painting).
- The button state follows the card: with `study:on` OR a card selected in the List (active), the matching button is ACTIVATED (the repo's checked-button pattern, `SetToolbarButtonCheckedState`; owner-drawn, so dark AND light). Clicking another ranking button RE-CLASSIFIES that card.
- The List panel gets a `⭐` column; the cell shows the level as a **NUMBER only** ("2", not "2/3") so it costs no horizontal space, and every column's header and cells must line up (the same x, the same width).
- The Filter dialog gets the ranking selector on **ONE line**: `Ranking: [ ] 0 | [ ] 1 | [ ] 2 | [ ] 3` (each level toggleable, all included by default, the state per tab, persisted across the dialog's reopen, never truncated).
- With `session study:on` the List lists the flashcards of ALL the SELECTED documents, and clicking a card of ANOTHER document switches the active tab to it and shows that card.
- **A card with NO ranking is a 2-star card, EVERYWHERE — including the ease modifier** (`effectiveEase` delta = `(2-level)*0.15` = 0). The cards of the documents created before this feature keep their exact scheduling; no migration, no rewrite (the old files stay byte-identical until the user changes a level on purpose).
- **Changing a level marks the document as MODIFIED**: the setter rewrites the annotation AUTHOR, so the app must use the canonical "document modified" path (the same one the other annotation edits use) → the "unsaved changes" alert appears and the user can save; until the save, the in-memory card has the new level and the file keeps the old.

**Plan (phase 1, 9 steps):** format core (the level + the parser) → the star setter (rewrites the author) → the SM-2 modifier → the commands + the accelerators → the toolbar group → the List column → the filter selector → the session List + the click tab-switch → the docs. The persistence: the level rides in the annotation AUTHOR after the existing cross-page group token (`TumatraPDF-Flashcard|<digit>`; the research recommends the ASCII pipe over the `§` — zero encoding risk). The level is ABSENT = 2 stars (the default), a malformed value = 2. Only 2 parsers change (the loader + the writer); the token/identity/content parsers stay untouched (the identity check stays `StartsWith`, never `Eq`; the annotation CONTENT stays empty). The SM-2 modifier is TRANSIENT: `effectiveEase = clamp(stored + (2-level)*0.15, 1.3, 2.5)`, used for the Good/Easy intervals only (the stored ease is never rewritten). The session List's click reuses `FlashcardNavigateToEntryInner` (the same mechanism as `CmdFlashcardFocus`, which already switches the tab + centers the card).

**Open decisions (owner):** D1 the separator (pipe recommended vs `§`); D2 how a card gets to 0 stars (re-click the active button = toggle off, and the plain `0` key — recommended; vs a 4th button); D3 the default level (2 stars — recommended) and whether the spec's "more important = lower ease = repeat sooner" is really wanted (it contradicts the usual intuition; the research flagged it with the numbers).

### Study timer (merge into the main toolbar timer)

- [x] **ONE timer for both modes (owner spec, 2026-12-13)** — part of **v1.0.25** (the owner's definition: the release = the GitHub launch). Status: phase-1 research + plan DONE (artifacts: `%TEMP%\opencode\artifacts\study-timer-merge\phase1\research.md` + `plan.md`; Lemma `m6b34c2431231`); implementation COMPLETE (probe fails-before on old code, passes-after on new) on the branch `feat/study-timer-merge`, merged into the landing branch `feat/v1.0.25-landing`.

**Spec:**
1. **Decouple the flashcard/study timer** from the flashcard toolbar widget: today the duration is read from the flashcard toolbar's edit box when the study starts (`FlashcardStudyTimerStart` reads `hwndStudyTimerEdit` into `win->flashcard.studyTimerMinutesSetting`) - the timer state must not depend on a widget that the spec now removes.
2. **Merge the flashcard timer with the main toolbar timer**, keeping the study-exclusive functions CONDITIONAL (the progress bar is the example): with `study:on` the timer runs with the FLASHCARD settings/duration; with `autoscroll`/`autoroller` it runs with the AUTOSCROLL timer.
3. **Keep only ONE timer (the main toolbar's)** and REMOVE the timer from the flashcard toolbar.

**Current state (the anchors):**
- the main toolbar's timer: the commands `CmdAutoScrollTimerToggle`/`CmdAutoScrollTimerEdit` (`src/Commands.h:307-308`), the settings `autoScrollTimerEnabled`/`autoScrollTimerMinutes` (`cmd/gen-settings.ts:1090`), the widgets (`src/ToolbarLayout.cpp:132/134`, `src/Toolbar.cpp:2574/2586/2599`), the handlers (`src/Commands_AutoScroll.cpp:39/53`), the state `win->autoScroll.timerEnabled`/`timerMinutesSetting` (`src/Toolbar.cpp:3269-3270`).
- the flashcard toolbar's timer: the commands `CmdFlashcardStudyTimerToggle`/`CmdFlashcardStudyTimerEdit` (`src/Commands.h:339-340`), the widgets (`src/FlashcardToolbar.cpp:406/418/425`), the handlers (`src/Commands_Flashcard.cpp:2253/2268`), the engine `FlashcardStudyTimerStart/Stop` + the study-only UI `FlashcardStudyTimerUIStart/UIStop` (the progress bar) (`src/Commands_Flashcard.cpp:2274-2546`), the 100Hz Windows timer `kFlashcardStudyTimerID` on the canvas (`src/Canvas.cpp:6906`), the state `win->flashcard.studyTimerEnabled`/`studyTimerMinutesSetting`/`studyTimerMinutes`/`studyTimerStartTick`.
- the two timers are INDEPENDENT today (two widgets, two commands, two state blocks, two tick paths): the main toolbar's runs on `kContinuousAutoScrollTimerID` (`AutoScrollContinuousTick`/`AutorollerContinuousTick`), the flashcard's on `kFlashcardStudyTimerID` (`FlashcardStudyTick`).

**Plan (phase 1):** ONE merged timer. The duration's canonical owner becomes `win->autoScroll.timerMinutesSetting` (read from the main toolbar's edit; it already persists via `gGlobalPrefs`) and `win->flashcard.studyTimerMinutesSetting` is REMOVED - the study reads the duration from the main toolbar when it starts (that is the decoupling: no widget of the flashcard toolbar owns the value). The precedence: `studyMode` -> the study duration; `autoscroll`/`autoroller` -> the autoscroll duration; a mode switch RE-ARMS the timer from the same `startTick` (the countdown continues, it does not restart). The flashcard toolbar loses its checkbox/label/edit (`FlashcardCreateStudyTimerControls`); the commands `CmdFlashcardStudyTimerToggle`/`CmdFlashcardStudyTimerEdit` are removed via `cmd/gen-commands.ts` (the generated files are never hand-edited); no settings blast radius; no existing test uses those commands. The main toolbar's `TimerInfoId` slot shows the CURRENT mode's checkbox/edit; the progress bar (`FlashcardStudyTimerUIStart`/`UIStop`) stays CONDITIONAL - visible only in study mode with the timer enabled.

**The check:** no existing probe covers the flashcard timer -> a new `tests/ad-hoc-study-timer-merge.ts` that FAILS on the old code (two timers + the flashcard toolbar's controls exist) and PASSES on the new (a single timer, no flashcard timer UI, the mode-aware duration, the conditional progress bar).

**Open questions (owner):** the two durations COEXIST or one replaces the other (the plan assumes one duration - the main toolbar's - with the mode deciding which value it starts from); what does the main toolbar's edit SHOW when `study:on` (the study's minutes or the autoscroll's)? does the progress bar stay in the flashcard toolbar? what happens when the study starts while the autoscroll timer is running (they are mutually exclusive today)?

### Test suite consolidation (one app instance per group)

- [ ] **Consolidate the probes so the suite opens the app far fewer times** (owner request, 2026-12-14). Status: phase-1 audit + plan DONE (artifacts: `%TEMP%\opencode\artifacts\test-consolidation\phase1\research.md` + `plan.md`; Lemma `m60d7693d431d`); implementation NOT started.

**The audit:** the suite launches the app **55 times** today (the 17-test gate suite + the release's 6-7 feature probes). The hotspots: `ad-hoc-fc-chapter-label.ts` (4 launches), `ad-hoc-eta-vs-chapter-overlay.ts` (3), the bookmark/align group (2 each).

**The plan (8 groups):** group 1 = the flashcard toolbar / study / chapter / filter (saves 7 launches, the lowest risk → the FIRST to do). 9 probes stay alone (they need a FRESH app: the first paint, the startup, the settings load, the session restore). The estimated saving: **~35 launches (64%), ~105-175 s** per full run.

**The risks + the mitigations:** the state leakage between the checks of a group (mitigation: an explicit reset command between the checks + a fresh fixture copy per check that mutates it - a test NEVER opens a tracked repo file for writing); the failure attribution (mitigation: every check logs its own name + the try/catch aggregation, so a failure names the CHECK, not the group).

**The community's methods (the research):** Playwright's worker-scoped fixtures + test-scoped contexts ("reuse the browser, a fresh context per test"); pytest's session/module-scoped fixtures; xUnit's `IClassFixture` + `ICollectionFixture` (and NUnit's `[OneTimeSetUp]` + `FixtureLifeCycle.InstancePerTestSuite`); Selenium's fresh-browser-per-test + "never share state between tests"; Appium's session lifecycle with `noReset`/`fullReset` (the "one device, many tests" model); the Test Context / Screenplay / Page Object patterns; Cucumber's Scenario vs Scenario Outline; the "reset the state instead of restarting the app" advice; the measurement rule ("the same assertions, fewer launches" + "the fail-before must still fail").

**The rule:** the consolidation must NOT weaken any assertion - each group's probe must still FAIL on the old code for the bug it was written for (the fail-before survives the merge).

## Test suite consolidation (fewer app launches)

- [ ] **Consolidate the probes into fewer app launches** — for the next release (v1.0.26). Status: phase-1 audit + plan DONE (artifacts: `%TEMP%\opencode\artifacts\test-consolidation\phase1\research.md` + `plan.md`; Lemma `m60d7693d431d`); **GROUP 1 IN PROGRESS** (the flashcard toolbar / study / chapter / filter checks in ONE app instance - the per-check resets, the per-check naming so a failure stays attributable, and every original fail-before preserved).

**The audit:** the suite launches the app **55 times** today (the 17-test gate suite + the 6-7 release probes + the 81-test regression suite). The hotspots: `ad-hoc-fc-chapter-label.ts` (4 launches), `ad-hoc-eta-vs-chapter-overlay.ts` (3), the bookmark/align group (2 each). The plan: **8 consolidation groups** (the first = the flashcard toolbar / study / chapter / filter — it saves 7 launches and is the lowest risk) + **9 tests that must stay alone** (they need a FRESH app: the first paint, the startup, the settings load, the session restore). The estimated saving: **~35 launches (64%, ~105-175 s)**.

**The risks + the mitigations:** the state leakage between the checks in one instance (the explicit reset commands + a fresh fixture copy per check that mutates) and the failure attribution (the per-check named logging + a try/catch aggregation so one failure does not hide the others). The fail-before must survive the consolidation (the group probe still detects the bug it was written for).

**The community's methods (the research):** Playwright's test FIXTURES + SCOPES (a worker-scoped fixture, a test-scoped context: reuse the browser, fresh context per test) · pytest's session/module-scoped fixtures · xUnit's `IClassFixture` + `ICollectionFixture` (and JUnit's `@BeforeAll` + `@TestInstance(PER_CLASS)`, NUnit's `[OneTimeSetUp]` + `FixtureLifeCycle`) · Selenium's "fresh browser per test, never share the state" · the Test Context / Screenplay / Page Object patterns (and their dangers) · Cucumber's Scenario vs Scenario Outline · the measurement rule: the same assertions, fewer launches.

## Stats

- [ ] Future feature (user spec): per-book `book_stats` button on the right side of each book row in Home stats, opening a per-book info window:
  - Reading heatmap: grid of squares (like the stats one), 1 square = 1 page; while autoscroll is ON, entering a page AND leaving to the next counts +1 for that page.
  - Window sketch:
  ```
    |*Book name*|
    |Reading: 00h 25m |
    | 7/15 Pages | 46% |
    |Flashcards: `info` |
    |Reading Heatmap:|
    |⬛⬛⬛⬛⬜|
    |⬜⬜⬜⬜⬛|
    |⬜⬜⬛⬛⬛|
  ```

## Home page responsiveness — shipped s63 (see CHANGELOG v1.0.17)

- [ ] USER validation on real history: scroll depth (`-for-testing` has 0 files → `maxScrollY ≈ 0`; deep scroll UNTESTED); per-size check empty vs populated.
## Design rules — implementation pending

- [ ] Buttons/inputs must center content (text/icons) horizontally AND vertically (ToolbarLayout controls, timer/speed inputs, new UI elements). Rule defined 2026-09-08. Flashcard toolbar done (s36-ax, custom-draw POSTPAINT centering); main toolbar autoscroll button label done; rest pending. PARTIAL — TBSTYLE_EX_MIXEDBUTTONS (`Toolbar.cpp:2931/:3072`, `FlashcardToolbar.cpp:482`) + custom-draw POSTPAINT centering shipped; visual verify pending (see USER validation queue).

## Profile Memory — shipped (F2→F7; F8 partial)

Feature shipped: single profile file `tumatraPDF-data_1.json` (exportable/syncable/importable), Drive-synced folder distribution with atomic replace + conflicted-copy tolerance, Portable→Install import, local 9×8h rolling backups + recovery dialog, overwrite-vs-use-existing conflict UX, Home `⟳ Sync` button + Profile window (s36-bn/bp/bq, LOG). Open items:

- Gap s36-bf: ProfImportLegacy first-run-only — reconciliation of reading-stats.txt/flashcard-stats.txt day rows at startup pending (32reading days from legacy sidecars can go missing; recovery done manually 2026-10-31: added 20261017/20261019 rows to tumatraPDF-data_1.json).
- [ ] **F8 — Endgame centralization** (dual-write → profile as single source): migrate FlashcardStudyListDocs to iterate profile books; deprecate dual-write in per-book *.json + sidecars WHEN stable (flashcard Config window keeps reading legacy fallback); keep per-machine day rows for multi-PC. Slices 1-2 (live stats ticks → profile; Config list merge) shipped s36-bs/s36-bt — LOG.
- [ ] The profile JSON tumatraPDF-data_1.json is still a loose file; the plan is to move it into the .tmt container too (phase 2) — the container now holds stats/reading-stats.txt, stats/flashcard-stats.txt, stats/study-sessions.txt and study/<md5>.json (LOG s89).

## Default light colors — investigate later (2026-11-18, user directive)

- [ ] **Win32 default fallbacks render light on the app's dark theme** — first spotted on the flashcard Lista panel (2026-11-18): the panel's top `LabelWithCloseWnd` strip was white and its `Splitter` was light-gray on dark theme, because the panel was never added to `UpdateControlsColors` and `Splitter::Create` falls back to `GetSysColor(COLOR_BTNFACE)` when `backgroundColor` is unset. Investigate repo-wide whether every wingui control that can silently fall back to `GetSysColor(COLOR_BTNFACE/COLOR_WINDOW/COLOR_ACTIVEBORDER)` or a null `BackgroundBrush()` (`kColorUnset`) renders light when the parent wasn't themed, and decide: (a) make fork defaults theme-aware (dark by default) vs (b) enforce explicit theme colors at every call site + audit checklist in Design_Guidelines §6.3. Include: `wingui/Splitter` background fallback, `wingui/Static`/WC_STATIC box backgrounds, `BackgroundBrush()` when `bgColor == kColorUnset`, `COLOR_BTNFACE` hits, any fork UI painting with stock brushes. **Do not use this note as permission for silent fixes — document deviations, ask first.**
- [ ] **Branch cleanup**: `feature/flashcard-study-perf` still exists and has 2 commits not on main — the user must decide (delete vs port those 2 commits).

## Capture tool — shipped v1 (s39)

- [ ] residual: no save-to-file for captures

## Repair document file — shipped v1 (s42)

- [ ] USER live validation (see USER validation queue)
- [ ] Malformed-PDF repair-on-open (feature CANDIDATE; opened 2026-11-15 by R9v incident): offer in-app repair (MuPDF-clean content-stream sanitize pass, fitz clean=True equivalent) when open succeeds but page render throws FZ_ERROR_ARGUMENT / page fails to paint. Scope: detect-and-offer dialog (not auto-silent rewrite); original file NEVER modified in place (user picks target); reuse pattern of crash-guard docs. See LOG 2026-11-15 (s64-R9v) + tests/tmp/s64/ (fixture flow) for the exact incident + repair recipe.

## Page Counting Format

The app already displays pages in other counting formats; we need a TOOL to change the PDFs so the file's page numbers match the real book numbers. Similar to Adobe: a tool to re-number page ranges, especially at the start of documents.

Example: pages 1-50 counted in roman, from page 51 on in decimal → page 51 becomes the new page 1. Typing 1 in the page field lands on physical page 51, making the book/page match exact. We can also create an ABSOLUTE page function to ignore cosmetic counting; in this example: `1` → page 51; `(1)` → page 1.

## Engineering debt

## FLOW map repair (79 dangling refs / 22 maps — ratchet enforced)

- [ ] Pay down the queue in [FLOW/REPAIR-PLAN.md](FLOW/REPAIR-PLAN.md) P0 → P3. Per map: fix refs, `bun scripts/flow-sync.ts --stamp`, then `--baseline` (must shrink; script refuses to grow).

## Performance optimizations (verified 2026-11-04, evidence LOG s38)

Source: external agent's perf map (archived TEMP/performance-code-arch.dot), claims verified against code (LOG s38). Safest first:

- [ ] **OPT-7** coordinate-space guards (START): `#if isDebug` asserts in `DisplayModel::CvtToScreen/CvtFromScreen` + TC2 colX consistency check (debug-only, no behavior change; prerequisite for OPT-3).
- [ ] **OPT-6** perf regression tests: cache hit rate, RelayoutFrame frequency, trim/crop toggle latency; ad-hoc tests, fail on >5% regression. STATUS: baseline tests shipped (startup/cache-behavior/toggle-latency); CI fail-gate metrics (cache hit rate, relayout frequency) need new C++ control cmds — residual open.
- [ ] (DEFER) OPT-1 adaptive cache cap — after OPT-7; needs memory accounting + tests.
- [ ] (DEFER) OPT-3 partial trim-cache invalidate — real gain (Full FreeForDisplayModel storm, RenderCache.cpp:426) but stale-tile risk on rect.y shift; needs stamping/versioning.

- Reference: memory analysis tables -> TEMP/performance-notes.md (moved 2026-11-15)

## Autoroller performance optimizations — BACKLOG (architect analysis 2026-12-17)

The Autoroller re-renders the preview band every tick (`AutoScroll.cpp:1170-1182` invalidates `[0, max(prevLineY,lineNow,step)+4]`, then `Canvas.cpp:5174-5177` re-runs the shifted `DrawDocument` over it), but the band content is STATIC between cycle advances — so most of that per-frame recomposition is redundant. Tiles are cached (RenderCache), so it is recomposition (blit + duplicated overlay layers + `RecalcVisibleParts` under the shifted viewport, `DisplayModel.cpp:1791`), NOT full rasterization. Cost grows with the band (near the cycle bottom ~= a full second render). Ranked:

- [ ] **ARP-1 (complex, biggest win)** cache the continuation band as an offscreen bitmap + render only the newly revealed strip per tick. Hybrid of the REJECTED bitmap-blit path (`AutoScroll.cpp:1376` `if(false&&...)`, rejected for bypassing functional layers) — KEEP rendering the overlays (frames/annotations/selection/trim), cache only the base content. ~5-20x less per-frame recomposition as the band grows. Must not regress the cut==line proof.
- [ ] **ARP-2 (medium)** fine-grained speculative prewarm: request only the tiles intersecting the strip about to be revealed (today `TilePosition(res,0,0)` = the WHOLE page when tileRes=0 at low zoom, `AutoScroll.cpp:872/:1156`).
- [ ] **ARP-3 (reference, T2/e-ink)** display-adaptive render scheduler: separate "when the content changes" (logical advance) from "how often to repaint" (display refresh). e-ink wants the panel's rate (1-4Hz) + periodic full-refresh (anti-ghosting) + no partial-update flicker — the opposite of today's 64-100Hz. Design now, implement in Tumatra2 (owner: e-reader efficiency is a T2 reference, not a T1 priority now).
- [ ] **ARP-4 (UX)** reverse-motion vertigo: the ASCENDING (reverse) motion can discomfort some readers (owner clarified 2026-12-17: "menos vertiginoso" = the ascending motion). The SIMPLE fix below (skip-repaint) already removes jank -> smoother. Candidate: an optional slower reverse speed / easing.

SIMPLE ones — done in the optimization batch (NOT backlog): skip-repaint when lineY advanced <1px (tick is 64-100Hz but the line moves <1px/tick at low speed, so most ticks recompose the band for zero visible change); cache the shifted page rects (recalc only on layout/zoom/scroll, not per frame).

## Findings status — audited 2026-11-04 (closed findings archived to LOG)

### Open (live)

- Coordinate space mismatch — convention: `DisplayModel::CvtToScreen/CvtFromScreen` = PAGE ↔ CANVAS-CLIENT; `VirtWnd` `ev.pt` = LOCAL vs `ctx.bounds` = ROOT-relative; E2E posted coords may arrive DPI-virtualized ×1.25. Rule: before any hit-test, name the space of BOTH operands (local/root/client/page). Mixed = bug.
- ReloadDocument / FORK_FIELD — manual dual copy refactored into ONE shared helper (src/SumatraPDF.cpp:887-939 FillFileStateExtrasFromWindow), called from the save path (:950) and the reload path (:2695), so the trap is now "add new per-doc fields to that helper".

## Dev tooling / analysis — open items

- [ ] **B6-left** clang-tidy: only the 8 `clang-diagnostic-error` TUs remain (flag/std gap vs MSVC; platform-suffix files excluded) + the ~24k stylistic bulk (signed-bitwise, macro-to-enum, named-parameter, designated-initializers, redundant-parentheses, concise-preprocessor-directives, explicit-constructor) — a separate policy decision, not a defect list. Waves 1-5 closed: switch-default 128→0, narrowing 81→4 vendored, roundings 17→0, unchecked-conv 7→0 (1 justified NOLINT); analyzer 42 all triaged. Baseline: `out/lint/clang-tidy-summary.txt` (LOG s36-r/ac/ad/ag/ak/al) — **baseline file ABSENT (regenerate before comparing)**.

## Dependency updates — open items

- [ ] If a real dependency regression appears: bisect by patch group (the 27 patches in `ext/patches/` are the only local delta over pristine mupdf 1.28.5; reverse-apply state: 22 applied / 19 absent / 6 conflict).
- [ ] Bun `1.3.14 → 1.4.3` (build/test scripts only) after re-running the suite. Bun version not pinned in repo files (`cmd/package.json` has no version).
- [ ] **F6 — explicitly deferred**: harfbuzz/freetype only when mupdf bumps its pins (mupdf 1.28.5 pins exactly our versions — upgrading independently diverges from the combination Artifex tests). UnRAR metadata drift: `ext/versions.txt` says 7.1.6 but `ext/unrar/version.hpp` reports RARVER 7.11.0 — verify against rarlab before any change.

## Refactoring backlog (tree-sitter audits; completed R1/R2/R4, 16A-D, C2-C5/F6, R-P1..R-P3 → LOG)

- [ ] **R3-left**: unify TrimRect math (TrimRectPage/Inverse) — sites semantics differ (mediabox shrink vs area/pt shift); forcing a helper = render-path risk. Only with a rendering regression test.
- [ ] **R5-left**: remove v1 crop stack — BLOCKED: v1 fields REMOVED from `DisplayModel.cpp:443-444` but `CmdViewportCropToggle` Scan Mode button + call-sites still live (`Toolbar.cpp:106`, `Menu.cpp:630`, `SumatraPDF.cpp:9954/10004/11599`). Do when/if v1 button is retired.
- [ ] **R7 / 16C-next**: continue god-file extraction — SumatraPDF.cpp (~14.2k lines, target ~10k), then Canvas.cpp (~5.7k; needs a dependency MAP first — mouse/keyboard interleaved with rendering, no established pattern), EngineMupdf.cpp (~6.7k, decouple rendering helpers per format).
- [ ] **16D**: typed `gGlobalPrefs` accessors (152 accesses in SumatraPDF.cpp) — only when tests exist.

## Test harnesses

### Regression tests wanted (NEXT_STEPS P4)

2/5 exist: `ad-hoc-b4-coordinate-invariants.ts` + `ad-hoc-settings-migration.ts` (registered in `tests/before-release.ts:40/:42`). Missing: WebView2 adapter completeness, ReloadDocument fork field preservation, toolbar-ordering verdict.

## OTHER FEATURES

- [ ] Add a settings option to disable the toolbar `scan mode` button; other buttons must adapt to the freed space.
- [ ] R2 latent rotated-90 bug triage (LOG s64-R2 — Edit/ notes archived 2026-11-15).
- [ ] Decision needed: branch protection "main must not contain merge commits" was BYPASSED on v1.0.17 push (b0fda73) — repo admin decision pending.
- [ ] **Code signing** (deferred by the owner): the signing roadmap is documented in SECURITY.md (SignPath Community = the free path for OSS, needs an application + approval wait; the other options cost money or are not Authenticode). The open work: apply to SignPath Community in parallel; do NOT block a release on it; never make the updater REQUIRE a signature while v1.0.21/1.0.22 are unsigned.

## Research (low priority)

- [ ] **OCR image** (right-click on image → OCR text): upstream vendors tesseract 5.5.2 (Artifex fork) for `mutool draw -F ocr.*` — cheapest path for the fork; decide separately (binary size cost). Lightweight near-zero-dependency alternatives also acceptable.

## Parked / reference

## Vertical_Toolbar (PARKED — DO NOT DO)

Idea frozen by the user ("NAO FAZER") — kept for reference only: when the window is narrower than 1/3 of the screen, adapt the toolbar to a left vertical bar (buttons top-to-bottom, converted to symbols with name on hover), keeping a top horizontal bar only for numeric inputs (page, timer) and remaining buttons; when home=on keep hiding all buttons.

## Sumatra → Tumatra — non-label items (deep review pending)

Items involving .exe file names, internal window classes, registry/CLSID, installer/uninstaller, path/CLI tests, .rc resources — require case-by-case review before changing (not direct UI labels):

- [ ] `src/Installer.cpp:866,890` — `StrL("SumatraPDF.exe.copy")`, `StrL("SumatraPDF.exe")` (file names in the installer)
- [ ] `src/Uninstaller.cpp:51,63,372,386` — `"SumatraPDF.exe"`, `"SumatraPDF-settings.txt"`, `"Sumatra-Uninstaller.exe"` (uninstaller files)
- [ ] `src/RegistryPreview.cpp:194,210` — `StrL("SumatraPDF.exe")`, `StrL("SumatraPDF-data")` (registry/preview paths)
- [ ] `src/base/tests/File_ut.cpp` — `"SumatraPDF.exe"`, `"SumatraPDF"` (path-test asserts)
- [ ] `src/SumatraUnitTests.cpp` — `"SumatraPDF.exe -bench ..."` (command-line tests)
- [ ] `src/SumatraPDF.rc:76-80` — icon file `SumatraPDF-smaller.ico` (resource)
- [ ] `src/TestPlugin.cpp` / `tools/plugin-test.cpp` — `L"SumatraPDF Plugin Test"` (test plugin name)
- [ ] Internal window classes (keep for Win32 compatibility, evaluate case-by-case):
  - `src/base/Win.cpp:1906` — `L"SumatraPDFClipboardOwner"`
  - `src/wingui/Wnd.cpp:66` — `L"SumatraWgDefaultWinClass"`
  - `src/previewer/PdfPreview.cpp:372` — `L"SumatraPDF_PreviewPane"`
  - `src/ScreenshotCapture.cpp:25` — `L"SumatraScreenshotOverlay"`
  - `src/SelectionToolbar.cpp:35` — `L"SumatraSelectionToolbar"`
  - `src/RefHoverInternal.h:9` — `L"SumatraPDFRefHover"`
- [ ] Registry/CLSID/DDE/user-agent (Windows internals; evaluate registry/file-association impact):
  - `src/RegistrySearchFilter.cpp` — `"SumatraPDF IFilter"`, etc.
  - `src/SearchAndDDE.h` — `kSumatraDdeServer L"SUMATRA"`, structs `SumatraOpen*`
  - `src/base/Http_win.cpp:62` / `Http_mac.cpp:53` — user-agent `SumatraPdfHTTP`
  - `src/SumatraLog.cpp:13` / `SumatraLog_posix.cpp:9` — `gLogAppName = StrL("SumatraPDF")`
  - `src/SumatraPDF.h` — functions `SumatraLaunchBrowser`, `WndProcSumatraFrame`, `GetSumatraDataDirTemp`, etc.

## Open-source references

1. https://github.com/nomacs/nomacs

## Headless / offscreen paint testing — PROPOSED (user decision 2026-12-16: document now, do NOT schedule)

- Current state: T1 pixel probes need a real window — Win32/GDI paint surface is the HWND. Tests already run unfocused/occluded (control pipe + `PrintWindow` captures work backgrounded), but pixel asserts consume the window paint path. Engine-only headless paths exist and are precedent: `-extract-text` harness runs before `LoadSettings` (`src/EngineCreate.cpp:295-296`), headless `RunAIChatSync` (`src/AIChatPanel.cpp:626`), fresh-engine `TestGeomSave` (`src/EngineMupdf.cpp:6833`), and the windowless `test_util` unit exe.
- Why T2 looks headless: its pixel capture comes from the stack (egui + softbuffer render into an offscreen buffer — T2's offscreen screenshot harness), not from the Rust language. T1's GDI model ties paint to an HWND, so true windowless pixel capture needs a new hook.
- Proposed batch (only if ever scheduled): test-only offscreen paint hook — render the current viewport into an offscreen DIB reusing the EXISTING buffer path (the Autoroller preview already paints document content into a memory DC via `win->buffer` / `DrawDocument`, `src/Canvas.cpp:5069-5093`) + hide the window (the `visible` flag / `ShowWindow` path exists, `src/wingui/Wnd.cpp:131`) → pixel probes become windowless; then rewire the pixel probes (autoroller band/cut, themes) onto the hook + gate. Estimated: 1 hook + probe rewiring + gate; no product behavior change (hook is test-only, gated by `-for-testing`).
- Source: architect↔user exchange 2026-12-16 ("o t1 não aceita testes headless? isso é exclusivo do rust?" → "não precisa, mas deixe documentado para as próximas implementações"); Lemma context fragment records the same.

## Build system improvements — BACKLOG (architect analysis 2026-12-16, user-approved; batch 1-4 fires after the current queue closes)

Current pipeline (verified): ONE real path — `msbuild vs2022\TumatraPDF.sln /t:TumatraPDF /p:Configuration=…;Platform=x64 /m` from `sumatrapdf-src\cmd\build*.ts` (3 near-identical scripts) + premake5-generated committed `vs2022\*.vcxproj` (1870 lines, 247 ClCompile, PCH `base/Base.h`, `/MP`) + `scripts/verify-batch.ts` gate (6 steps) + 8 GitHub workflows (release/tests/verify/codeql/static-analysis/fuzz/readme-sync/flow-sync). Builds: incremental ~55-100s, release link ~222s.

- [ ] **BI-1 (P1)** Unify `cmd/build.ts` + `build-test.ts` + `build-installer.ts` into one parameterized core (config/platform/output names); copy-to-Compiled failure must exit NON-ZERO (today: warn-only + exit 0 — produced a stale-exe scare during the release-audit batch).
- [x] **BI-2 (P1)** DONE s111 (2026-12-17): `execFileSync("rm","-rf")` + empty catch was a SILENT no-op on Windows (rm not on PATH) so the "clean build" was an incremental link over stale objects. Fixed with `fs.rmSync(recursive+force)` + assert out/ gone + refuse-to-build-on-failure. Gate "clean build" wipe actually wipes: `verify-batch.ts` `rm -rf out` via `execFileSync` no-ops silently (`rm` not on PATH — disclosed in release-audit changes.md). Use `fs.rmSync` recursive + assert `out/` empty after wipe; fail loudly otherwise. Re-run FULL gate GREEN after the fix.
- [ ] **BI-3 (P1)** cwd-independence: resolve sln/out paths from `import.meta.dir` in `cmd/build*.ts` (today cwd-relative `vs2022\…` — caused MSB1009 regression + repeated agent workdir failures).
- [ ] **BI-4 (P1)** Auto-restore WebView2 nuget when `packages\Microsoft.Web.WebView2.1.0.4022.49` is missing (fresh worktree build fails C1083 today; CI `release.yml:33` pins the same install line — reuse it in the build scripts' preflight).
- [ ] **BI-5 (P2)** LTCG A/B: `UseLinkTimeCodeGeneration` is ON in ALL configs incl. Debug (link dominates iteration time). Measure with `cmd/build-times.ts`; candidate: LTCG only in Release.
- [ ] **BI-6 (P2)** Wire `verify-batch --fast` (encoding/generated/flow steps, no app tests) into `.github/workflows/verify.yml` on PRs — today the gate is local-only (grep: verify.yml never references verify-batch).
- [ ] **BI-7 (P2)** Scope `build.ts` auto-clang-format to the batch's files (today: every `git diff HEAD` file — formats other batches' hunks in a shared dirty tree; reverted churn twice during the autoroller queue).
- [ ] **BI-8 (P3)** Auto-delete stale PCHs (`out/<cfg>/obj/**/*.pch`) when premake regen is newer than the .pch files (C1853 trap is manual today, BUILD.md).
- [ ] **BI-9 (P3, measure first)** MSVC compile cache (sccache/clcache) evaluation — PCH interaction may nullify gains; only with before/after timings.
- [ ] **BI-10 (P3, measure first)** Unity build per subsystem (base/wingui) — `/MP` already parallelizes; static-symbol collision risk in this codebase; only with `build-times.ts` evidence.
- Order: BI-1→BI-4 (robustness, low risk) → BI-5 (measure) → BI-6 → BI-7 → BI-8. Gate each landing with build + `--fast` probes + (BI-2) a FULL gate run proving the wipe works.

## Pre-release audit follow-ups (2026-12-17, batch s111 — deferred to post-release)

3 read-only audits ran pre-release (artifacts: %TEMP%/opencode/artifacts/{responsiveness-audit,tmt-userdata-audit,flashcards-due-audit}/phase1/). FIXED in s111: sidecar data-loss race (F1, reentrant CRITICAL_SECTION), gate clean-build wipe (BI-2), session study-history hidden after delete (HomePage groupExists filter). DEFERRED (not release-blocking — medium/structural/improvement):

- [ ] **FLASH-Q1**: studyOrder={tab,cardIdx} not rebuilt on mid-session card add/delete -> cardIdx shifts -> queue serves the wrong card (bounds-guards catch out-of-range only). Verify + fix (stable IDs or rebuild-on-change). Flashcard.h:67; Commands_Flashcard.cpp:1354/1465.
- [ ] **FLASH-Q2/P1/SM2**: toolbar count ignores star/page filters (FlashcardToolbar.cpp:521 vs Commands_Flashcard.cpp:290); stars in PDF author vs due in sidecar = cross-store no transaction (Flashcard.h:138 vs Flashcard.cpp:967); SM-2 deviations — "Again" changes EF+interval0 (spec: EF intact, interval1), missing I(1)/repetitions/round-up/same-day, no deterministic clock seam (Flashcard.cpp:2104/2086). Star ease modifier CONFIRMED correct.
- [ ] **TMT-F2/F3/F4**: .tmt 256-entry cap -> past ~252 books new-entry writes fail forever (LzmaSimpleArchive.h:17); corrupt .tmt has no recovery; partial migration never retried + rename-failure orphans the old container (SidecarContainer.cpp:449-462).
- [ ] **RESP-F1/F2/F3/F5**: raw mins not DPI-scaled (kSidebarMinDx/kMinDocCanvasDx/kWinMinDx — cramped at 200%, SumatraPDF.cpp:6520/6904/12526; quick win = DPI-scale); no width breakpoints (narrow windows never reflow — biggest structural gap); fixed DIALOGEX templates clip (add WS_THICKFRAME, precedent KeyboardHelp.cpp:727); HandleToolbarOverflow no-op hides controls silently (ToolbarLayout.cpp:303).
- [ ] **CENSUS test-quality**: fc-filter-crash treats timeout(exit 143) as success (before-release.ts:26) — DEFERRED (probe hardening, not release-blocking). profile-backups-open wrong command id 527->532 FIXED (83a6a51, 2026-12-17): now `cmdId("CmdProfileBackups")` instead of the hardcoded 527 (= CmdEditImageApply).
