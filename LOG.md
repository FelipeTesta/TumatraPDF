## 2026-12-17 (s111) — Pre-release audit batch: data-loss race fix + gate clean-build wipe fix + session-history fix + 3 audits

### Added
- 3 read-only pre-release audits (artifacts %TEMP%/opencode/artifacts/{responsiveness-audit,tmt-userdata-audit,flashcards-due-audit}/phase1/): (1) Win32 UI responsiveness vs web best practices — app already partial-responsive (PerMonitorV2 manifest + proportional sidebars rc.dx/4 + rebar rewrap); gaps F1 raw mins not DPI-scaled, F2 no width breakpoints (structural), F3/F5 fixed DIALOGEX clip + HandleToolbarOverflow no-op (ToolbarLayout.cpp:303). (2) .tmt userdata read/write — F1 HIGH data-loss race (real, Fixed below), F2 256-entry cap (LzmaSimpleArchive.h:17), F3/F4 corruption-no-recovery / migration-never-retried. (3) flashcards due/queue — Q1 studyOrder={tab,cardIdx} not rebuilt on mid-session add/delete (MEDIUM, bounds-guards only), Q2 toolbar count ignores filters, P1 stars (PDF author) vs due (sidecar) cross-store, SM-2 spec deviations (Again changes EF+interval0, no clock seam); star ease modifier CONFIRMED correct. All deferred findings -> TODO "Pre-release audit follow-ups (deferred)".

### Fixed
- F1 (CRITICAL data loss): the flashcard auto-save worker (Commands_Flashcard.cpp CreateThread ~:1023) and the UI reading-stats/profile writes (ReadingStats.cpp:248, ProfileData.cpp:3198) both ran UNLOCKED SidecarWrite whole-container read-modify-write on the same .tmt -> concurrent saves could lose the other side's entries. Fix: reentrant file-static CRITICAL_SECTION in SidecarContainer.cpp (RAII SidecarLock on Write/Read/ReadRaw/Exists/EnsureMigrated/MigrateLegacy); no deadlock (reentrant same-thread covers nested migration, single lock, held only over file-I/O + MoveFileExW, no pump). Only SidecarContainer.cpp 55+/0-.
- BI-2 (gate reliability): verify-batch.ts step-3 "clean build" wipe `execFileSync("rm","-rf")` + empty catch was a SILENT no-op on Windows (rm not on system PATH -> ENOENT swallowed) -> out/ never wiped -> the gate's "clean build" was an incremental link over stale objects (AGENTS 6c lesson 5). Fix: fs.rmSync(recursive+force) + assert out/ gone + refuse-to-build-on-failure.
- Session study-history hidden after tab-group delete: HomePage.cpp:2188 filtered session rows by groupExists, so study history of deleted tab groups vanished from the UI (data persists in study-sessions.txt; DeleteTabGroup/FreeTabGroup never delete it). Fix: drop the filter -> show every session with readSec+fcSec>0 (incl. deleted groups).

### Verified
- Incremental builds 0 errors / 0 warnings (HomePage + SidecarContainer). ad-hoc-sidecar-container PASS (nested-migration reentrancy, no hang) + ad-hoc-fc-invariant-hermetic PASS (F1 fix; agent ses_d7b759d4bffe788Hru8qXZoUNH).
- Gate FULL GREEN (6/6 steps, 15/15 tests; encoding + fixture-guard + flow-map clean) on the TRUE cold build now enforced by the BI-2 wipe fix — this also clears the s110 "gate NOT VERIFIED — re-run on idle" note (HEAD carries s110 + this batch). Release prep state: CURR_VERSION=1.0.25, CHANGELOG v1.0.25 complete, README.es in sync, Compiled/ regenerated (release build 0/0).

## 2026-12-17 (s110) — Autoroller render-path perf: #2 skip-repaint + #4 cached shifted rects

### Changed
- #2 skip-repaint (AutoScroll.cpp tick tail + AutoScrollState snapshot): tick skips the band invalidate when the line's INTEGER row did not move AND every band input unchanged (vp x/y/dx/dy, cycleStep, direction, cycleCount, `gPageLayoutEpoch` = bumped by every Relayout: zoom/rotation/mode/trim/document/media-box). Tile completions repaint on their own (PageVisibleNearby → RepaintDisplay) — skip never strands a ready tile. MEASURED (temporary [ar-perf] counters, since removed): invalidations 1023→99 per 20s at 6px/s = **-90.3%**; 4.5% at the 80px/s ceiling (line ≥1px/tick — honest, no fake win).
- #4 cache shifted rects (Canvas.cpp preview pass + AutoScrollState.previewRects): the SHIFTED RecalcVisibleParts result cached keyed by (owner dm, vp, offset, pageCount, epoch); HIT = copy loop, MISS = recompute+store. Unshifted restore always recomputes (authoritative for hit-testing). MEASURED: shifted recomputes 1472→3 per 20s run — misses = exactly the 2 cycle advances + startup (99.8% hit); cache invalidates PRECISELY on anchor change.
- `gPageLayoutEpoch` (DisplayModel.cpp, extern int): bumped at the end of every completed Relayout — the sole writer of pageInfo->pos is CopyDocumentLayoutToPageInfo (Relayout-only), grep-verified. Global (process-wide) — a relayout in another window over-invalidates (safe direction).

### Verified
- 5 autoroller probes GREEN standalone on the optimized build (autoroller 6m03 bandselect/multipage/grid/wheel/flicker; reverse c/d/e/trim/f/g/h; semantics §§11-12 pause/resume; geometry cut==peru + no seam; lag O-drag legs). Builds 0 errors / 0 warnings ×3. Temporary instrumentation REMOVED + rebuilt.
- Gate --fast ×2 RED on step 4 ONLY, both environmental: run 1 = bandselect speed-up headless flake (32s, same test PASSED standalone 20min earlier); run 2 = control-pipe ENOENT ×2 at app startup (11s — the s109 congestion signature). Different tests, different signatures across runs ⇒ non-deterministic; lag/semantics/geometry (the deterministic cut==peru/band/skip/cache legs) green in BOTH gate runs. Gate NOT VERIFIED on this machine — re-run on idle before landing. Artifact: artifacts/autoroller-perf-opt/changes.md.

## 2026-12-17 (s109) — Autoroller phase2: unified FORWARD-neighbor preview anchor (both directions) + flicker parity

### Changed
- Preview anchor is now ALWAYS the FORWARD neighbor (`posY + AutorollerCycleStep`) in BOTH directions — the item-1b mirrored anchor is removed at all 5 sites: Canvas `paintViewPortOffsetY`, `AutorollerBandOffsetY` (hit-test), prewarm `segmentP`, Geom `aheadY` (all route through the seam), and the `reverseGeom`/`backSegment` backward scan is DELETED (the forward walk covers the always-forward segment). `autorollerDirection` now drives ONLY lineY motion + boundary actions. PageVisibleNearby protection mirrors the painted segment `[vp.y+step, vp.y+step+dy)` in both directions (seam formula inlined — render-worker threads, no window pointer; covers the overlap strip when O>0). Tick invalidate bottom extends to vpDy when O>0 (followup-25 (d): the overlap strip the next cycle re-shows no longer goes stale).

### Verified
- Fail-before RED (old build): reverse probe leg e `band is not the forward neighbor (ONE AHEAD): median row above=28 below=23` — the old band was ONE BACK (grid row 0 = PDF bottom ⇒ forward neighbor = SMALLER rows). Post-fix GREEN + gate NOT VERIFIED — machine congestion blocked every retry (control-pipe ENOENT ×3 under load, LNK1104 DLL-lock build race with a stray test process, PTY timeouts ×2); builds 0 errors / 0 warnings ×3; the SAME binary ran fine mid-gate (mode-semantics exit=0, geometry m1 speed-ceiling green) ⇒ binary healthy, runtime verification incomplete. Multipage legs converted to inter-frame-variance asserts (blankFrac demoted to logged diagnostic — research (g)); mp-flicker reverse leg NOT VERIFIED headlessly (focus flake — logged + user manual check). Rerun the gate on an idle machine — artifact artifacts/autoroller-reverse-anchor/phase2/changes.md.

## 2026-12-17 (s108) — Autoroller followup-25 phase 2: item-2 multi-page BLOCKED (evidence) + item-5 band-selectable fix

### Added
- Item 5: `AutorollerBandOffsetY` (AutoScroll.cpp/.h) + hit-test offsets at `OnSelectionStart`/`UpdateTextSelection` (Selection.cpp) — band drags hit-test the PREVIEW content (+step fwd / −vp.dy rev, anchor-frozen by anchor-row recompute; 0 = no-op outside the band). Probe + gate: artifact artifacts/autoroller-followup-25/phase2/changes.md; runtime NOT VERIFIED (posted cross-process canvas mouse messages yield no verifiable selection in this env; needs an in-process drag hook — SumatraControl.cpp out of write set).
- Item 2 probe (`multiPageCheckOnFixture`): multi-page segment reached (nParts=2, geometry GREEN: cut==peru, ΔposY==step) but band blankFrac 0.994 — eviction gate no-op, worker-drop guarded, cap-2 fits 2 pages → mechanism in RenderCache::Paint/RenderFinishedAsync (unread) → BLOCKED, no production edit (amendment: RenderCache only per proven cap/eviction).

### Verified
- Phase 2b (verification-only, NO production changes): item-5 runtime VERIFIED — new test hook `TestBandDragSelect = 128` (appended at the END of both ControlCmd enums; SumatraControl.cpp + cmd/control.ts) anchors via `RunOnUIThread(OnSelectionStart)` + real WM_MOUSEMOVE/UP + `GetSelectedTextTemp` read-back: band drag == post-advance content at the SAME box (preview labels one step ahead, "P1C6R26 x=500 y=2500..."), cross-line drag frozen in preview space; cycle-free drag + exactly-one-step advance asserted. Probe-found root causes: (1) lazy text extraction — `IsOverText`/`HasTextForPage` false until `GetTextForPage` warm-up (synthetic drags never move the mouse); (2) layout-dependent IsOverText press gate — the stopped view has no text at the anchor row, so the hook calls OnSelectionStart directly (gate bypass disclosed; the offset code under test runs verbatim). Regressions reverse+lag GREEN; multipage leg RED by design (item-2). Artifact: artifacts/autoroller-followup-25/phase2b/changes.md.

## 2026-12-16 (s107) — Autoroller followup 134: wrap-on-scrub-top + fractional wheel accumulator + trim-gated blue line

### Fixed
- 1c: wheel-up scrubbing the line TO the cycle top WRAPS event-side — scrub-result trigger (`notches>0 && y<=0` after clamp) replaces the prev==0 revert fast-path that lost the race against the live WM_TIMER (line pinned at top, reverse never established). Trigger: direction=-1; cycleCount>0 + proven MoveDocBy-back → cycleCount--, lineY=vp.dy, full invalidate; else PARK at top. §11 fast-path legs stay green (wheel probe headroom guards).
- 3: fractional wheel-notch accumulator (`autorollerWheelAccum`, MainWindow.h AutoScrollState) — touchpad sub-notch deltas accrue to WHEEL_DELTA instead of each consuming a full 48px step (normal-scroll parity); ±1 fallback deleted; reset at autoroller start.
- 4: blue lag line paints + drags ONLY while Trim Config is open (`trimConfigMode != 0`; drag gate mirrors the paint gate's `active || autoPausedByTrimConfig` — the dialog pauses the roller, so a bare flip would never fire); TrimConfigDialog OnSave/OnCancel cancel a live lag drag (WM_CLOSE routes to OnCancel). O keeps APPLYING when trim is off (visibility+drag gated only).

### Verified
- Fail-before RED (pre-fix build): wrap leg "line pinned at top, reverse never established (120 real-timer attempts)"; TP-1 3x30 scrubbed 139px (>=48) + TP-3 10x-12 moved 485px (pre-fix 10x48=480); trim-OFF 2 blue rows with dialog closed (lag=201). Post-fix: ALL probes + gate GREEN — artifact artifacts/autoroller-followup-134/phase2/changes.md.

## 2026-12-16 (s106) — Autoroller blue lag line O (item 4)

### Added
- BLUE LAG LINE (item 4): the seam `AutorollerCycleStep(win)` body replaced with `vpDy - clamp(O, 0, vpDy-1)` (O = `gGlobalPrefs->autorollerContinuationOffset`, clamped on EVERY read) — forward advance, reverse boundary and wheel revert all keep routing through the one helper. A 2px BLUE line (named constant `RGB(0,80,220)`, both themes, ALWAYS drawn — even at O=0, row = viewport bottom) paints at row `vpDy - O` in `AutorollerPaintContinuation`; the repeating strip `[vpDy-O, vpDy)` re-appears at the top next cycle. Click+drag the blue line changes O live (Canvas DOWN/MOVE/UP branches; gates `autorollerMode && active && !trimConfigMode` + align/crop yield; tol `DpiScale(8)`; clamp `[0, vpDy-1]`; raw pref write — readers clamp; flag `autorollerLagDragging`, MainWindow.h). Anchor chain shifted by O: Canvas `paintViewPortOffsetY` forward = step; Geom `aheadY` forward = `viewPort.y + step`; prewarm segment y = step; tick invalidate band covers the blue row; ETA rate scales by `step/vpDy` (O=0 → identical). Hook: `lag` int appended at the VERY END of TestAutorollerState (after `direction` — positional parsers safe).
- Probe `tests/ad-hoc-autoroller-lag.ts` (NEW file, registered in before-release.ts): fail-before RED (no lag field) + legs O=0 advance==vpDy / O>0 advance==vpDy-O / blue pixels at row vpDy-O / drag-up-increases-O / clamps 0 + vpDy-1 / reverse -(vpDy-O) / wheel concurrency. DPI lesson VERIFIED in-run: posted coords arrive x1.25-virtualized AND the PrintWindow capture truncates to ~0.8x logical height (blue row lands inside only when O > ~0.25*vpDy); the reverse fast-path needs the tick to add <1px between wheel-ups → default speed + post/read with no sleep (ceiling speed never fires it).

### Changed
- SETTING REVIVAL: `AutorollerContinuationOffset` default 10 → 0 + description rewritten (gen-settings.ts → regen Settings.h via `bun cmd/gen-settings.ts`; full gen-code fails on this box — genVirtKeys cl.exe include path — pre-existing, orthogonal). TrimConfigDialog label → "Autoroller overlap (px):", Reset → 0. NO prefs migration (architect decision): users with a stored 10 see O=10 on first run.

### Verified
- Fail-before RED: `RESULT|FAIL|...|FAIL-BEFORE: TestAutorollerState exposes no trailing lag field` (exit 1). Post-fix: ALL lag legs PASS (31.2s; O=251 advance==vpDy-O; blue pixels row 547; clamps 797/0; reverse O=101). Gate --fast GREEN (4 probes: autoroller/reverse/mode-semantics/mode-semantics-geometry; encoding/generated/fixture-guard/flow-map PASS). Builds 0 errors / 0 warnings. Screenshots: tests/tmp/autoroller-lag-{O0,blue-line,final}.png (single theme — no theme-toggle hook on the control pipe; light-theme shot NOT VERIFIED, disclosed). Artifact: artifacts/autoroller-item4-lagline/phase2/changes.md.

## 2026-12-16 (s105) — FC toolbar count label no longer overwritten by "Ranking"

### Fixed
- The flashcard toolbar's first label (item 0) showed "Ranking" instead of "Cards: N/N/N | " after the first relayout: `EnforceToolbarTextButtonWidths` wrote the pad text + pinned size BY COMMAND and the FC toolbar has TWO id-0 buttons (Cards idx 0, Ranking idx 13) — comctl first-match made the Ranking iteration's write land on Cards. Both writes switched to `TBIF_BYINDEX` + loop index (Toolbar.cpp); `FlashcardToolbarUpdateCount` dwMask hardened with `TBIF_BYINDEX` (FlashcardToolbar.cpp). Probe `tests/ad-hoc-fc-toolbar-count-label.ts` (registered in before-release.ts).

## 2026-12-16 (s104) — Autoroller stable reverse sequence (item 1b — direction mode)

### Added
- STABLE REVERSE (item 1b): wheel-up at the cycle start engages a stable reverse mode (`autorollerDirection`, MainWindow.h) — the line ASCENDS bottom->top, the band shows the viewport ONE BACK (`paintViewPortOffsetY = direction>=0 ? vp.dy : -vp.dy`, Canvas.cpp; Geom aheadY direction-aware + reverse back-segment parts scan, AutoScroll.cpp); the reverse boundary (lineY<=0, direction<0) moves the view back one `AutorollerCycleStep` + `cycleCount--` + the line wraps to the bottom (seam helper: item 4 replaces the body with vpDy-O); at the doc top it PARKS (lineY=0, silent, active stays 1, self-healing via wheel-down). Wheel-down resumes forward (direction=+1). Direction persists across trim pause/resume + resize (no writers there).
- Hook: `direction` int appended LAST in TestAutorollerState (item-4 seam; probe index 32+min(nParts,6)*9+4) — end-append keeps every existing probe parser's fixed indices intact (insert-after-gContBottom would shift rects/label/parts and break the three off-limits probes).
- Probe `tests/ad-hoc-autoroller-reverse.ts` (registered in before-release.ts): legs c (stable reverse) / d (boundary math) / e (band mirror = ONE BACK via cellFromColor) / trim (mid-reverse persistence) / f (doc-top park) / g (wheel-down resume) / h (speed regression). Fail-before RED on the transient item-1 revert; collect-and-throw (no silent skip).

### Changed
- Wheel intent reconciliation (deviation from plan step 4, D2 in the artifact): direction=-1 engages ONLY inside the revert fast-path (lineY==0 && cycle>0); mid-cycle wheel-up stays pure scrub. The literal "every wheel-up sets -1" broke semantics §11 (Leg B->A parks the roller -> first-cycle timeout, reproduced x2) + the ad-hoc wheel leg ("advance stopped after the input") — both must pass unchanged; the reconciled form preserves the user verbatim ("scroll the line to the top reverts + the reverse sequence") + both probes + the new probe.
- Forward boundary guarded by `direction > 0`; tick advance `+= direction * pxPerSec * dt`; all cycle-step sites route through `AutorollerCycleStep(win)` (returns vp.dy; item-4 seam).

### Verified
- Fail-before RED (2m57s): legs c (posY 1596->3990 forward re-advance, non-monotone, dir absent) / d (no wrap) / trim / e / f (no park: cycle=16 posY=12768 spin) / g FAIL on old code; h PASS. Post-fix: reverse ALL PASS (1m19s; band mirror row above=28 below=23; park held active=1 lineY=0; resume dir=+1 lineY 0->149). semantics PASS (1m52s), geometry PASS (4m04s), ad-hoc-autoroller PASS (3/3 standalone). Gate --fast run 3 GREEN (4 passed, 0 NEW FAILURES, fixture-guard clean, flow-map clean); runs 1-2 RED on congestion flakes in PRE-EXISTING legs (cut/peru ±6 borderline 9px single-capture; §6i stale baseline under a ~4.5s resize delay — rescale math proven correct IN the failure output: 451/798=0.565 -> 338/598=0.565; line-window timeout, no self-heal) — idle rerun per the brief rule -> green. Builds 0 errors / 0 warnings. fc-vs-snapshot: AutoScroll/MainWindow/Canvas = only intended hunks; SumatraControl restored + re-applied in fc output (diff 14 lines, all mine) after the first in-place fc reflowed unrelated dirty flashcard regions. Artifact: artifacts/autoroller-item1b-reverse/phase2/changes.md (+ gate-final.txt / gate-rerun.txt).

## 2026-12-16 (s103) — tiled OCR scans pan instead of dragging the page image out

### Fixed
- `IsFullPageImage` (Canvas.cpp) now sums the page's IMAGE element rects via the non-blocking `TryGetElements`: sum >= 0.8*pageArea -> full-page (pan). OCR'd scans sliced into strips (user's real file pages 302-309: 12 bands x 7.5% + footer = 92% coverage) defeated the single-image 0.8 area rule -> `imageDragPending` armed on page background. No-text scans (s36-az) + text-PDF figure drag-out (s31) unchanged. Probe `tests/ad-hoc-scan-pan.ts` (tiled-ocr FAILS pre-fix = fail-before proof) + fixtures + generator `ad-hoc-scan-pan-gen.py`; issue-2799 + fast gate GREEN.

## 2026-12-16 (s102) — mode-semantics probe split for the gate cap (TEST-ONLY, no product change)

### Changed
- `tests/ad-hoc-autoscroll-mode-semantics.ts` split (the s101 gate-TIMEOUT fix; cap 300s/test, verify-batch.ts:496): §§4-§10 (mid-doc pixel M1/M2, line/cut alignment, resize, hold refusal, prewarm, end-stop, seam) → new `tests/ad-hoc-autoscroll-mode-semantics-geometry.ts` (registered in before-release.ts only); §§1-3 + §§11-§12 stay. §4 went to the geometry file because the brief's "fast = §§1-4+§11-§12 ≤150s" is infeasible on the measured totals (§11+§12 alone ≈155s, s101). Every assert verbatim (parity: 111 calls + 1 dup'd fn def); helper block duplicated (probes stay self-contained); the top app is closed before §11 in the fast file (the original closed it mid-§4) so §12's canvas lookup stays unambiguous. Result: fast 1m54.9s + geometry 4m6.0s standalone; gate --fast GREEN (3 passed, autoroller 3m0.1s).

## 2026-12-16 (s101) — Autoroller reverse cycle (item 1) + trim-pause line visibility (item 3 G1/G2)

### Added
- REVERSE CYCLE (item 1): wheel-up / CmdScrollUp at the cycle start (`lineY==0`) after >=1 cycle advance reverts the last advance — `MoveDocBy(0, -vpDy)` (reading position back one viewport), `cycleCount--`, line jumps to the BOTTOM (`vp.dy`), full-canvas invalidate + `RecalcAutorollerEta` (`AutorollerWheelDelta`, AutoScroll.cpp). Top-of-document guard: viewPort.y compared before/after the move — clamped at 0 = no-op (no cycleCount/lineY change). `[autoroller] revert cycle= posY= lineY=` log line = the probe's subject-exercised proof.

### Fixed
- Trim-pause G1 (TrimConfigDialog.cpp): `ShowTrimConfigDialog` create-failure path now calls `AutoScrollResumeFromTrimConfig(win)` before `delete wnd` — Create paused the autoroller before failing; before, the autoroller stayed paused forever with no dialog to resume it. (Code-proven — a forced create failure is not automatable.)
- Trim-pause G2 (Canvas.cpp + AutoScroll.cpp): the peru line + continuation band VANISHED while the trim dialog paused the autoroller (paint gates required `active`; pause sets `active=false` — state preserved the lineY but the user saw the autoroller disappear). All three gates now allow `autorollerMode && (active || autoPausedByTrimConfig)`: the band block (Canvas.cpp:5075), the paint call (Canvas.cpp:5477) + the `AutorollerPaintContinuation` guard mirror (AutoScroll.cpp:1450). The line stays visible IN PLACE, frozen; save/cancel resume keeps lineY exactly (AutoScrollResumeFromTrimConfig never touches it — pinned by the probe).

### Verified
- Fail-before: §11 FAILS on old exe ("wheel-up at lineY==0 never reverted — no bottom jump caught in 80 attempts" — the cycle ran, the scrub loop ran, the old code clamped silently); §12's G2 discriminator is code-proven pre-change (gate required `active`, pause → `active=false` → no paint). Post-fix: §11 PASS ("revert caught: cycle=0 posY=0 lineY=798/798" + top-guard no-op pinned) + §12 PASS ("pause froze the line at 200 (peru=200 visible), resume kept it (205), then advanced (211)") — ALL §§ PASS (6m45s) + ad-hoc-autoroller PASS (3m4s). Builds 0 errors / 0 warnings; fc-vs-snapshot = only the intended hunks (one clang-format churn line reverted).
- Gate caveat: the fast gate's 300s/test cap (verify-batch.ts:496) vs mode-semantics ~6m45s runtime (the §11/§12 legs added ~155s to a file already at ~4m9s + in-test build ≈ near the cap) → step-4 TIMEOUT on that test only; both tests PASS standalone (verbatim in the handoff artifact). Architect decision needed: split the legs / raise the cap / accept standalone.

## 2026-12-16 (s100) — Autoroller menu = mode selector only (never starts)

### Fixed
- The right-click dropdown pick no longer starts reading: pick = STOP running reading + switch mode + label ONLY (`AutoScroll.cpp:787` `willRun = flipMode ? false : !active`; the 2 menu-path `AutoScrollToggle(win)` start calls deleted — SumatraPDF.cpp kAutorollerMenuAutoscroll + SumatraControl.cpp action 3). Left click then starts/stops the CURRENT mode in place. Hook action 1 (the only 1-arg `AutorollerToggle` call — default `flipMode=true`, AutoScroll.h:53) recomposed = mode pick + in-place start, keeping its "enter + start" contract.

### Verified
- Fail-before: §3's new assert FAILS on old exe ("the menu pick must NOT start the Auto-scroll, got active=1"); post-fix semantics §§1-10 PASS (4m9s) + ad-hoc-autoroller PASS (2m58s); fast gate GREEN (2 passed, 0 NEW FAILURES, fixture-guard clean). ad-hoc-autoroller.ts:893-902 `back2` leg compatible as-is (asserts mode+label only — file untouched).

## 2026-12-16 (s99) — Release audit fixes: enum parity, end-stop restore, band overlap (A1/A5/A7/A2)

### Fixed
- The control-pipe TS enum was off by one on TWO hooks: `TestPageHold` TS=74 vs C++=73, `TestGetZoom` TS=75 vs C++=74 (control.ts:73-74 → 73/74). LIVE: `ad-hoc-page-hold.ts` (tracked, manifest-registered) dispatched its hold calls into the TestGetZoom handler — "Invalid response format: expected list of 7 ints, got [-99]" → all scenarios PASS now. Full 120-entry diff: these were the ONLY mismatches.
- The Autoroller END-STOP paths (3 tick sites: pre-check / timer expiry / in-cycle) leaked the start's side effects: no display-mode restore (saved-mode record left dangling → mode stuck Continuous, and the record leak meant even a later normal stop never restored it) + `autorollerPreviewActive` stuck true (render worker kept warming the segment forever) + stale button label. All three now restore the mode + clear the preview + update the label (the stop path's mechanism). The test-hook stop (action 2) gets the same restore + InvalidateRect.
- The Autoroller band now OVERLAPS from row 0 (A2, user report "first ~5px render wrong"): the old clip started at `offset` (10px) → rows [0,10) showed the CURRENT viewport content while the next-viewport content's top 10px were clipped (the seam cut text). Canvas band top → 0 + Geom `avail = lineY` / `clipRect{0,0,...}`. The offset setting stays in prefs (VESTIGIAL — TrimConfigDialog still edits it; cleanup decision pending). The contTop asserts in ad-hoc-autoroller.ts now expect 0.

### Verified
- Fail-before + pass-after: §9 (end-stop: `isCont 0 -> 1` leak pre-fix; `isCont 0 -> 0, label="autoscroll"` post-fix, start+end-stop log lines prove the subject) + §10 (seam: strip=22 vs band=17 pre-fix → strip=18 band=17 post-fix, cut==peru 280~280) in `tests/ad-hoc-autoscroll-mode-semantics.ts`; `ad-hoc-page-hold` both states ([-99] misparse → PASS 14.5s); `ad-hoc-autoroller` green with `contTop=0` / `draw=5,0`. Semantics §§1-10 PASS (4m8s), autoroller PASS (3m2s). Builds 0 errors.
- FULL gate: 14/15 suite tests PASS (exit=0); `ad-hoc-save-existing-pdf` FAILS "TestCreateAnnotationAtPoint point not on any page" — PRE-EXISTING, unrelated to this batch (annotation-layout hook; no recent gate ran it — the --fast runs only execute requested tests; this batch touches no annotation/layout/save path) → gate RED on that ratchet only; needs its own triage (baseline or a fix batch).
- Compiled regenerated (`bun cmd/build-installer.ts`, Release x64, 0 errors): portable+install SHA-256 `828E99657451E80839F93E488D2732B10B356F1AF98FB6BD99A331DF65043857` (2026-12-16 13:19:44, 11366400 bytes; pre-batch D8BFF33D...); debug exe + DLLs INTACT (hashes unchanged); smoke: release portable launched (`-for-testing` + unique `-appdata`), window 'TumatraPDF' created, closed clean. NO version bump (publish awaits the explicit command).
- Follow-up batch triaged the save-test RED above: NOT a regression — test hardcoded (100,100) (valid DEFAULT layout only); portable `out/dbg64/TumatraPDF-settings.txt` (canvas 1316x606, page1 x=415) put it off-page (2x2 proven: exe±settings × main/baseline). Test-only fix: point DERIVED from `TestGetCanvasInfo` first-shown-page center (bounded retry; THROW if no page — never skip). Hermetic both ways (with-settings PASS 16.1s @647,318; without PASS 17.5s @386,479; settings Move-Item dance, restored byte-identical). FULL gate GREEN: 15/15 PASS, 0 baseline failures. Caveat: gate's `rm -rf out` silently no-ops (execFileSync no shell, rm not on PATH) → incremental build (no C++ delta this batch) + settings survived → gate test ran WITH settings.

## 2026-12-16 (s98) — Autoroller prewarm predicate + refusal restore (audit F2/F3)

### Fixed
- The Autoroller's speculative prewarm compared a CLIENT rect (`pageOnScreen.Bottom()`) against a CANVAS coord (`viewPort.y + viewPort.dy`): mid-document it warmed the pages BELOW the next-viewport segment instead of the segment (a deep page's client Bottom() exceeds the canvas coord), saturating the cap-2 speculative queue while the segment tiles stayed cold (preview placeholder latency). Both prewarm loops (start + tick) now test the CLIENT band `[dy, 2*dy)` by intersection — the SAME window `AutorollerContinuationGeom` paints from (measured: pre-fix warmed [1..8] n=205; post-fix warms the segment page only).
- A Page-Hold-REFUSED Autoroller start no longer leaves side effects: the continuous display-mode switch + `autorollerPreviewActive=true` applied before the refusal check are restored by it (saved-mode bookkeeping — the stop path's mechanism). Before: a refused start flipped Single→Continuous for good AND leaked the saved-mode record (the next start saw "already continuous", cleared the record, so even a later normal stop never restored the mode).

### Verified
- Fail-before + pass-after probes in `tests/ad-hoc-autoscroll-mode-semantics.ts` §7/§8: §7 (Hold active → start refused → `isCont` unchanged; the hold-active + refused log lines prove the subject), §8 (prewarm request log lines at posY=0 AND posY>0; the warmed page set must be the segment — flood bound ≤5). Observable: the `[autoroller] prewarm` LogInfo lines in sumlog.txt (rcLogf is compiled off — `gLogRenderCache=false`, RenderCache.cpp:75). Build 0 errors. Fast gate GREEN (semantics + autoroller, 2 passed, NEW FAILURES: none).

## 2026-12-14 (s97) — The Autoroller shows the next viewport position

### Added
- The Autoroller's continuation is a VIRTUAL SUB-WINDOW: the normal render repeated with the viewport shifted one viewport ahead, clipped to the band above the descending line (no bitmap overlay, no second canvas layer stack). The coordinate origin is ONE: the paint-time offset is applied where the page rects are computed (`RecalcVisibleParts`, `pageOnScreen = pos - vp`), so the page rects, the visible ratios and the viewport shift together.
- The line sits EXACTLY on the render's cut edge (one origin: the clip is `{vp.y+offset, vp.y+lineY}` and the line is drawn at `vp.y+lineY`; the offset `A` lives above the revealed content, so the last sentence is never cut) and is drawn in peru (#CD853F) in both themes.
- **The mouse / touchpad scroll drives the CUT, by direction**: scrolling down ACCELERATES it, scrolling up REVERTS it (bounded to the cycle's start). `AutorollerWheelDelta` = 48 device px per notch, consumed in the wheel handler so the VIEW NEVER MOVES (a scrolled view would shift the band and show the wrong content). The trackpad's momentum is consumed immediately (a burst applies proportionally, with no delayed jump). The arrow keys follow the same rule: UP/DOWN drive the cut, LEFT/RIGHT are ignored while the Autoroller is on.
- The test fixture `tests/autoroller-grid.pdf` + `tests/autoroller-grid-8p.pdf` (generated by `tests/gen-autoroller-grid.ts`): a 6x30 grid of cells whose COLOR encodes the position (the hue = the column: warm left / cold right; the value = the row: light top / dark bottom) + the cell's coordinates as text. The generator self-checks the xref, the content streams and the color separation, and exports the decoder (`cellFromColor`) so the probe reads the exact visible cells.

### Fixed
- The preview's pages are rendered: the render worker accepted only the pages near the CURRENT viewport, so the next viewport's pages never rendered (`RenderCache`'s worker guard + `PageVisibleNearby`). The preview now tests the next viewport's band while it is active.
- The blank band (19 rounds): the tick invalidated only the strip AT THE LINE, so `buffer->Flush(hdc, paintRc)` never carried the preview to the screen - the tile WAS in the cache (`Add p2 hasSpace=1 cacheCount=1`) and WAS blitted (`PaintTile p2 entry=1`). The tick now invalidates the WHOLE band.

### Verified
- The probe `tests/ad-hoc-autoroller.ts`: portrait the blue band rows 0->478 (lineY=480), landscape 48->244; the geometry asserted with NO tolerance (`contTop == posY+10`, `contBottom == posY+lineY`, the line's y == the clip's bottom); the cycle advances exactly ONE viewport (`posY 0->797` with `vpDy=798`; the 8-page fixture: `0->798`); the grid reads the zoom band one viewport below (the median row 25 above the line vs 27 below) and the two-columns case the warm column on the left (col 0) / the cold on the right (col 1); the pre-jump band == the post-jump viewport, pixel for pixel. The analyzer: before `blue NONE, band white 0->610` -> after the blue band growing (pw-4 h=9 -> pw-9 h=233). Build 0 errors / 0 warnings, the fast gate GREEN.
- The RESET: the line reaches the bottom of the band (793 of `viewPortDy 798`) and after the cycle it is back at the top (`lineY 0`) with the position advanced by exactly one viewport (`posY 0 -> 798 == viewPortDy`).
- The WHEEL: the baseline cut rate 15 px/s; three notches down -> 15 -> 160 (+144 = 3 x 48 px, consumed at once); up -> 160 -> 1 (the revert, bounded); a burst of ten -> +481 px applied at once, with no delayed jump in the next second. The arrows: LEFT/RIGHT ignored (the position unchanged), DOWN +48, UP -47, and the automatic advance resumes.
- The RIGHT-CLICK DROPDOWN: the items "Autoscroll" / "Autoroller" and the checked flag match the active mode in both directions. The LABEL: exactly "Autoscroll" / "Autoroller" read from the REAL toolbar button (`TB_GETBUTTONINFOW`), in both modes, coherent across a toolbar rebuild.

## 2026-12-13 (s96) — The '5' key and numpad 5 toggle the Flashcard Focus button

### Added
- '5' key (VK 0x35) and numpad 5 (VK_NUMPAD5 = 0x65) now trigger `CmdFlashcardFocus` — recenter the active flashcard vertically in study mode. The handler is a safe no-op outside a study session (returns true early, no crash).

### Verified
- New ad-hoc probe `tests/ad-hoc-fc-shortcut-focus.ts` (registered in `before-release.ts`): with a study session active, scroll the card off-center → post '5' key → card recentered (distance to viewport center shrinks > 50%); same for numpad 5. Outside study: both keys are no-op, app stays responsive.
- Fail-before proof: revert the 2 accelerator lines in `Accelerators.cpp`, rebuild, run probe → FAIL (card does not recenter, timeout). Re-apply → PASS.
- Build: 0 errors / 0 warnings. Fast gate GREEN (6/6). Fixture guard OK.

## 2026-12-13 (s95) — The Filter keeps the selection; the release notes match the app

### Fixed
- The Filter dialog wiped the user's per-document selection every time it opened: the session document list was rebuilt with every row checked and the selection rewritten. The checkboxes are now restored from the window state — the decision table: the switch ON → all checked + write all paths; the switch OFF + an empty selection → all checked + write all; the switch OFF + a selection → checked iff the path is in the selection (the selection is NOT rewritten); a selection that matches no open document → all checked + rebuild (the "at least one checked" invariant).
- The persistence rides on the global prefs: the selection (the paths joined with `\x1F` — `;` is legal in a Windows file name, `\x1F` is not) + the Session-study switch, loaded back into the window at startup. A `Str` CANNOT live inside a `compactStruct` (the settings serializer asserts at startup and the app dies before the control pipe is up), so the selection is a TOP-LEVEL global pref and only the `Bool` switch stays in the compact `FlashcardSettings`. The restore in the MainWindow ctor is null-safe (`gGlobalPrefs` is assigned later, in AppSettings.cpp) and is applied again in `CreateAndShowMainWindow` once the prefs are loaded.

### Added
- The Filter dialog has an **Apply** button again (owner-drawn, right-aligned, the same theme tokens as the other bottom buttons): it applies the expression + the document selection and closes the dialog.

### Verified
- The Filter probe (`tests/ad-hoc-fc-filter-selection-persist.ts`, registered in `before-release.ts`): fail-before on the base (the reopen showed `selectedCount=2` and there was no Apply button) → pass-after. Leg A (the reopen keeps the selection), leg B (Apply applies + closes), leg C (the selection survives a REAL app restart: the settings file is written on Quit and the restored dialog shows the selection), leg D (a capture per theme). Build 0 errors / 0 warnings. The fast gate GREEN (6/6).
- The theme evidence: the app follows the SYSTEM theme (dark on this machine), so the captures seed the theme explicitly — Light mean RGB 234 (95% light pixels), Dark mean RGB 8.4 (97% dark pixels), the Apply rect `526,505,664,560` in both.

### Notes
- The probe isolates the app with `-appdata <dir>` (the env `APPDATA`/`LOCALAPPDATA` overrides are ignored — the app resolves the dir via `SHGetKnownFolderPath`). With the default `RestoreSession=true` the app restores the saved session on start and replaces the command-line PDFs, so the probe seeds `RestoreSession=false`. An assert throw must kill the spawned app: an orphan swallows the next launch as a second instance and the control pipe never appears (ENOENT).
- The release notes (the CHANGELOG v1.0.25 + the README) now describe the Filter as it is (the Apply button + the remembered selection); the Spanish README is re-synced.

## 2026-12-12 (s94) — Autoroller (the descending line + the viewport continuation); the profile freshness fix; the Filter's real card counts

### Added
- **Autoroller**: a second reading mode next to Auto-scroll. A horizontal line descends across the viewport while the CONTINUATION of the current position is revealed above it — the continuation is anchored at the TOP of the viewport and clipped by the line (a 10px gap), the viewport itself does not move, and the continuous layout is used (like Auto-scroll). The reading position advances one viewport height per cycle (`MoveDocBy(0, viewPortDy)`), so what was revealed above the line becomes the content. The mode is picked from the Auto-scroll toolbar button (right-click → Autoroller / Autoscroll, radio-checked; the button label follows the mode), F9 starts/stops, F7/F8 change the speed, Ctrl pauses, the elapsed time counts into the profile, the ETA follows the remaining content, Trim + Two Columns apply, and the mode stops at the end of the document. The gap is a new setting edited in the Trim Config dialog (`AutorollerContinuationOffset`, default 10 device pixels).
- The continuation is drawn from the render cache: the page one viewport ahead is found by its on-screen rect (the only valid source — `CvtToScreen` on a page that is not displayed is garbage), shifted up by one viewport and anchored to the viewport's top; the TC2 column offset is composed explicitly.
- Test-only control hook `TestAutorollerState` (id 121) reports the mode, the position, the line Y and the continuation's draw rect.

### Fixed
- The profile freshness compared the loose profile's mtime against the CONTAINER FILE's mtime — and any container write (the reading-stats accrual) bumps the file's mtime, while `WriteSimpleArchive` re-stamped every entry's `ftModified` with "now". A stale container entry therefore beat a newer loose profile: the restored full profile was ignored and the app loaded the reduced one (the live proof: the loose file was 207,972 bytes with 569 states while the container entry stayed at 4,129 bytes with 16). Now each entry keeps its own mtime, the container's PROFILE ENTRY mtime decides, and ONE helper (`SidecarProfileEntryWins`) is used by both the profile loader and the container reader; the newer loose profile wins and is re-imported into the container.
- The Linux/Wine source list was missing the fork's profile and flashcard sources (`ProfileData.cpp`, `ProfileBackupWnd.cpp`, `ProfileSyncWnd.cpp`, `FlashcardStats.cpp`, `FlashcardChapterPath.cpp`) that the premake list compiles → the link would fail. The lint that catches it now passes (152 patterns).
- The study filter counted the cards of the other tabs as 0: it read `len(tab->flashcard.cards)` — the cards of a tab are lazy and never loaded for the other documents — and the Session study toggle never refreshed the counts. Now a count-only annotation scan (the same pre-filter + group-token grouping as the loader, under the engine's doc lock, no card objects, no tab state) gives the real count at dialog open and after the toggle, and the list repaints.

### Verified
- The Autoroller probe: fail-before on the base (the control hook does not exist) → pass-after (`contTop == posY`, `contBottom == lineY - 10`, the cycle advances the position by one viewport height, F8 speeds the line up, the ETA is plausible, the reading time accrues).
- The Filter probe: fail-before on the base (no `cards<i>` lines in the dump) → pass-after (`cards0=0 | cards1=1` at open, `switch=1 | cards1=1` after the toggle).
- FULL landing gate on `main` → GATE GREEN (6/6). The unit tests: 103,004 assertions pass. The smoke suite: 7/7. The regression suite: 73/80 — the 7 failures are 4 proven pre-existing on `v1.0.24` (`issue-1136`, `issue-1201`, `issue-5870-list-dirs`, `issue-5918`) and 2 flakes (`issue-5866` passes 2 of 3 runs; `issue-5917` passes 3 of 3 standalone) + the mingw lint (fixed above).
- Live validation of the restored profile: the container's profile entry is re-imported from the newer loose file, the loose stats sidecars stay byte-identical, and the reading history (569 states, 316 per-book entries, 58,056 s reading, 8,606 s study, 525 cards) is back.

### Notes
- The Autoroller needs the page one viewport ahead to be in the visible range (its on-screen rect is the only valid geometry source).
- The restored profile carries no checksum token (the app skips the verify) and gets the canonical one on the next save.

---

## 2026-12-12 (s93) — The F7 profile checksum verifies its own files; the full user_data restored

### Fixed
- The F7 profile checksum could NEVER verify a file the app had written: the write-time and the verify-time blanked texts differed (the blanker appended quotes after the opening quote, `TrimWSInPlace` memmoves the very buffer that was being hashed, `ProfReadChecksumTemp` returned a dead stack buffer, and `StrL` on a `const char*` yielded the length 7). Every profile was therefore rejected as "corrupt" → `ProfileDataEnsureLoaded` set `primaryParsedOk = false` → the app fell back to the newest rolling-backup slot and SAVED that stale copy over the good profile. The user's full `user_data` was silently replaced by a reduced one (569 SRS states → 16; 316 per-book entries → 0).
- One canonical scheme now: the writer emits a 32-char placeholder, hashes the file AS WRITTEN, and substitutes the MD5 hex into the same span; the verifier locates the stored hex with a pure pointer scan (no buffer mutation) and hashes the text with the SAME placeholder in place → both sides hash byte-identical text.
- A checksum mismatch is a corruption SIGNAL, not a gate: the parsed content is kept, the mismatch is logged, and the rejected bytes are preserved aside as `<profile>.corrupt-<yyyyMMdd-hhmmss>.json` before anything can overwrite them. The rolling-backup fallback now applies ONLY to an unparseable file.
- The `.tmt` container's profile entry goes through the same verify: when it fails but the loose profile parses and verifies, the loose one wins and is re-imported into the container (logged).

### Restored
- The live profile at `G:\Meu Drive\DriveSyncFiles\TumatraPDF\tumatraPDF-data_1.json` was merged back from the 10:35 snapshot plus the session state of the day: **569 SRS states** (16 from the day + 553 from the snapshot), **316 per-book entries** (23 non-zero: 58,056 s reading, 8,606 s study, 525 cards), and the `readingStats` / `fcStats` / `perDoc` blocks intact. The loose stats sidecars were never touched (identical sha256 + mtime before and after the container migration).
- The live profile was also TRUNCATED (it ended mid-key with a NUL byte — the app parsed the corrupt entry and re-emitted it on every save). The merge skipped that partial entry; the restored file is complete.

### Verified
- `tests/ad-hoc-profile-checksum.ts` phases V1/V2: fail-before on the base (`V1 FAIL: app-written checksum does not verify under the canonical scheme`) → pass-after (`RESULT|PASS|ad-hoc-profile-checksum`: checksum OK, md5 true, container == loose, the `.corrupt-<ts>.json` aside present, NO backup fallback).
- `bun cmd/build-test.ts` → 0 errors, 0 warnings. `bun scripts/verify-batch.ts --fast tests/ad-hoc-profile-checksum.ts` → GATE GREEN. `bun tests/run.ts --suite gate --no-build` → 17 passed, 0 failed. `bun tests/lint-manifest.ts` → PASS. FULL landing gate on `main` → GATE GREEN (6/6).

### Notes
- The container file mtime is the freshness proxy for the profile entry — a later successful write of another entry bumps it and can mask a failed profile write (known approximation; the profile is rewritten on every save).
- Two data roots: the installed app uses the configured `DriveSyncFiles` root, the portable copy uses its own → the bridge between the instances is the Profile Sync.

---

## 2026-12-11 (s92) — The .tmt container carries the profile; Trim Config becomes a gear

### Added
- The profile JSON now lives inside the container as `profile/tumatraPDF-data_1.json` (imported copy-only — the loose file stays a FROZEN backup, the `backup/<slot>/` copies stay loose).

### Fixed
- P1 recursion: `ProfileDataEnsureLoaded` called `SidecarMigrateLegacy` directly while `SidecarWrite` → `EnsureMigrated` re-entered it → the nested migration created the container and the outer one overwrote the merged data → `stats/flashcard-stats.txt` never reached the container. `gMigrated` is now set at the start of the migration.
- P2 merge: the stats were first-existing-wins (the other data root's rows were lost). Now every known loose location is read, the day rows are SUM-merged per date key and the sessions are UNION-ed by (book, ts); the canonical root stays primary.
- P3 profile: the read prefers the container (loose file as fallback), the save writes the container too, a dirty-guard (memcmp) skips the atomic LzSA rewrite when the bytes are unchanged, and a failed container write is logged — it never aborts the save.
- Stale-profile hole: if a container write failed (a synced Drive folder can refuse the atomic replace), the container kept the OLD profile while the loose file was NEWER and the read showed the rolled-back copy. The read now compares the mtimes (loose profile vs container file): the newer one wins and the other is re-imported into the container (the dirty-guard makes it a no-op when the bytes match). The container wins ties.

### Changed
- The `Trim Config` toolbar button is now a gear icon (`TbIcon::Settings`, the tabler `settings.svg`, same stroke family as the other icons), right next to `Trim`; the text label stays as the tooltip and the pair keeps its wrap group. The gear is scaled 0.75 and centred (raw 18.00x18.00 → 13.50x13.50 in the 24x24 box, below the biggest neighbour at 18.00) because the tabler gear fills the whole box and read too big.

### Verified
- `tests/ad-hoc-sidecar-container.ts` phases A–G: fail-before (phase G returned the stale container copy) → pass-after (the newer loose profile wins and the container catches up); the loose files stay byte/mtime identical, the migration is idempotent, no temp files, never touches `G:`.
- `bun cmd/build-test.ts` → 0 errors, 0 warnings. FULL gate `bun scripts/verify-batch.ts` → GATE GREEN (17/17). `bun tests/lint-manifest.ts` → PASS.

### Notes
- The container file mtime is the freshness proxy for the profile entry: a LATER successful write of another entry bumps it and can mask a failed profile write. Acceptable approximation — the profile is rewritten on every save.
- Two data roots: the installed app uses the configured `DriveSyncFiles` root, the portable copy uses its own → the bridge between the instances is the Profile Sync.
- The loose files stay the FROZEN source of truth (copy-only migration) → the container is derived and can be deleted and rebuilt.

---

## 2026-12-11 (s91) — Toolbar wrap: each standalone button wraps on its own

### Fixed

- The main toolbar still split `Contrast` from its own `-`/`+`, and `Invert` … `Edit` were all packed in one block. Root cause in `PackToolbarGroupsByWidth` (`src/Toolbar.cpp`): the current button's width was added to the pending group BEFORE the group-closing decision, so (a) a standalone button never closed the pending group (they all collapsed into one block) and (b) every group absorbed the first button of the next group. The boundary is now decided before the button joins the pending group: a `groupId == 0` separator trails the group, a standalone button closes the group and starts its own, a different non-zero `groupId` closes the group first.
- Group table (declared via `groupId` on `gToolbarButtons`): 1 = Autoscroll + its `-`/`+`; 2 = Contrast + its `-`/`+`; 3 = Trim + Trim Config (the only pair that stays together); `Invert`, `Scan Mode`, `Two Columns`, `Hold`, `Flashcard`, `Arch Tools`, `Edit` stay independent, so each can wrap on its own.

### Verified

- `tests/ad-hoc-toolbar-wrap.ts`: fail-before (old code, width 500: `Flashcard` and `Arch Tools` landed on the SAME row) → pass-after (all widths 1400/900/700/500/380: `Trim` and `Trim Config` always share a row; at width 500 `Flashcard` r3 ≠ `Arch Tools` r4).
- `bun cmd/build-test.ts` → 0 errors, 0 warnings. `bun scripts/verify-batch.ts --fast ad-hoc-toolbar-wrap.ts` → GATE GREEN. `bun tests/run.ts --suite gate --no-build` → 17 passed, 0 failed. `bun tests/lint-manifest.ts` → PASS.

---

## 2026-12-11 (s90) — The prewarmer positions the background tab at the next card

### Fixed
- `FlashcardApplyPendingBgScroll` only scrolled the target tab (`dm->ScrollYBy`) without switching it to the card's page. `dm->CvtToScreen(vPage, anchor)` is only meaningful when `vPage` IS the tab's current page (it adds `pageInfo->pageOnScreen`, the page's position in the viewport) → the background tab stayed on the wrong page. Now `dm->GoToPage(vPage, false)` runs before the rect math (no nav-history point, no tab activation, no focus change).
- The same defect in the current-tab path: `FlashcardNavigateToEntryInner` never switched the tab to the card's page → the card's rect was computed against a stale/zero `pageOnScreen` → in a DEBUG build `getZoomSafe` fired ReportIf (the app died) and in release the scroll delta was wrong. Now the same `GoToPage` plus a `zoomReal > 0` guard before `CvtToScreen`.
- The prewarmer targeted "the first other-tab card in iteration order" → now it targets the immediate next card (`order[fromIdx+1]`), which is the original scope: when the next card lives in another document, pre-load that document's position in the background while the user reads the current card.

### Changed
- `src/SumatraControl.cpp` + `cmd/control.ts`: test-only control hook `TestGetTabState` (id 120) returns a tab's virtual page, yOffset, viewport, pageOnScreen and, for a card index, the card's physical page, virtual page and viewport rect. `TestCreateFlashcard` now creates a valid mid-page annotation rect (the old one was inverted, so a card could never be centered).

### Verified
- Fail-before: without the `GoToPage` line the probe crashes — `SumatraPDF: debug report (ReportIf) fired / Cond: true @ DisplayModel.cpp:1838 (getZoomSafe)` — reproduced in BOTH study-order permutations (the study order is shuffled).
- Pass-after: 3/3 runs; the target tab's virtual page equals the target card's virtual page; the current tab's page and yOffset stay unchanged while the prewarm runs.
- FULL gate `bun scripts/verify-batch.ts` → GATE GREEN, 17/17. `ad-hoc-fc-chapter-label`, `ad-hoc-fc-focus-button`, `ad-hoc-fc-invariant-hermetic` PASS. The prewarm latency probe: rerender p50 = 0 ms.

### Notes
- The probe itself had to be rewritten: the hook response was destructured off by two (so `cardY2` was undefined and the centering assertion passed on NaN), the cards were created on page 1 (so the page assertion could never fail), the R3 check compared across the study start, the current/target tabs were assumed instead of derived from the shuffled study order, and a stale leftover file in `tests/tmp/` broke the card creation. A leftover fixture in `tests/tmp/` must never be trusted — generate your own.

---

## 2026-12-11 (s89) — History sidecars in one .tmt container; toolbar group wrap; CI gate repairs

### Added
- `src/base/LzmaSimpleArchive.{h,cpp}`: `lzma::WriteSimpleArchive()` — the runtime LzSA writer, factored out of `src/tools/MakeLzSA.cpp` (no encoder duplication).
- `src/SidecarContainer.{h,cpp}`: `sidecar::SidecarRead/Write/Exists/MigrateLegacy` + `SidecarContainerPathTemp()`.
- Container file `<configured data root>\tumatraPDF-sidecar.tmt`, in the repo's own LzSA format (magic `0x41537A4C` + file count + header CRC32 + per-entry name/sizes/CRC/mtime + payloads). Entries are relative paths: `stats/reading-stats.txt`, `stats/flashcard-stats.txt`, `stats/study-sessions.txt`, `study/<md5>.json`. The profile JSON `tumatraPDF-data_1.json` is NOT in the container yet.
- `tests/ad-hoc-sidecar-container.ts` (6 phases) and `tests/ad-hoc-toolbar-wrap.ts` (toolbar geometry probe).

### Changed
- Sidecar storage wired at `ProfileData.cpp`, `ReadingStats.cpp`, `FlashcardStats.cpp`, `Flashcard.cpp`, `Commands_Flashcard.cpp`: the container wins once it exists; the loose files stay a FROZEN backup (migration is copy-only — byte/mtime/sha identical); writes are atomic (temp file + `MoveFileExW` REPLACE_EXISTING|WRITE_THROUGH); a corrupt container (CRC fail) falls back to the loose files; a failed container write must never abort the user action.
- `src/Toolbar.cpp`: toolbar groups declared with `groupId` on `gToolbarButtons` (the Autoscroll speed trio = group 1, Contrast together with its own -/+ = group 2, the separators between groups = 0); the wrap breaks only BETWEEN groups.

### Fixed
- The install and the portable copy kept separate histories (the user lost history when switching): the history sidecars now live in the configured data root.
- The toolbar split Contrast from its own -/+ buttons when the window narrowed (the probe failed at widths 700/500/380).
- CI: `cmd/run-unit-tests.ts` looked for the exe under `sumatrapdf-src\out\`, but `vs2022/test_util.vcxproj` writes it to the REPO-ROOT `out\` → in a clean tree the script died with ENOENT and the C++ unit tests NEVER ran in CI (the old workflow masked it with `continue-on-error`); locally a stale exe made the run look green. Fixed with an explicit `/p:OutDir=` override.
- CI: `tests.yml` had no WebView2 nuget restore → the app build died with `error C1083: Cannot open include file: 'WebView2EnvironmentOptions.h'`. Added the `Restore WebView2 nuget (-Force)` step (mirrors `verify.yml`).
- CI: 6 probes in the smoke/gate suites resolved their fixture from a hardcoded absolute path of the dev machine (`D:\1 Principal\...`) → ENOENT in CI while passing locally. Now repo-relative.

### Verified
- FULL gate `bun scripts/verify-batch.ts` → GATE GREEN, 17/17 gate tests.
- `bun cmd/run-unit-tests.ts -dbg` → exit 0, `Passed all 102786 tests`.
- CI on the landed commit: `Tests` success + `Release dry-run` success.

---

## 2026-12-10 (s88) — Test architecture T1: manifest, runner, isolated harness

### Added

- `sumatrapdf-src/tests/manifest.ts`: single source of truth — 222 entries classified (legacy=59, component=126, ui=19, perf=3, tool=15), suites smoke=7/regression=80/release=119/gate=15/nightly=25; metadata only (never imports test files), auto-discovers `.ts` + `OVERRIDES` for edge cases.
- `tests/lint-manifest.ts`: validates disk↔entries, duplicates, suite refs, testit/main blocks, legacy-in-suite; WARNs unregistered `issue-*` (T2 will make it FAIL).
- `tests/run.ts`: suite runner with dynamic imports; writes `out/test-results/<suite>.json`; emits `RESULT|PASS/FAIL|name|ms`; throws on any FAIL when used as a library; honors declared `skip`; forwards `--no-build`.
- `tests/harness/app.ts` (`launchApp`): unique control pipe, `-for-testing`, isolated `-appdata` dir unless the caller env-isolates, 30s graceful close then kill; never builds (build owns `runStandalone`/`run.ts`).
- `tests/harness/expect.ts`: `expect`, `expectEq`, `expectEventually`.
- `TESTING.md`: layers L0–L4 with budgets, manifest how-to, isolation rules, result contract, suite/CI table, do/don't.

### Changed

- `tests/all.ts` / `tests/before-release.ts`: delegate to `runSuite("regression"|"release")` — 78 static imports and the double build removed.
- `tests/util.ts`: `runTest` emits `RESULT|PASS|name|ms` / `RESULT|FAIL|name|ms|msg` (same throw semantics).
- `cmd/control.ts`: `withControlledSumatra` reimplemented atop `launchApp` (same signature + `isolate` opt-out; fn error wins over close error; 30s exit cap).
- `scripts/verify-batch.ts`: gate suite read from `SUITES.gate` only (hardcoded fallback removed), repo-root guard, truthful baseline header.
- `.github/workflows/tests.yml`: unit step no longer `continue-on-error`; new manifest-lint + component-smoke jobs.
- `AGENTS.md`: §6c gate list replaced by a `SUITES.gate` pointer + `TESTING.md`.

### Fixed

- Harness `-log <path>`: `-log` is not a command-line flag — `Flags.cpp:381` collects unknown args as FILES TO OPEN, so the modal error blocked document loading (5 gate tests failed "document did not load in time"). Debug builds already log to `<exeDir>/sumlog.txt` (`SumatraStartup.cpp:2318-2327`).

### Verified

- `bun tests/lint-manifest.ts` → PASS, 222 entries (smoke=7, regression=80, release=119, gate=15, nightly=25).
- FULL gate `bun scripts/verify-batch.ts` (repo root) → GATE GREEN: encoding, generated, clean build, 15/15 gate tests, fixture-guard, flow-map.
- Fail-before/after: `RESULT|FAIL|ad-hoc-eta-vs-chapter-overlay|15763|document did not load in time` → PASS in 9.1s after the `-log` removal.

### Notes

- T2 (orphan triage ~89 files, scratch → `tests/tmp/`, feature-candidate registration) deferred — separate agent owns it.
- Pre-existing debt, not T1: verify-batch step 5 joins the pollution subset with `" & "` (concurrent runs; prewarm-latency flakes there) and a stray `)` in the last path; pollution verdict unaffected.

---

## 2026-12-10 (s87) — v1.0.24 release documentation

### Added

- BuildConfig.h: CURR_VERSION 1.0.24, CURR_VERSION_COMMA 1, 0, 24 (version bump for v1.0.24 release)
- CHANGELOG.md: new v1.0.24 (2026-12-10) section above v1.0.23 — 13 user-facing bullets, bold lead-in + effect on user, no internal file names, no commit hashes; covers study freeze fix (~3.6 s → ~0 ms rerender, ~3.8 s → ~0.1 s rating), prewarmer real-tile warm (hit rate ~6% → ~90%), Focus button, floating chapter label + previous-chapter line (FlashcardChapterMaxChars=30, character-based shortening), study filter rework (doc selector + Session study, no Apply button), per-window study sessions, Two Columns annotation page fix, auto-scroll with flashcard toolbar, toolbar second row unclipped, update window buttons, unsaved-changes prompt + save/discard commands documented
- Version-history.md: new v1.0.24 section — prose features/behavior changes (no bug fixes), New commands: CmdFlashcardFocus, New settings: FlashcardChapterMaxChars, New command-line arguments: (none)
- README.md: added Focus button bullet (re-centre active card vertically), chapter label + previous-chapter line + FlashcardChapterMaxChars setting, faster/freeze-free study note on Study bullet
- README.es.md: Spanish translation of the README.md additions (tool names untranslated, neutral Spanish), then readme-sync token updated (version=1.0.24, synced=2026-12-10)

### Verified

- bun scripts/readme-sync.ts → exit 0 (README.es.md in sync with README.md)
- bun scripts/readme-sync.ts --update --version 1.0.24 → token rewritten OK
- bun scripts/flow-sync.ts → FLOW maps OK (35 checked, 22 with known debt); --stamp updated 35 maps; --baseline written (22 maps, 79 refs, no debt growth)
- git diff --stat → 6 intentional doc files + BuildConfig.h + 35 FLOW stamp date updates; nothing else touched

### NOT VERIFIED

- None

---

## 2026-12-07 (s86) — Verification standard + gate script + CI release dry-run

### Added

- AGENTS.md §6c "Verification standard — every implementation batch": gate command `bun scripts/verify-batch.ts` (repo root), required 11-point checklist derived from the 10 real regressions of the 2026-12-05/06 session, 12-file regression suite (names verified on disk), enforcement via handoff contract + CI dry-run.
- scripts/verify-batch.ts (new): runnable gate — changed-files report; encoding check (BOM/UTF-16/U+FFFD); generated-file check (.vcxproj ClCompile count vs main + no `...\\` segment); clean build (out/ wiped + bun cmd/build-test.ts); bounded tests with silent-SKIP detection; fixture guard; flow-map check (report only, no auto-stamp); final step table, non-zero exit on any fail. Dependency-free (bun + node stdlib), Windows-safe, every step bounded timeout.
- .github/workflows/verify.yml (new): release dry-run on push/PR to main — restores WebView2 nuget with -Force, builds Release x64, asserts out/rel64/InstallerData.dat and out/rel64/TumatraPDF.exe exist, fails otherwise. Catches lessons 2a/2b (release pack path + partially committed nuget).
- Global playbooks/handoff.md: briefs must require the gate output in the artifact. Global AGENTS.md rule 13 added pointing at it.

### Rationale (10 lessons the standard prevents)

1 feature hijacked another feature's window (chapter label reused autoscroll ETA HWND) → feature-isolation table
2 CI-only release blockers reached the tag twice (out-dir pack path; partially committed nuget) → release dry-run before tag, -Force nuget restore
3 vacuous green test (prewarm skipped assertion when budget 0) → fail-before + no silent skip
4 premake regen stripped fork sources (246 vs 261) + invalid path + duplicate source → generated-file check + source-count comparison
5 "build ok" was a stale-object link → clean out/ before gate build
6 UTF-16 corruption from PowerShell `>` (twice, incl. tracked test) → encoding check on every changed file
7 "pre-existing" asserted without proof → base-run proof required
8 generated files hand-edited / generated code drift → gen-code.ts / premake regen only
9 agents claimed DONE with no artifact → artifact must exist and be re-read against files
10 unbounded shell commands hung agents → every shell call bounded (already in handoff playbook)

### Verified

- bun scripts/verify-batch.ts --help → works
- bun scripts/verify-batch.ts --skip-build --no-clean on current tree (parallel agent has in-flight edits under src/ — gate reports changed files, does not build or run tests) → output in scripts/tmp/verify-run.out
- .github/workflows/verify.yml → valid YAML (indentation checked against sibling workflows; follows release.yml / static-analysis.yml patterns)

### NOT VERIFIED

- Full green gate run with build + 12 tests (parallel agent owns src/**; build/test would touch its in-flight tree — left for the architect or the next session once src/ is stable)

## 2026-12-05 (s85) — Final verification of 8 flashcard/session/save batches

### Fixed

- TC2 annotation page routing crash: pointer-driven annotation commands pass dm->VirtualToPhysical instead of virtual pageNo (src/SumatraPDF.cpp:12335, :12378); edit-mode image paste fixed (src/Commands_Edit.cpp:274-281); EngineMupdfCreateAnnotation guards null page (src/Annotation.cpp:1621-1623). Test tests/issue-tc2-annot-page.ts.
- Autoscroll gated only by archTools.on || flashcard.studyMode (flashcard toolbar open alone keeps it enabled) (src/Toolbar.cpp:372-384); flashcard rebar band height tracks wrapped rows (src/FlashcardToolbar.cpp:280-305). NOTE: autoscroll rule (enabled with flashcard toolbar, disabled in study mode) already existed on main since s81; this entry documents the parity audit confirmation.

### Added

- Session stats per window: rows keyed by (groupName, windowId); Home merges by group name (sum counters, max lastUsedTs). Control hooks 95-99 (TestSessionStatsDump, TestCreditReadingTime, TestCreditStudyTime, TestCreditFlashcardCard, TestSessionRenameAndDump). Test tests/ad-hoc-session-window-stats.ts.
- Flashcard prewarmer cross-tab background scroll (src/Commands_Flashcard.cpp:363-399 FlashcardPrewarmWorker loads fz page of upcoming card in another tab + GetFzPageInfo for page/extraPages, enqueue :896-982; FlashcardApplyPendingBgScroll :618 applies the UI-thread viewport mutation gated by epoch/R6 + don't-yank R3, called from FlashcardStudyTick :2300; epoch/budget/cap :456-515). Under -for-testing, FlashcardPrewarmBudget() always returns >= 1 (skips memory-pressure / ewma>400 / tier-cap degrades) so the prewarm test is deterministic (see TASK 2). Test tests/ad-hoc-fc-prewarm-cross-tab.ts.
- Flashcard filter dialog: session-doc selector, "Session study" switch, Apply button removed (src/FlashcardToolbar.cpp). Hooks 100-104. Test tests/ad-hoc-fc-filter-session-docs.ts.
- Floating flashcard chapter label overlay (src/FlashcardChapterPath.cpp/.h new; src/Toolbar.cpp ETA overlay reuse; src/Canvas.cpp:5472); setting FlashcardChapterMaxChars=30 (cmd/gen-settings.ts + regenerated src/Settings.h). Hooks 105/106. Test tests/ad-hoc-fc-chapter-label.ts.

### Changed

- Removed duplicate CmdSave (batch S added CmdSave=209, but CmdSaveAnnotations=273 already saves existing PDF in place). Removed HandleCmdSave/SaveCurrentFile from SumatraPDF.cpp + Commands_File.h/.cpp; regenerated src/Commands.h/cpp. Save tests use cmdId("CmdSaveAnnotations").
- Save prompt: tests settle state (CmdDiscardChanges/CmdSaveAnnotations) before quit so modal never races; bounded timeouts + kill-on-hang. Test tests/ad-hoc-save-existing-pdf.ts.

### Verified

- Build green (0 errors, 0 warnings) on TumatraPDF.exe.
- issue-tc2-annot-page PASS; ad-hoc-session-window-stats PASS (Test 4 rename migration keeps counters over windowId=1,2); ad-hoc-fc-toolbar PASS (B1 autoscroll gating, B2 rebar band height); ad-hoc-fc-prewarm-cross-tab PASS (bg-scroll applied=1, deterministic under -for-testing); ad-hoc-fc-filter-session-docs PASS (incl. G3 mutation fail-before: hasApplyButton=1 -> FAILS "expected hasApplyButton=0", restored -> PASS); ad-hoc-fc-chapter-label PASS; ad-hoc-save-existing-pdf PASS (all phases incl. test-mode auto-answer no-hang + G5 mutation fail-before: save disabled -> FAILS "file did not grow", restored -> PASS).
- ad-hoc-tab-session PASS; ad-hoc-tab-menu PASS.
- Unit tests PASS (bun cmd/run-unit-tests.ts -dbg).
- FLOW maps OK: flow-sync --strip-lines (0 refs), --stamp (stamped 6 maps), --baseline (22 maps / 79 refs, no debt growth).
- G3/G5 mutation fail-before captured as mutation checks (fail -> restore -> pass).

### Pre-existing (NOT regressions — proven against base worktree t1-base-68755c6)

- ad-hoc-tab-session-e2e: FAILS identically at base ("active is T1, expected GroupA") — tab-group activation bug present before this session; unrelated to save/control changes.
- ad-hoc-fc-invariant-hermetic: hangs identically at base after "Rating card 2 (Good)..." — flashcard study-state write path; unrelated to save/control changes.

### NOT VERIFIED

- Theme/dark-light UI verification NOT done (user instruction: no screenshots, no theme verification).
- Real-book user validation of TC2 fix, session stats, filter dialog, prewarmer (per TODO: user live tests pending).
- Work sits on feature/flashcard-study-perf (not merged into main).

## 2026-11-25 (s84) — Update dialog: paint + layout + probe FAIL->PASS (true root causes)

### Fixed

- Update dialog ("New version available") showed the question but NO BUTTONS (user could not answer).
  - TRUE ROOT CAUSE 1 (paint): raw `TUMATRA_UPDATE_DIALOG` never handled `WM_DRAWITEM`. Owner-drawn buttons (BS_OWNERDRAW) require parent to paint them via `WM_DRAWITEM` -> `Button::PaintOwnerDrawn`. Missing case in `UpdateDialogWndProc` (UpdateCheck.cpp:690) -> buttons never painted -> user sees question with no buttons.
  - TRUE ROOT CAUSE 2 (layout): buttons laid out against computed `totalClientH` but `AdjustWindowRectEx` + DWM frame made real client area shorter -> buttons clipped at bottom. Fix: after `SetWindowPos`, re-read REAL client rect (`GetClientRect`), if shorter than needed, grow window (`SetWindowPos` again), then place buttons BOTTOM-ALIGNED in real client rect (`btnY = clientH - pad - btnH`).
  - TRUE ROOT CAUSE 3 (click IDs): `CreateButton` calls lacked `ctrlId` (100/101) -> `WM_COMMAND` ignored clicks (fell through to IDCANCEL=100 "Don't install").
  - Double-launch regression avoided: dialog stays PURE (returns 100/101 only); caller (`NotifyUserOfUpdate`) launches ONCE; on launch fail shows theme-safe `MessageBoxWarning` with error and returns without exiting.
  - Install failure feedback: caller shows `MessageBoxWarning` ("The update could not start. The downloaded file may be blocked by your antivirus - unblock it and try again.") instead of silent fail.

### Added

- `WM_DRAWITEM` case in `UpdateDialogWndProc` (UpdateCheck.cpp:690) dispatching to `btnDontInstall->PaintOwnerDrawn` / `btnInstall->PaintOwnerDrawn` by `CtlID` (100/101).
- Layout fix: after `SetWindowPos`, re-read client rect, grow if needed, place buttons bottom-aligned (`btnY = clientH - pad - btnH`).
- `CreateButton` signature + calls: `ctrlId` param (100 = Don't install, 101 = Install).
- Layout reorder: create buttons first -> compute `totalClientW` -> measure text with real static width (`totalClientW - 2*pad`).
- `WM_SETFONT` to buttons with `GetAppFont()`.
- Caller-side launch failure UI: `MessageBoxWarning` with error msg (theme-safe, no hardcoded RGB).
- Probe `ad-hoc-update-dialog.ts`: layout verification (buttons fully inside client rect in CLIENT coords), BM_CLICK on Install, asserts exit 101. Pixel paint check removed (PrintWindow doesn't capture owner-drawn reliably); layout check catches clip bug.
- Probe runs BOTH variants: installerExists=0 ("Download update") + installerExists=1 ("Install and relaunch").
- Probe timeouts: bounded `Promise.race` on control pipe (15s) and quit (5s) -> no 21-min hangs.

### Changed

- `CreateButton` signature in `wingui/WinGui.h:276` + `wingui/Button.cpp:198` -> `ctrlId` param (default 0).
- `UpdateCheck.cpp`: WM_CREATE reorder, text measurement with real static width, bottom-aligned button layout, WM_DRAWITEM dispatch, WM_SETFONT to buttons.
- `NotifyUserOfUpdate`: on `StartInstallerAutoUpgrade` fail -> `MessageBoxWarning` + return (no exit).

### Verified

- Probe `ad-hoc-update-dialog.ts`: 3/3 runs PASS (was FAIL on original code - buttons unpainted + clipped). Per run ~4.2s (was 21-min hang).
- Layout assertions: buttons fully inside client rect in CLIENT coords (`clientRect.bottom <= clientH`, `clientRect.top >= 0`).
- PNG captures: `tests/tmp/update-dialog-probe-0.png` (Download update) + `update-dialog-probe-1.png` (Install and relaunch) show both buttons COMPLETE, not clipped.
- Build: clean (0 errors) debug x64; `out/dbg64/TumatraPDF.exe`.
- `bun scripts/flow-sync.ts` passes (35 checked, 21 with known debt).
- Graphviz renders `FLOW/DEBUG/update-dialog.dot` (exit 0).
- WM_DRAWITEM sweep: checked all raw WndProcs hosting repo Buttons -> only UpdateCheck.cpp was missing the case (others: FlashcardToolbar, FlashcardSidebar, SumatraDialogs, SumatraPDF, Wnd framework).

### Notes

- Only allowed files touched: UpdateCheck.cpp/h, WinGui.h, Button.cpp, ad-hoc-update-dialog.ts, before-release.ts, LOG.md, FLOW/DEBUG/update-dialog.dot.
- No CHANGELOG/README/update.txt/FLASHCARD_ALGORITHM.md changes.
- Commit 1: fix + probe + map. Commit 2: LOG.md.

## 2026-11-25 (s83) — SM-2 spec doc added; scheduler gap map; FLOW maps re-verified + re-stamped; flashcard maps now state SM-2 is lite variant

### Added

- Root doc `FLASHCARD_ALGORITHM.md` = official SuperMemo/SM-2 spec (sources: canonical official article, official blogs, twenty rules) + our scheduler map (file:line) + completion plan P0-P6 (PROPOSAL, nothing implemented) + 8 owner decisions; registered in AGENTS.md hierarchy + caveman list.
- Code audit of our scheduler (12 state writers, all preserving sorted-by-key invariant; settings surface = 3 fields and NOT ONE scheduler knob; missing deterministic clock seam -> reproducible scheduler test impossible until P0).

### Key spec findings vs ours (EF formula: `EF' = EF + 0.1 - (5-q)*(0.08+(5-q)*0.02)`, I(1)=1 / I(2)=6 / I(n)=I(n-1)*EF rounded up, failure reset MUST NOT change EF, same-day re-repeat until q>=4, rating mapping: Again->q=1/0, Hard->q=3, Good->q=4, Easy->q=5).

### Changed

- `TODO.md` re-synced after v1.0.22 (open-work list only; SM-2 item now points at doc + real phases; flashcard bookmark-mirror covered by `ad-hoc-flashcard-filter-bookmarks.ts` probe).
- FLOW maps re-verified + re-stamped (14 stale stamps) + flashcard maps now state SM-2 is lite variant with reference to `FLASHCARD_ALGORITHM.md`.

### Verified

- `bun scripts/flow-sync.ts` passes (35 checked, 21 with known debt) + Graphviz exit 0 on all 15 touched maps; baseline 21 maps / 75 refs.
- Doc corrections verified (7): citation traceability, rating mapping, repetition off-by-one, deterministic migration rule, EF formula delta table, failure reset EF change, round-up interval.

### Notes

- SM-2 work NOT started (stays in TODO.md); first blocker is clock seam (P0); 8 owner decisions listed in doc section 9; user does visual validation.

## 2026-11-25 (s82) — Flashcard study freeze fixed; Home responsive + heatmap readable; Filter bookmarks first open; Auto-update install button fixed; Windows/AV compatibility; Ctrl+Alt separate rects

### Fixed

- Flashcard study freeze: render cache queue used `PopAt(0)` (memmove on every tile) -> O(N^2) repaint cost on every rating. Paint now reads with index + sorts unprocessed part only (same order). Rating 13-46 ms instead of UI thread freeze.
- Page navigation stutter with many cards: flashcard masks now paint only visible pages; speculative pre-render capped at 2 concurrent requests (no longer delays visible page). Avg nav ~32 ms (was ~65 ms).
- Home "last read" card: now shows ACTIVE TAB book (was book with most accumulated time when two books read in same second).
- Flashcards > Filter: bookmark (chapter) list populated on FIRST open (no Bookmarks panel prerequisite); each bookmark listed once (old code walked tree twice -> per-sibling dupes, exploded on deep outlines; also broke study+filter together).
- Auto-update "Install" button disappearance: silent install failure (unsaved changes, installer not downloaded, launch fail) now falls back to confirmation dialog instead of no-op; silent install relaunches app; self-update no longer needs helper .bat (unsigned portable replaces itself directly).
- Windows/AV compatibility: app no longer deletes own Mark-of-the-Web at startup; no longer spawns cmd.exe for self-update (triggered Bitdefender ATC.Malicious, SuspiciousBehavior.54B279F15D24AA5B). README (EN+ES) + SECURITY.md document false-positive, SHA-256 check, signing options.
- Ctrl+Alt accumulation: drawing several rectangles now paints as separate rects (were merged into one union).

### Added

- Home responsive layout: wide window -> study history beside heatmap; below half-screen -> stacks (study history -> heatmap -> recent books); study history never collapses/disappears.
- Home heatmap readable: months alternate peru/silver in FILL (was border only); week spanning two months no longer mis-colors 36 days (border follows real month per day); cells square with more spacing; TODAY always white; narrow window shows most RECENT weeks (not 53 cols squeezed to 5px).
- Home hover highlight fades 0.5 s after mouse leaves (was permanent); no flicker while moving inside field.
- Flashcard study perf branch: per-book study file written on worker thread; bookkeeping deferred out of rating path; study-state index binary-searched; paint touches only visible pages; Lista panel updates incrementally.

### Changed

- Autoscroll: button stays usable while flashcard toolbar open (was greyed); study mode stops autoscroll + disables button until study exit.
- Build/CI: clean Release build script (`cmd/build-release.ts`); guard against tests polluting tracked repo files; GitHub Actions checkout bump to v7; flashcard/perf FLOW map updates; subagent handoff contract (R1..R7).

### Verified

- Clean Release build x64 (the release binary): 0 errors; `out/rel64/TumatraPDF.exe` -> 11,276,288 bytes, sha256 `43B9FC13C42F3AAD50E9EDCB9C38D86E0D0AEBC2BE7D049D5A0B3DAFA6C9E4A8`, ProductVersion 1.0.22.
- The 1.0.22 binary starts, runs 12 s, Bitdefender quarantine delta 0, Windows Error Reporting crash events delta 0, no Zone.Identifier stream.
- The sha256 above is the LOCAL build; the published hashes are in the release notes (CI builds its own binary).
- Probe `ad-hoc-flashcard-study-freeze`: 3/3 runs pass (agent ran 5/5), 10 cards rated, 13-46 ms/rating, ping 5-22 ms.
- Probe `ad-hoc-flashcard-nav-stutter`: avg 32.5 ms and 31.6 ms over 400 navigations.
- Probe `ad-hoc-home-geometry`: 8 widths pass; `ad-hoc-home-verify`: pass; `ad-hoc-flashcard-filter-bookmarks`: 5 bookmarks, 0 dupes, 3 open/close cycles stable, study+filter alive.
- `bun scripts/flow-sync.ts` passes; graphviz renders flashcard maps.
- User validated visual result on portable build.

### Notes

- Code signing documented in SECURITY.md and DEFERRED (SignPath Community = free path but needs application).
- Release build MUST use `bun cmd/build-release.ts` (stale incremental build can crash at startup).
- Debug build can carry stale MSVC PCH after header change (delete `out/<cfg>/obj/**/*.pch`).

## 2026-11-24 (s81) — Autoscroll stays usable with the flashcard toolbar; study mode stops it; CI action bump

### Fixed

- Toolbar.cpp IsCmdEnabled: split the shared `case CmdViewportCropToggle / CmdAutoScrollToggle` so the two commands have independent conditions. CmdViewportCropToggle keeps clashing with arch tools AND flashcards (unchanged). CmdAutoScrollToggle now clashes only with arch tools; flashcard toolbar open no longer disables the autoscroll button/command; STUDY mode (`win->flashcard.studyMode`) disables it.
- Commands_Flashcard.cpp CmdFlashcardStudy: entering study mode stops a running autoscroll (`if (win->autoScroll.active) AutoScrollToggle(win)` — guarded so a stopped autoscroll is not started); leaving study mode makes the command/button available again.
- Commands_Flashcard.cpp CmdFlashcardStudy: calls `ToolbarUpdateStateForWindow(win, true)` so the main toolbar autoscroll button enable state refreshes immediately on study toggle.
- Audit: CmdFlashcardToggle does NOT stop/pause autoscroll (no AutoScrollSetHoldActive / AutoScrollPauseForFocus / direct stop) — autoscroll already usable with the flashcard toolbar open; nothing removed. HOLD interaction (`AutoScrollSetHoldActive`) untouched.
- Exposed `IsCmdEnabled` (Toolbar.h/Toolbar.cpp) and added `TestCommandEnabled <cmdId>` control-pipe command (cmd/control.ts + src/SumatraControl.cpp, enum 84 both sides, no orphan value) to report a command's enabled state.

### Changed

- .github/workflows/{readme-sync,codeql,static-analysis,fuzz,release,tests}.yml: `actions/checkout@v4` -> `actions/checkout@v7` (node24 runtime, clears the deprecation annotation). oven-sh/setup-bun@v2 untouched. flow-sync.yml not present on main (6 files bumped).

### Verified

- `bun cmd/build.ts` green.
- Control-pipe: flashcard toolbar ON -> autoscroll command ENABLED; study mode ON -> DISABLED + autoscroll NOT running; study mode OFF -> ENABLED again (before/after outputs in the session).
- All workflow YAML parse cleanly.

### Notes

- CI annotation disappearance verified by the architect after the push (workflows run on GitHub, not locally).
- HOLD behaviour untouched.

## 2026-11-23 (s80) — Flashcard study perf: save worker, flush ordering, hermetic invariant test

### Added

- Async per-book study JSON write: worker thread `FlashcardSaveWorker` (`THREAD_PRIORITY_BELOW_NORMAL`) following prewarm pattern. UI thread resolves path, snapshots states vec, enqueues under `gFcSaveLock`; coalescing per path keeps newest snapshot. PROFILE write stays on UI thread: `gProfile` (ProfileData.cpp) has no locking (no CRITICAL_SECTION/mutex in that file) — mutated and written directly.
- `TestFlashcardFlush` control command (id 88) to force bookkeeping flush.
- `FlashcardStudyVerifySorted` runtime gate (debug builds only) at 4 boundaries of sorted-state invariant (load, parse, prune, insert).
- Hermetic E2E `tests/ad-hoc-fc-invariant-hermetic.ts`: copies fixture into `tests/tmp/`, kills app instead of graceful quit, asserts study JSON on disk (one entry per rated key, rating/interval match, keys ascending, no dupes) plus fixture unchanged.

### Fixed

- Close tab losing pending SM-2 state: `CloseTab` flushed AFTER save prompt; declining save dropped it (study state lives in per-book JSON, not PDF). Save-only flush (no prune) runs BEFORE `MaybeSaveAnnotations`; full flush (prune+save+sidebar) only after tab may close; same split in `CloseAllDocumentTabsForUnsync` and `CloseWindow`. Prune must not run when save declined (deleted-but-restored card would lose state).
- Sorted-by-key invariant broken on load path: `FlashcardStudyLoad` sorted at end but EARLY RETURN for profile-only adopt (history exists only in profile store — cross-machine sync case) -> unsorted doc -> binary search missed states -> SM-2 progress looked "new" and duplicate key could be written into JSON. Every producer now sorts.
- Async write wrote EMPTY `docName`/`docPath` (commit comment claimed unneeded — false): Config window lists books by name, moved/renamed sync markers read path, `FlashcardStudyAdoptByName` matches by base name so moved book's history could never be adopted. Snapshot now carries both (resolved on UI thread) and ONE shared writer `FlashcardStudyWriteJsonToFile` serves sync and async path so format cannot drift.
- Worker exit path broken: join enqueued empty sentinel job (worker wrote it as `fopen(".tmp")`, stray file) and never set stop flag -> worker never exited, join ALWAYS timed out after 3 s. Join now sets stop flag under lock, signals, worker drains queue before breaking.
- "will retry on next flush" log was false: UI cleared `kFcDirtySave` right after enqueueing, failed write dropped silently. Worker now retries up to 3 times with 100 ms backoff and logs final give-up.
- String ownership: job path released with `::free`; `str::Dup(Str)` released with `str::Free`.

### Changed

- Render queue priority: `PageRenderRequest::speculative` (default false = visible). `GetNextRequest` serves visible request before speculative one (queue LIFO, prewarm tile could be served before tile of card on screen); full queue evicts speculative entry first.
- Lista panel updates ONE row on rating (`FlashcardSidebarUpdateIncremental`) instead of rebuilding list; falls back to full rebuild (logged) when row cannot be identified.
- Per-page text cache for list labels lives one populate only; incremental update does not extract text.

### Verified

- Keypress->paint probe measures exactly one paint per rating (arm/consume): old gate used counter reset inside unrelated paint-cost log branch, fired every 240th paint, never saw first paint after rating. Probe also uses `PhysicalToVirtualForRect` (Navigate helper) — `PhysicalToVirtualPage` picks wrong page for card in RIGHT column under Two Columns v2.
- Sync prefetch has own count (floor 1, max tier cap) so no longer collapses to 0 with prewarm budget — budget 0 when nav EWMA > 400 ms or tier cap 0, used to gate BOTH sync prefetch and async prewarm (mechanism disabled itself exactly when needed). EWMA now measures critical path.
- Dead drain loop in `FlashcardPrewarmInvalidate` removed (condition false as soon as deadline passed); epoch filter already discards stale jobs.
- Complexity claims checked vs code: state lookup O(log S) (sorted vec + binary search), prune O(C log C + S) (merge pass over sorted card keys, repo `VecSort`), sidebar and toolbar count O(C log S) per card.

### Notes

- Branch not merged into main: user validates card-to-card jump with `[fc][perf] rate: ...` / `[fc][perf] paint: keypress->paint=...` logs first.
- Sync `FlashcardStudySave` still used by delete and adopt/rename paths (they write synchronously).

### Added (paint perf phase)

- Per-tab page index `FlashcardTabState::cardIndicesByPage` (physical page -> card indices, primary + extraPages) built by `FlashcardBuildPageIndex()` (Flashcard.cpp:305).
- `PaintFlashcardMasks` (Canvas.cpp:4163) computes visible PHYSICAL pages from `dm->pagesInfo` (visibleRatio > 0), includes active card and Lista-selected card pages even when off-screen, iterates only indexed cards, falls back to full iteration when index missing.
- Pure helper `FlashcardVisibleCardIndices()` (Flashcard.cpp:350) shares logic for testing and paint path.
- Index rebuild hooked at 6 card-assignment sites: Commands_Flashcard.cpp:185/216/1662, FlashcardToolbar.cpp:1690/1992, SumatraControl.cpp:1919.
- Control command `TestFlashcardVisibleCardIndices` (id 89) runs hermetic index tests via control pipe.

### Fixed

- Cross-page cloze on-screen extraPage painted when primary page off-screen (index maps extraPages).
- Active study card and Lista-selected card painted even when page outside viewport.
- Two Columns v2 right-column cards: visible test uses `dm->pagesInfo` virtual pages (each has physicalPageNo + cropColumn) -> physical page marked visible if ANY of its virtual pages has visibleRatio > 0.

### Verified

- Build green (0 errors, 0 warnings).
- Control test: `bun cmd/control.ts out\dbg64\TumatraPDF.exe test-flashcard-visible-card-indices` -> "OK all FlashcardBuildPageIndex tests passed".
- Unit tests pass (`bun cmd/run-unit-tests.ts -dbg`).
- FAIL->PASS regression check: temporarily disabled `FlashcardBuildPageIndex` -> test FAILs ("FAIL test1: expected index size 51, got 0"), restored -> PASS.

### Complexity before -> after

- Before: `PaintFlashcardMasks` iterated ALL cards O(C x Q) where C = total cards, Q = avg quads/card (every rect converted + viewport cull).
- After: candidate set = cards whose physical page has a visible virtual page. Index lookup O(1) per visible page, paint O(cards_on_visible_pages x Q). Worst case (all pages visible) = O(C x Q), typical autoscroll = O(cards_on_visible_pages x Q). Index build O(C) amortized over loads.
- Real complexity: O(cards whose physical page has a visible virtual page). NOT O(1).

### NOT VERIFIED

- Before/after paint-cost numbers from `[fc] paint: %d cards, %d rects drawn, %.3f ms/paint avg` instrumentation (Canvas.cpp:4246) — user manual run required.
- TC2 right-column case verified by code inspection (visibleRatio per virtual page); not validated on real Two Columns v2 document.
- Active-card-outside-viewport case verified by code (explicit inclusion); not validated on real scroll-away-then-rate flow.
- Paint path optimization verified by index helper test; no test directly asserts `PaintFlashcardMasks` draws identical rects before/after.

## 2026-11-23 (s79) — Ctrl+Alt rectangle accumulation + test fixture guard

### Fixed

- Ctrl+Alt+drag painted ONE union rectangle instead of the accumulated rectangles: `PaintSelection` (Selection.cpp) took the union branch (`GetRectangularSelectionScreenRect` -> `bounds.Union(r)`) whenever `IsRectangularSelection(win)` was true, and that predicate is true for a rectangle selection (no text glyphs -> `textSelection->result.len == 0`). The code comment already described the intended behaviour ("for accumulation, keep the per-page rects") — the code did the opposite.
- `IsRectangularSelection()` now returns false while a Ctrl+Alt accumulation is active -> the per-rect paint path is used and the phantom move/resize handles and the resize cursor disappear (they used the same union). An explicit `isAccum` flag keeps the accumulated rectangles painted with sharp borders (after the drag the live selection is rebuilt from the accumulation, so `paintingAccum` alone was false). Plain Ctrl+drag unchanged.
- The flashcard itself was already correct (N rects -> N quads via `CmdFlashcardAdd` -> `FlashcardCreateHighlightAnnot` -> `SetQuadPointsAsRect`); only the on-screen overlay and the handles were wrong.
- The guard's CI check steps were broken twice and both are fixed: the guard step invoked `bun scripts/test-fixture-guard.ts` with `working-directory: sumatrapdf-src` while the script lives at the repo root (bun failed, `continue-on-error` swallowed it, no sentinel, the job passed silently) -> now `../scripts/test-fixture-guard.ts`; the check steps were bash (`[ -f`, `grep -q`) on a windows-2022 runner whose default shell is pwsh -> now PowerShell (`Test-Path` / `Select-String` on `$env:RUNNER_TEMP`).

### Added

- `sumatrapdf-src/tests/util.ts`: `copyFixtureToTmp()` (copies a tracked fixture into `tests/tmp/`), `trackedFileFingerprint()`, `assertTrackedFileUnchanged()`.
- `scripts/test-fixture-guard.ts`: runs a command, snapshots the tracked state before/after (status AND the `git diff HEAD` text, so a further edit to an already-modified file is caught), exits 1 with the `FIXTURE-GUARD-POLLUTION` marker plus optional `--sentinel`/`--log`; `--self-test` runs 5 cases (5 passed).
- `.github/workflows/tests.yml`: runs the unit suite through the guard on windows-2022; two `if: always()` steps fail the job on real pollution only.
- `AGENTS.md` §6: three rules — a test never opens a tracked repo file for writing; an annotation-creating test copies the fixture and never depends on a graceful quit (the modal "save changes?" prompt blocks the message loop); the fixture guard must pass.

### Changed

- 5 tests that create annotations now copy the fixture (`ad-hoc-flashcard-{cloze,crosspage,filter,list,multiselect}.ts`); the read-only tests were left alone.

### Verified

- The first CI run of the guard (run 45382257747) FAILED, and the cause was NOT pollution: the log-marker check step had `-and` inside the `Test-Path` argument list, which PowerShell parses as a parameter ("A parameter cannot be found that matches parameter name 'and'"). The guard step itself passed (script path fix works, the suite ran through the guard) and the sentinel check passed (no pollution in the unit suite). The check now wraps each cmdlet call in its own parentheses; verified by running the EXACT step body under pwsh: clean -> exit 0 (silent), polluted -> `::error::` + exit 1, log-without-marker -> exit 0.
- Root cause of the class: a test that modifies a document can write into the repo — the flashcard E2E opened the tracked fixture `sumatrapdf-src/ext/a-zlib/zlib.3.pdf` in place and the save prompt wrote the test card into it (28222 -> 34803 bytes, `/Subtype/Highlight` + `TumatraPDF-Flashcard`). The tracked file was restored (the polluted copy is kept in `git stash@{0}`); no study data had leaked (the study dir was empty).

### Notes

- The Ctrl+Alt fix has NO automated fail-then-pass check (a real Ctrl+Alt drag cannot be synthesised through the control pipe) — pending the user's visual validation.
- 48+ test references pointed at tracked `ext/` paths; only the 5 annotation-creating tests were migrated in this round, the read-only ones are safe by construction.
- Lesson recorded: verifying the pieces of an expression is not verifying the expression — run the exact string the runner executes, in the runner's shell.

## 2026-11-23 (s78) — Auto-update setting + silent install and restart

### Added

- `AutoUpdate` advanced setting (default ON) in `cmd/gen-settings.ts`, `src/Settings.h`, `docs/md/Advanced-options-settings.md`.
- Silent auto-install path in `src/UpdateCheck.cpp`: when `AutoUpdate=ON` and an automatic daily check finds an update, the app downloads it and installs silently with `-silent -fast-install` flags, then restarts — no dialog shown.
- Unsaved-work guard: `AnyOpenDocumentHasUnsavedChanges()` checks all open tabs via `EngineHasUnsavedAnnotations` (EngineCreate.cpp:353) -> `EngineMupdfHasUnsavedAnnotations` (EngineMupdf.cpp:7951); if any doc has unsaved annotations/outline/page-geometry edits, falls back to the confirmation dialog.

### Changed

- `StartInstallerAutoUpgrade()` now takes `silent` param; for installed unsigned builds it runs `"installer.exe -install -silent -fast-install"`; for portable it uses existing `SelfUpdateViaBatch` (already silent + self-restart).
- Automatic check path (`NotifyUserOfUpdate`) now installs silently when `gGlobalPrefs->autoUpdate && updateCheckType==Automatic` and no unsaved changes; otherwise shows themed dialog (existing behavior).
- Pre-release "Download and update" notification still uses `gUpdateAutoInstall` (non-silent).
- Moved "You're not expected to change those manually" comment in `cmd/gen-settings.ts` to after `AutoUpdate` so the setting appears in the Advanced Settings dialog (was hidden by blanket `internalRest` flag).

### Fixed

- Silent installed-app path now includes `-fast-install` so installer auto-starts install, relaunches app, and exits without showing any window (Installer.cpp:1543-1546, 1997, 1721).

### Verified

- `bun cmd/gen-code.ts` regenerates `src/Settings.h` with `bool autoUpdate` (line 1083) and names blob entry `AutoUpdate` (line 2010); FieldInfo has 3 elements (no `internal=true`), so setting appears in Advanced Settings dialog.
- `docs/md/Advanced-options-settings.md` contains `AutoUpdate = true` (line 1149).
- Silent installed-app command line: before `installer.exe -install -silent` -> after `installer.exe -install -silent -fast-install` (UpdateCheck.cpp:304-307).
- No-window verification: with `-silent -fast-install`, installer creates no HWND (Installer.cpp:2367-2370 runs `InstallerThread` directly), install starts automatically (Installer.cpp:1997), no "Install" button (Installer.cpp:1721), on success `StartSumatra()` + `ExitProcess(0)` (Installer.cpp:1543-1546).
- UAC caveat: per-machine install under Program Files triggers UAC prompt (Installer.cpp:2337-2348 `requiresSilentElevation = silent || fastInstall || runInstallNow`); this is a Windows requirement, not a bug.
- Failure-path behaviour: silent install failure returns error code from `RunInstaller()`; installer logs failure to `%TEMP%\sumatra-install-log.txt`; app has already exited (no notification possible) — minimal acceptable behaviour documented.
- Automatic vs user-initiated distinction survives async download: `updateCheckType` threaded through `DownloadUpdateAsyncData` (UpdateCheck.cpp:756, 760, 772, 1129) -> `NotifyUserOfUpdate`; user-initiated checks still show themed dialog (never silent install); `gUpdateAutoInstall` pre-release path unchanged (non-silent, UpdateCheck.cpp:408-418).
- Setting default-true proof: FieldInfo value=`true` (Settings.h:1986), deserialization uses `field.value != 0` (SettingsUtil.cpp:322) -> missing key deserializes to `true`.
- Setting UI surface: Advanced Settings dialog only (Settings > Advanced); not in main Options dialog.
- Build: 0 errors, 83 s, ProductVersion 1.0.21.

### Notes

- Portable self-update (`SelfUpdateViaBatch`) already restarts the app — no change needed there.
- The `-silent` flag is parsed in `Flags.cpp` and propagated in `Installer.cpp` (lines 1293-1294, 2205, 2287, 2339) for UAC elevation and installer UI suppression.
- 50 ms caveat: unsaved-work check iterates all tabs; negligible overhead.
- Migration: new global-prefs key appended at end of struct + names blob; deserialization fills default `true` automatically — no manual migration step needed.

## 2026-11-23 (s77) — Windows 11 compatibility: SmartScreen warning, self-unblock, release checksums

### Added

- `README.md` + `README.es.md`: "Windows may ask before running" subsection (unsigned build + Mark of the Web + SmartScreen; More info -> Run anyway / Properties -> Unblock / `Unblock-File`; installed warns once, portable from the second launch).
- `SECURITY.md`: "Windows warnings and unsigned builds" section (unsigned builds, public source, SHA-256 in the release notes, what to do on a Defender quarantine).
- release.yml: CI step appends the SHA-256 of both assets to the release notes (append, never replace; `gh release edit` with the GITHUB_TOKEN; step cannot fail the release).

### Changed

- Startup: the portable removes the Zone.Identifier of its own executable (best-effort, user-writable locations only, silent) -> SmartScreen stops warning on every launch.
- Update flow: the downloaded installer has its Mark of the Web removed before it is launched (defensive; the download path does not add it today).

### Verified

- Published v1.0.21 assets are `NotSigned` (Get-AuthenticodeSignature) -> the warning is expected for an unsigned build, not a malware verdict.
- The app makes exactly one network request of its own (the update check against raw.githubusercontent.com); no crash upload, no analytics.

### Notes

- Signing the binaries with a code-signing certificate would remove the SmartScreen warning entirely; that needs a certificate decision (and its cost) — not done.
- Runtime/visual validation of the startup self-unblock pending user manual test.

## 2026-11-23 (s76) — Flashcard study perf: phase timing + deferred bookkeeping

### Added

- Per-phase timing of every rating (`[fc][perf] rate: scan=.. stats=.. toolbar=.. sidebarFlag=.. nav=.. rerender=.. total=..` plus cards/states counts) — critical-path only. Deferred work logged on its own line: `[fc][perf] deferred: prune=..ms save=..ms sidebar=..ms tabs=.. total=..ms` — shows what was moved out of the critical path and its real cost.
- `pendingSaveTabs` vector in `FlashcardState` — remembers the owning tab of each rated card explicitly, avoiding data loss in global sessions (cross-document) and when the user presses Next between ratings. Duplicate consecutive ratings in the same tab are suppressed (one entry per tab per flush cycle).
- Deferred bookkeeping: prune + per-book JSON/profile save + sidebar rebuild moved out of the critical path into a coalesced block (>= 50 ms) serviced by the existing study timer; explicit flush points (session stop, study toggle off, session timer expiry, tab switch, tab close, app exit) prevent losing pending work.
- Per-tab prune/save in deferred block: iterates `pendingSaveTabs`, verifies each tab is still in this window, runs prune-before-save per tab. Sidebar stays window-level.
- Keypress->paint probe in `PaintFlashcardMasks` (Canvas.cpp:4252-4281): arm/consume contract — `rateProbePending` armed in `HandleFlashcardRate` and `CmdFlashcardDeleteActive`; probe fires ONCE on the first paint after a rating where the active card's page is served from a cached tile (using `PhysicalToVirtualForRect` for correct Two Columns v2 column). Logs `[fc][perf] paint: keypress->paint=%dms card=%d page=%d cached=%d` or `OUTLIER` if delta > 5000 ms; flag consumed immediately.
- `FlashcardPrefetchCount(win)` (Commands_Flashcard.cpp:497-507): sync page-info prefetch gets its own count (1..tierCap, max 2) that never collapses to 0 — independent of EWMA/memory pressure. The tile prewarm still uses `FlashcardPrewarmBudget` (can be 0).

### Changed

- `HandleFlashcardRate` order: state update + SM-2 + advance + prefetch + navigate + prewarm + stats + toolbar count + repaint happen first; prune -> save -> sidebar follow asynchronously.
- Nav phase now correctly measures prefetch + navigate + prewarm (previously measured ~0 ms).
- `FlashcardRunDeferredBookkeeping` now iterates `pendingSaveTabs` instead of deriving the tab from `currentCardIdx - 1` (which was wrong for global sessions and Next-between-ratings).
- `FlashcardFlushBookkeeping` no longer derives the tab; runs the deferred block directly with remembered tabs.
- `FlashcardStudyTick` periodic flush calls the new `FlashcardRunDeferredBookkeeping` without a derived tab.
- Removed all "thinking-out-loud" comments from `HandleFlashcardRate`; replaced with one factual comment.
- Sync prefetch calls (4 sites: FlashcardApplyStudyOrder, HandleFlashcardRate, CmdFlashcardStudy ON, CmdFlashcardDeleteActive) now use `FlashcardPrefetchCount` instead of `FlashcardPrewarmBudget` — at least the immediate next card is always warmed.
- EWMA (`cardSwitchMsEwma`) now measures the CRITICAL path duration (`totalMs` from the rate: log) instead of just `FlashcardNavigateToEntryInner` time. Updated in `HandleFlashcardRate` (Commands_Flashcard.cpp:1027-1032) and `CmdFlashcardDeleteActive` (Commands_Flashcard.cpp:1548-1552). Smoothing 0.7/0.3 and 2000 ms clamp preserved.

### Fixed

- Dead drain loop in `FlashcardPrewarmInvalidate` (Commands_Flashcard.cpp:549-556) removed — the condition `(int)(GetTickCount() - deadline) < 0` was false immediately (deadline = now+50). The epoch filter already discards stale jobs; no wait needed. Comment corrected to match actual behavior.

### Verified

- Build green (0 errors, 0 warnings).
- SM-2 content, 60 s per-card cap, owning-tab attribution and prune-before-save order unchanged (read back the diff).
- Two new log lines per rating: critical-path line + deferred line (when deferred work runs).
- Keypress->paint probe logs when cached tile paints the new card.
- Prefetch floor ensures at least 1 card parsed before navigation even on weak machines.
- EWMA now reacts to real user-visible cost.

### Notes

- Up to 50 ms of study-state persistence can be lost if the process dies in that window; study-time credit is NOT deferred (it stays synchronous), so the statistics survive.
- The true keypress->paint latency probe is now IMPLEMENTED (was out of scope previous round).
- Budget split: sync prefetch floor=1..tierCap, async tile prewarm still gated by `FlashcardPrewarmBudget` (can be 0).
- Follow-ups (not implemented): key->state index (no STL: sorted Vec + binary search), async save worker, sidebar incremental update, render-queue priority.
- Config window study-doc read flush: lives in FlashcardToolbar.cpp (not allowed) — follow-up.
