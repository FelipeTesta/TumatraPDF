# Design Guidelines — TumatraPDF

Reference doc for agents/humans writing code in this repo. Distills C++ Core
Guidelines, cppbestpractices, refactoring.guru, MuPDF docs + 8 fork sessions of
real bugs (LOG s1-s23). **AGENTS.md wins all conflicts.** Language: EN + caveman.
Created 2026-09-30. Upstream-verbatim files (`sumatrapdf-src/AGENTS.md`,
`docs/md/`) untouched by this doc.

## Sources

- C++ Core Guidelines (isocpp, Jun 2026) — P, R, E, I, Per, A, NL sections
- cppbestpractices (J. Turner) — style chapter
- refactoring.guru — 22-pattern catalog + code smells
- MuPDF vendored docs (`sumatrapdf-src/mupdf/docs/`) — fz context, coordinates
- SumatraPDF upstream AGENTS — house conventions
- Project history: LOG.md s1-s23, lemma memories, FLOW/*.dot

## 1. Core principles (adapted from Core Guidelines P)

- **P.1/P.3 express intent**: name says what. `FlashcardEnsureTabCards` good.
  `f(win, -1, 0)` bad — bundle args into struct (I.23: <4 params or bundle).
- **P.4/P.5 type safety**: no `void*` APIs in new code. Str `{ptr,len}` carries
  size = bounds checkable (I.13). No `(ptr, count)` pairs — pass `Str`/`Vec`/span-like.
- **P.8 no leaks**: RAII for every Win32/mupdf resource (see §3).
- **P.9/P.10 no waste**: `const` by default; immutable data preferred.
- **P.11 encapsulate messy**: WndProc casts, GDI churn, mupdf calls stay inside
  wrapper functions — never leak into feature logic (I.30).
- **P.12/P.13 tools + libs**: clang-format mandatory (`sumatrapdf-src/.clang-format`);
  reuse `base/` (Str, Vec, StrVec, File, path) before writing new helpers.
- **A.1 stable vs unstable**: upstream code = stable, fork patches = unstable.
  Keep fork features in NEW files (`Commands_Flashcard.cpp`, `FlashcardToolbar.cpp`...)
  — eases upstream merge, isolates testing. Never rewrite upstream files when a
  new-file patch works (MERGE surface).
- **A.2 reusable parts as library**: shared helpers live in `Flashcard.h/.cpp`
  (e.g. `FlashcardDrawHoldButton` reused by 2 windows) — extract on 2nd use.
- **I.2/I.3 globals**: upstream uses globals (`gGlobalPrefs`) — follow upstream,
  don't fight it; new fork code prefers params + single owner structs.

## 2. Code conventions (upstream + Turner)

- Include order critical (AGENTS §4): `base/Base.h` PCH first → base → wingui →
  project deps (Settings→DisplayMode→DocController→DocProperties→TreeModel→
  EngineBase→DisplayModel→EngineMupdf) → others → **own header LAST**. Wrong order
  = 30-300+ cascade errors. Headers NOT self-sufficient (PCH pattern).
- `#ifndef`/`#define` guards only, never `#pragma once`.
- No prose comments in `.h` — comment lives on `.cpp` definition. Struct/enum/
  macro/constant comments stay in `.h`.
- Strings: `StrL("...")`/`WStrL(L"...")` literals (compile-time len), never
  `Str("...")`. `fmt()` type-safe — pass Str OBJECTS (`%s` takes `Str`, `.s` =
  compile error by design). `len(x)` over `x.len`.
- NUL-termination before C/Win32 APIs: `CStrTemp`/`CWStrTemp` or
  `ToWStrTemp`/`ToUtf8Temp` (objects, not `.s`).
- `nullptr` not `NULL`/`0`. `{}` init preferred (no narrowing). `explicit`
  single-arg ctors. No `using namespace` in headers.
- Member init list / default member init — never "forget" a field (uninit = UB).
- No STL: own containers. Ownership rule (I.11/R.3 adapted): `Vec<T>` OWNS, `Str`
  is a non-owning VIEW, `TempStr` = temp arena (reset per message — never stash).
  Who frees a raw pointer must be obvious from type or comment.
- Rule of zero adapted: don't hand-write copy/move/dtor unless novel ownership.
- Comments: `//` only. State WHY not WHAT (NL.2). Code says what, comment says
  contract/intent.

## 3. Resource & error handling (R + E mapping)

- **RAII everywhere**: acquire in ctor, release in dtor. Existing:
  `ScopedRecursiveMutex` (mupdf docLock), `ScopedGdi`, `ScopedFont`. New paired
  Win32 acquire/release → wrap in scoped struct, never manual `DeleteObject`
  across early returns.
- **mupdf**: every `fz_*` call that can throw → `fz_try/fz_catch` +
  `fz_report_error`. Markup annots: use `pdf_bound_annot`, never
  `pdf_annot_rect` (crash — LOG s8). Lock with `ScopedRecursiveMutex(&docLock)`.
- **Fail fast, no exceptions**: repo style = `CrashIf` (debug) + guard clauses
  (E.26/E.25). Handlers start with `if (!win || !tab) return;` — validate early,
  never deep-null-deref.
- **Destructors never fail** (E.16): Vec/Str dtors must tolerate partial state.
- **Atomic persistence**: write tmp + `MoveFileExW(REPLACE_EXISTING)` — pattern
  already in `FlashcardStudySave` (Flashcard.cpp:219), `File_win.cpp`. ALL JSON
  saves follow it. Never write directly over a file being read.
- **Error returns carry log**: on failure path `logf("[tag] ... ERROR: reason")`
  before return — every fork feature logs with a `[fc]`-style tag (user request:
  logs must identify bugs without debugger).
- No global error state (`errno`-style) (E.28). Return values + logs.

## 4. Patterns mapped to this codebase

| Pattern                 | Use here                                                    | Example                                                                          |
| ----------------------- | ----------------------------------------------------------- | -------------------------------------------------------------------------------- |
| Command                 | generated dispatch table, never hand-switch in new code     | `Commands.h`, `HandleCommandFlashcard`                                           |
| State                   | split SESSION state vs DOCUMENT state                       | `MainWindow::flashcard` (session) vs `WindowTab::flashcard` (per-book) — s22 fix |
| Strategy                | order settings picked at runtime                            | `NewCardsPosition` combine in `BuildFilteredStudyOrder`                          |
| Facade/lazy             | one entry point hides loading                               | `FlashcardEnsureTabCards`                                                        |
| Observer-lite           | explicit refresh hooks after mutation                       | `FlashcardSidebarPopulate` called by rate/clean/add                              |
| Template method         | paint hooks in big WndProc blocks                           | flashcard paint inside Canvas paint                                              |
| Owner-draw + data model | numeric state in `Vec<FcListRow>`, strings in listbox items | Lista panel (s23) — allocation-free draw                                         |

Code smells to avoid (refactoring.guru):

- Long method: giant WndProc → extract per-message handlers (paint block,
  hit-test block). Target: one screen per function.
- Duplicate code: 3 flashcard dialogs repeat window-class + modal-pump +
  parent-disable + DPI scaffolding (~150 lines each) — extract shared base
  (see §8 improvements #1) BEFORE writing dialog #4 (IO dialogs upcoming).
- Switch abuse: dispatch tables fine; feature-internal switch on state = use
  function table or split structs.
- Data clumps: (pageNo, rect, engine) traveling together → pass the owning
  struct (WindowTab/card), not loose args.

## 5. Performance (Per mapping)

- **Per.1/3/6**: don't optimize blind — measure. `-bench`, `-stress-test`,
  `[fc]` logs with counts. No perf claims without numbers.
- **Per.14/15**: minimize allocs in hot paths. Paint path (`WM_PAINT`, owner-draw
  item draw): ZERO heap allocs for state — numeric cache structs (`FcListRow`)
  drawn raw; strings precomputed. Temp arena OK (reset per message) but prefer
  precomputed data. Page-text extraction = cache per page (Lista pattern),
  never re-extract per draw.
- **Per.16/19**: compact linear data (`Vec<RectF> rects`), linear sweeps.
  Avoid pointer-chasing graphs for per-frame data.
- **Per.17**: hot fields first in time-critical structs.
- **Rescan vs incremental**: `FlashcardLoadFromDocument` = full annot scan; called
  on toggle/add/tab-change only (lazy `cardsLoaded` flag) — keep it that way.
  FC-H2 (big-doc scan cost) = known backlog; if touched, cache by mtime.
- **Cache invalidation rule**: every cache names its invalidator (doc reload,
  tab change, annot edit) in a comment. Stale cache = invisible bug.
- **Render invalidation**: `MainWindowRerender`/`InvalidateRect` after state
  changes — no manual paint outside WM_PAINT.

## 6. UI/UX — Win32 dialog + panel rules (from s15-s23, validated live)

- **DPI**: every metric through `DpiScale(hwnd, n)`. Paint helpers take HWND
  (bare `hwnd` out of scope = C2065). Window sizes `DpiScale`d at creation.
- **Keyboard-first**: Esc/X = cancel (WM_CLOSE), Enter = apply (EDIT subclass
  VK_RETURN), Space/Enter = reveal in study. All actions reachable without mouse.
- **Destructive actions**: hold-to-confirm (`FlashcardDrawHoldButton` —
  orange 2s minor, red 5s major). Minor clearing = shorter hold. Never a plain
  "Yes" click for deletions.
- **Instant apply**: option dialogs apply per click, no OK button (Order s20,
  Filter s22). Checkbox/bookmark toggles act immediately + keep window open.
- **State visible**: toolbar button CHECKED = feature active (Filter btn while
  filter on). Count labels scope-aware ("N cards" current-doc vs session).
- **Owner-draw listbox**: `LBS_OWNERDRAWFIXED|LBS_HASSTRINGS|WS_VSCROLL`,
  item data = index into Vec model. TRAP: WM_MEASUREITEM fires at CreateWindowEx
  BEFORE subclass exists → measure after subclassing + force
  `LB_SETITEMHEIGHT`. Never wrap managed HWNDs in `wingui::Wnd` (subclasses on
  attach, destroys on dtor).
- **Modal pump**: dialog = own window class (TUMATRA_FLASHCARD_*), parent
  disabled, pump until close. `Foo dlg;` NEVER `Foo dlg{};` (Vec member → C2512).
- **Panels**: docked children of hwndFrame with own Splitter (isLive=false),
  manual WM_SIZE layout (no VBox for canvas-adjacent slots) — AI-chat pattern.
- **Colors**: state colors readable in dark+light (blue/orange/purple/green
  status set s23). Selected-row keeps readable status color.
- **Flicker**: targeted InvalidateRect; WS_EX_COMPOSITED for complex owner-draw
  children if flicker observed.
- **Feedback**: every mutation → log line + count update + (if list open)
  list refresh. Silent state change = bug factory.

### 6.1 Menu popup patterns (TrackPopupMenuEx)

Right-click context INSIDE a TrackPopupMenuEx menu (tab-group dropdown right-click → options popup):

- Install `WH_MSGFILTER` hook (`SetWindowsHookExW(WH_MSGFILTER, proc, nullptr, GetCurrentThreadId())`) around the track; unhook on ALL paths (success/cancel/options).
- On WM_RBUTTONUP: `MenuItemFromPoint` returns ITEM POSITION (0-based), NOT a command id → convert `GetMenuItemID(menu, pos)` → id → route.
- Nested second popup = `TPM_RECURSE` opened INSIDE the hook at cursor; first menu keeps tracking.
- Hook `return 1` swallows the message.

Traps burned 4 rounds (s36-ch..s36-cl):

- Subclass of #32768 via WM_INITMENUPOPUP unreliable (timing — menu window not yet there).
- Reopen-after-teardown loop fails silently on real machines (2nd TrackPopupMenuEx after cancel never shows).
- Comparing `MenuItemFromPoint` return directly against id base never matches (position vs id).

Owner-draw button dark pattern: BS_OWNERDRAW class erases COLOR_BTNFACE before WM_DRAWITEM → subclass button (`SetWindowSubclass`) WM_ERASEBKGND fill `ThemeWindowControlBackgroundColor()` + return 1, PLUS frame `WM_CTLCOLORBTN` returning theme brush (both cheap). Reference: SumatraPDF.cpp `TabGroupBtnSubclassProc` (tab-group button, s36-cm/cn). Cross-ref LOG s36-cl/cm/cn/co.

**"Which one is active?" in a mode dropdown (canonical pattern).** Whenever a popup lets the user pick ONE of several mutually exclusive modes (the reading mode, the session, the tab group), the ACTIVE item must be marked in TWO ways, exactly like the session/tab-group dropdown (`SumatraPDF.cpp`, the tab-group popup):

- the check mark: `MF_CHECKED` on the active item (`MF_UNCHECKED` on the others);
- a filled-circle prefix in the LABEL: `"\xe2\x96\x8f "` (U+25CF) before the active item's text.

Reference implementation: the tab-group dropdown (`SumatraPDF.cpp`: `bool isActive = ...; TempStr label = fmt("%s%s (%d file(s))", isActive ? StrL("\xe2\x96\x8f ") : StrL(""), ...); UINT itemFlags = MF_STRING | (isActive ? MF_CHECKED : 0);`).

Traps:

- The prefix is UTF-8 -> build the label with `fmt("%s%s", prefix, Str(_TRA("...")))` and convert with `ToWStrTemp(label)` (a `TempWStr` has no `Append`; do not mix the wide and the ANSI translation macros).
- For a two-item exclusive choice use `MF_CHECKED | MF_RADIOCHECK` (the radio dot) + the prefix.
- **The check mark follows the MODE, not the running state.** Keep the two apart: the mode = WHICH mode is selected; `active` = whether the reading runs. A popup that marks the running state instead of the mode shows the wrong item - and, worse, a click handler that flips the mode (instead of starting/stopping the current mode) makes the popup lie AND breaks the other mode's button. The click toggles the current mode; only the popup switches the mode.
- After switching the mode, the button's label must be re-applied (`SetAutoScrollButtonLabelForMode` for the reading-mode button) - the popup's check and the button's text come from the same state.
- The rule exists because a mode-switching click once made the Auto-scroll button flip to the Autoroller instead of starting the Auto-scroll: the user could not start the Auto-scroll at all, and the popup's check mark followed the wrong mode.

### 6.2 Visual system for fork-authored UI (added 2026-10-16, design-canon audit)

Scope: OWN UI (autoscroll toolbar/overlay, contrast overlay, flashcard dialogs +
sidebar, AI-chat panel, home-page additions). Upstream look stays upstream.

- **Space/metric scale**: every pad/gap/margin/min-size/pos = `DpiScale(hwnd, n)`
  with n ∈ {4, 8, 12, 16, 24, 32}. Raw pixel literals in layout math = bug
  (audit s25 found the timer-done overlay 200x80 box, 40px offset and 52px font
  all unscaled → wrong size + position on 125%+ DPI).
- **Theme colors only**: no `RGB(...)` for surfaces/text in fork UI — use
  `Theme.h` (`ThemeWindowBackgroundColor`, `ThemeWindowTextColor`,
  `ThemeWindowControlBackgroundColor`, `ThemeEdgeColor`, `ThemeHotBackgroundColor`).
  Raw literals allowed ONLY for semantic state dots/badges, and then as a
  dark/light pair (blue/orange/purple/green set, s23). A hardcoded surface =
  broken light/dark theme (s25: overlay painted dark-on-dark).
- **Theme switch = repaint**: never bake a theme color into a class brush at
  registration — paint the surface in `WM_ERASEBKGND`/`WM_PAINT` so a live theme
  change is honoured.
- **Contrast floor**: text ≥ 4.5:1, large text + UI edges ≥ 3:1 against the actual
  background, in BOTH themes. Prefer an existing theme pair (text-on-window,
  text-on-control) instead of inventing colors.
- **Toolbar**: group related controls; thin vertical separator `DpiScale(hwnd, 1)`
  between groups; gap inside group `DpiScale(hwnd, 8)`, between groups
  `DpiScale(hwnd, 16)`; all controls vertically centered, min hit height
  `DpiScale(hwnd, 24)`.
- **Icon vs text**: monochrome icon buttons matching upstream first; a text label
  only when the action is ambiguous ("Timer"); no emoji/glyphs in product chrome.
  Deliberate exception: transient overlays (the "∴" timer-done marker).
- **Dialog anatomy**: title (bold, `DpiScale(hwnd, 16)` top pad) → content
  (`DpiScale(hwnd, 12)` side pad, `DpiScale(hwnd, 8)` vertical rhythm) → actions
  bottom-right (`DpiScale(hwnd, 12)` from edges): primary, secondary, destructive
  (destructive still hold-to-confirm).
- **Verification loop (mandatory)**: any new/changed dialog, panel, toolbar or
  overlay needs a DPI-aware window capture in dark AND light before "done":
  `& "C:\Users\Testa\.config\opencode\scripts\capture-window.ps1" -Title "TumatraPDF" -Out <png>`
  (`-Client WxH` to pin a size, `-List` to find a popup/overlay by class).
  No screenshot = not done; name the PNG in the LOG.md entry.

### 6.3 Theme sensitivity (mandatory for all agents)
Every UI surface created or reshaped by an agent must render correctly in BOTH dark and light themes.

- Use Theme tokens/accent colors (Theme.cpp accessors) — NEVER hardcoded RGB.
- Button-class controls (BS_CHECKBOX/BS_AUTOCHECKBOX/BUTTON) with visual styles active draw their own label and IGNORE text colors from WM_CTLCOLORSTATIC/WM_CTLCOLORBTN (recurrent bug: 2026-11-16 installer checkboxes, 2026-11-17 flashcard Import checkboxes). Canonical fix: per-control `SetWindowTheme(hwnd, L"", L"")` right after creation + explicit CTLCOLOR answers using the file's existing theme brush pattern.
- Precedents: FindBar, FlashcardToolbar `FilterOptionsWndProc` (s30-A), ProfileBackupWnd.
- New controls added to an EXISTING themed dialog must be wired into the dialog's EXISTING ctlcolor/theme handling — adding a control without it is the #1 regression.
- Verification = §6.2 screenshot loop, executed in dark AND light.

### 6.4 Color tokens (added 2026-11-15, s64 color-token migration)
- COLOR RULE: new UI color = DsAccents token (dark/light pair OR mid-luminance = same value in both DsAccentsGet branches). No raw RGB literals in fork UI paint code.
- Exceptions: chroma-key (magenta), translucent scrims, F7 brand palette kBrandPalette, pure black/white overlay pairs.
- Static-baked GDI+ pens/brushes FORBIDDEN for palette colors (theme-switch hazard — Commands_Edit fixed 2026-11-16).
- Agent scratch: tests/tmp/ only (gitignored), clean at round end (TumatraPDF residue incident 2026-11-15).

### 6.5 Typography tokens (added 2026-11-19, typography audit)

Single source: ToolbarLayout.h/.cpp only.

- DsFontFamily() = L"MS Shell Dlg" (ToolbarLayout.cpp:90-92)
- DsFontSizeLabel() = 9.5f points (ToolbarLayout.cpp:94-96)
- DsFontSizeTitle() = 11.0f points (ToolbarLayout.cpp:98-100)
- DsIsDarkTheme() (ToolbarLayout.cpp:23-27) + DsAccentsGet() (ToolbarLayout.cpp:29-88) = theme/color side.

Family distribution:

| Family       | Sites | Locations                                                                                                                                 |
| ------------ | ----- | ----------------------------------------------------------------------------------------------------------------------------------------- |
| MS Shell Dlg | 28    | ToolbarLayout.cpp:91, HomePage.cpp:783/1148/2450/2451/2498/2986/3724, Canvas.cpp:4528/4548/4800/4959/4964/6527, RenderCache.cpp:1453, SumatraProperties.cpp:928, TextViewWnd.cpp:112 |
| Segoe UI     | 4     | AutoScroll.cpp:404, Commands_Flashcard.cpp:1703, LinkFollow.cpp:314, MarkdownToc.cpp:407 (CSS in WebView; other 3 use px from DpiScale) |
| Georgia      | 3     | EngineEbook.cpp:63/80, HtmlFormatter.cpp:1650 (EPUB serif fallback)                                                                       |
| Arial        | 1     | FormFields.cpp:160 (AcroForm fallback)                                                                                                    |
| Consolas     | 4     | RenderCache.cpp:1453, SumatraProperties.cpp:928, TextViewWnd.cpp:112, logview.cpp:1117 (mono/debug views, 14 pt)                         |

Two rendering stacks:

- GDI DrawTextW ~45 sites (FlashcardSidebar.cpp, FlashcardToolbar.cpp, HomePage.cpp, Canvas.cpp, AutoScroll.cpp, Commands_Flashcard.cpp)
- GDI ExtTextOutW 8 (Win.cpp:3855/3864, logview.cpp:571/576/601/633/637/915/918/923)
- GDI+ Graphics::DrawString ~25 (HomePage.cpp, Canvas.cpp, InstallerCommon.cpp, LinkFollow.cpp)
- No DirectWrite in app code (only vendored ext/harfbuzz).

THE UNIT RULE (design tokens are POINTS, no DPI scaling):

- GDI path correct: HdcCreateSimpleFont(HDC, Str, int pt) (base/Win.cpp) does lfHeight = -MulDiv(pt, LOGPIXELSY, 96); negative = char height.
- GDI+ trap: Gdiplus::Font(family, emSize) default UnitPoint → 9.5 pt @ 125% (LOGPIXELSY 120) = 15.833 px, 11 pt = 18.333 px → fractional em, uneven rasterization.
- Canonical fix (HomePage.cpp s65): DsFontSizePx(hwnd, pt) = round(pt * DpiGetForHwnd(hwnd) / 72), then Gdiplus::Font(DsFontFamily(), DsFontSizePx(hwnd, DsFontSizeTitle()), style, UnitPixel).
- Wrong usage (do NOT copy): Gdiplus::Font(L"MS Shell Dlg", 9) at Canvas.cpp:4800/4959/4964 (implicit UnitPoint).
- DpiScale(hwnd, n) (Dpi_win.cpp:97) = MulDiv(x, GetDpiForWindow(hwnd), 96), returns int (truncates); manifest PerMonitorV2 (TumatraPDF.exe.manifest:25-26).

Crispness rule: GDI+ text needs SetTextRenderingHint(TextRenderingHintClearTypeGridFit) (GdiPlusUtil.cpp:25, HomePage.cpp:1364/2004, TabsCtrl.cpp:41/152/403). Do NOT use InitGraphicsMode() where 1 px rects/bars must stay crisp (heatmap cells, progress bars) — also enables SmoothingModeAntiAlias.

Mandatory rules for new UI:

1. New text = DsFontFamily() + DsFontSizeLabel()/DsFontSizeTitle(); never literal family.
2. GDI+ = DsFontSizePx(hwnd, pt) + UnitPixel; never points overload on DPI-aware surface.
3. GDI = HdcCreateSimpleFont (does MulDiv); never raw lfHeight constant.
4. Always set ClearType hint on fresh GDI+ Graphics from HDC.
5. Mono (Consolas) and serif (Georgia) = deliberate per-surface, not defaults to spread.
6. Verify dark AND light via §6.2 screenshot loop; no screenshot = not done.
7. Out of scope: changing families. Document only what exists.

## 7. Dual namespaces — HARD rules (project bug history)

- **virtual pageNo vs physical pageNo** (TC2 crop): features MUST route through
  `PhysicalToVirtualForRect` / `VirtualToPhysical...`; check
  `IsViewportCropV2Active` for layout truth. Name vars `vPage`/`pPage` — never
  bare `pageNo` in mixed code (TC2 FASE 5/6 bugs, cloze mapping s8).
- **screen coords vs page coords (PDF points)**: `CvtToScreen` returns
  viewport-relative (moves with scroll) — delta-scroll idiom, not absolute
  positioning. Card bounds = PAGE coords; masks painted via per-quad rects.
- Any new coordinate crossing = comment naming both spaces at the crossing.
  Trace call-sites with tree-sitter, not eyeball (pervasive mixing broke
  features twice).

## 8. High-return / low-risk improvements (backlog candidates)

| #   | Improvement                                                                                                            | Where                                  | Risk                         | Return                                   |
| --- | ---------------------------------------------------------------------------------------------------------------------- | -------------------------------------- | ---------------------------- | ---------------------------------------- |
| 1   | ✅ DONE s24 — Extract shared dialog scaffolding (class reg + create-center + modal pump) — used by Order/Filter/Config | FlashcardToolbar.cpp                   | low (new helper, mechanical) | high: kills 3x dup, next 4 dialogs cheap |
| 2   | vPage/pPage naming rule + coordinate helpers audit                                                                     | Canvas/DisplayModel call-sites         | none (naming)                | high: prevents recurring bug class       |
| 3   | ✅ DONE s24 — Refresh-hook audit: Clear-ALL now calls FlashcardSidebarPopulate                                         | Commands_Flashcard.cpp + Config window | low                          | high (systemic bug family)               |
| 4   | ✅ DONE s24 — Extract flashcard paint block from Canvas into `PaintFlashcardMasks()`                                   | Canvas.cpp                             | low (mechanical move)        | medium: readable paint chain             |
| 5   | ✅ DONE s24 — xorshift128+ shuffle (rand()%n biased, weak)                                                             | Commands_Flashcard.cpp                 | low                          | medium: quality random for study order   |
| 6   | Deferred — ExtractPageText page-cache generalize (no second consumer yet)                                              | FlashcardSidebar.cpp → EngineBase util | low                          | low now (speculative abstraction)        |
| 7   | ✅ DONE s24 — clang-format of modified files inside cmd/build.ts (vendored excluded)                                   | cmd/build.ts                           | low                          | medium: consistency enforcement          |
| 8   | Deferred — FC-H2: annot scan cache by mtime (big docs; dedicated session)                                              | Flashcard.cpp                          | medium (annot mutations)     | high for large books                     |

FC-M1 (SM-2 unit tests), IO-1..4 (image occlusion) already in TODO.md — not
duplicated here.

## 9. Known traps (project history — read before touching these areas)

- `Vec() = default` explicit → `Foo dlg;` not `Foo dlg{};` (C2512).
- `Fmt` args: Str objects, never `.s` (deleted ctor — compile error, by design).
- WStr has NO implicit `WCHAR*` conversion — DrawTextW/LB_ADDSTRING take `.s`.
- Headers not self-sufficient: include chain before WindowTab.h = Settings→
  DisplayMode→DocController→DocProperties→TreeModel→EngineBase→EngineMupdf→
  base/GuessFileType.h→EngineAll.h. Missing link = cascade errors.
- WM_MEASUREITEM ordering (see §6). `static` fn used before definition needs
  forward decl (FlashcardNavigateToCard ↔ FlashcardApplyStudyOrder).
- Nested struct full qualification: `MainWindow::ArchToolsState::ArchScaleState`.
- NEVER PowerShell `Set-Content`/`WriteAllText` for file content — corrupts
  UTF-8 (mojibake). Edit tool only, even for mechanical renames.
- NEVER `2>nul` (NTFS undeletable file) — `2>/dev/null`. No `&&` (PS 5.1) — `;`.
- premake5 regen strips fork vcxproj sources → LNK1120 later; stash-restore
  `vs2022/` after any premake run.
- Debug deploy = `Compiled\TumatraPDF-debug.exe`; release deploy = `TumatraPDF-portable-win64.exe` / `TumatraPDF-install-win64.exe` via `cmd/build-installer.ts`. There is no plain `Compiled\TumatraPDF.exe` anymore.
- Tests: `cmdId("CmdName")` never hardcode ids (lint enforces); log-SLICE
  assertions (rotation-safe); GUI card-creation needs RETRY loop; tab navigation
  BY FRAME TITLE (About tab shifts indices); long repro fail → run minimal
  isolation test before touching code (s21 lesson).
- Posted WM_KEYDOWN does NOT update GetKeyState — synthetic-input tests use
  wParam flag fallback (MK_ALT pattern).
- Per-exe portable app-data: study JSONs keyed MD5(filePath) under
  `FlashcardStudy\` (or the configured study dir) — Config window's clear-selected keeps per-book isolation (s24).
- Hand-rolled JSON parsing: when searching a field NAME (`"rating"` without
  quotes), the match position + name length lands ON the key's CLOSING QUOTE —
  skip it before expecting the `:` (s24 parser bug: every StudyLoad returned
  all-zero states since s14; found via the Config window's stats).
- `compactStruct` settings accept Bool/Int/Float/Color ONLY — a Str field makes
  the startup validator `ReportIf(!IsCompactable(...))` fire (exit 105 "debug
  report, not crash" in sumlog). Str settings go in non-compact structs /
  top-level (pattern: `flashcardStudyDir` on GlobalPrefs).
- `gen-code.ts` needs `cl` on PATH (dies at genVirtKeys otherwise) — settings
  alone: `bun cmd/gen-settings.ts` runs standalone and writes both parts.
