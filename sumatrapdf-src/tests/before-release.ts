// Runs the release suite (regression + ad-hoc + latex).
// Delegates to runSuite("release") from run.ts for the actual test list.
//
// Run:  bun tests/before-release.ts [--no-build]

import { buildApp, isSilentArg } from "./util.ts";
import { runSuite } from "./run.ts";

export async function testit(opts?: { silent?: boolean }): Promise<void> {
  const silent = opts?.silent ?? false;
  // runSuite handles --no-build from CLI
  await runSuite("release", { silent });
  // fc-filter selection persistence probe (registered here only — NOT in manifest.ts / all.ts)
  const { testit: fcFilterSelectionPersist } = await import("./ad-hoc-fc-filter-selection-persist.ts");
  await fcFilterSelectionPersist();
  // '5' / numpad 5 trigger Flashcard Focus (recenter active card)
  const { testit: fcShortcutFocus } = await import("./ad-hoc-fc-shortcut-focus.ts");
  await fcShortcutFocus();
  // fc-ranking format core probe (format, parser, writer, cross-page, legacy compat)
  const { testit: fcRankingFormat } = await import("./ad-hoc-fc-ranking-format.ts");
  await fcRankingFormat();
  // Merged study/auto-scroll timer probe (fails on old code, passes on new)
  const { testit: studyTimerMerge } = await import("./ad-hoc-study-timer-merge.ts");
  await studyTimerMerge();
  // Flashcard Filter crash probe (fails on old code, passes on new)
  const { testit: fcFilterCrash } = await import("./ad-hoc-fc-filter-crash.ts");
  await fcFilterCrash();
  // Cross-page flashcard star level save+reopen regression (fails on old code, passes on new)
  const { testit: fcCrosspageStarsSave } = await import("./ad-hoc-fc-crosspage-stars-save.ts");
  await fcCrosspageStarsSave();
  // The reading-mode semantics: the click starts/stops the CURRENT mode, only the
  // popup switches it (a click that switched the mode broke the Auto-scroll)
  const { testit: autoscrollModeSemantics } = await import("./ad-hoc-autoscroll-mode-semantics.ts");
  await autoscrollModeSemantics();
  // Geometry legs of the same probe (§§4-§10: mid-doc paint, alignment, resize,
  // hold refusal, prewarm, end-stop, seam) — split out so each file stays under
  // the verify-batch 300s/test cap
  const { testit: autoscrollModeSemanticsGeometry } = await import("./ad-hoc-autoscroll-mode-semantics-geometry.ts");
  await autoscrollModeSemanticsGeometry();
  // Scanned-PDF drag pans instead of dragging the page image out (s103; the
  // tiled-ocr case FAILS on old code — image drag-out armed on OCR'd scans)
  const { testit: scanPan } = await import("./ad-hoc-scan-pan.ts");
  await scanPan();
  // Autoroller stable reverse sequence (item 1b — direction mode): the reverse legs
  // FAIL on the transient item-1 revert (fail-before), park/resume/trim-persistence
  // pass on the new code; the speed leg passes on both
  const { testit: autorollerReverse } = await import("./ad-hoc-autoroller-reverse.ts");
  await autorollerReverse();
  // Autoroller blue lag line (item 4 — overlap O): the lag-field leg FAILS on pre-item-4
  // code (fail-before); drag/clamp/advance/reverse legs pass on the new code
  const { testit: autorollerLag } = await import("./ad-hoc-autoroller-lag.ts");
  await autorollerLag();
  // FC toolbar first label must stay the card count ("Cards: ...") across
  // relayouts — the BYCOMMAND pad write used to paint "Ranking" over item 0
  const { testit: fcToolbarCountLabel } = await import("./ad-hoc-fc-toolbar-count-label.ts");
  await fcToolbarCountLabel();
}

if (import.meta.main) {
  const silent = isSilentArg();
  if (!process.argv.includes("--no-build")) {
    buildApp({ silent });
  }
  try {
    await testit({ silent });
  } catch (e) {
    console.error(`\n❌ ${(e as Error)?.message ?? e}`);
    process.exit(1);
  }
  process.exit(0);
}
