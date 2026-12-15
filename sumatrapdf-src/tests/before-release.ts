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
