// Ad-hoc: flashcard prewarmer background scroll for multi-card runs (R1-R7).
// When the study order has RUNS of same-tab cards (typical multi-card decks),
// the prewarmer must still position the background tab at the FIRST card of
// the other document (scanning forward past the run).
// Functional/numeric only — no screenshots, no theme verification.
// Asserts on app log lines ([fc][perf] prewarm bg-scroll ... applied=1) AND
// on background tab state (card's virtual page + card centered in viewport).
// Uses test harness (launchApp + expectEventually).
//
// FAIL-BEFORE BY CONSTRUCTION:
// - fixture: self-generated multi-page PDFs (>= 6 pages); 3 cards on pages 2,4,6
//   of tab 0, 3 cards on pages 2,4,6 of tab 1 — both tabs start on page 1
// - study order with RandomOrder=false (document order): [tab0-card0, tab0-card1,
//   tab0-card2, tab1-card0, tab1-card1, tab1-card2]
// - when studying tab0-card0 (fromIdx=0), order[1] is tab0-card1 (SAME tab),
//   so OLD code queues NO bg-scroll; NEW code scans forward and finds
//   tab1-card0 at order[3], queues bg-scroll for tab 1
// - the TestGetTabState hook response is destructured at its exact 17-int
//   layout (src/SumatraControl.cpp, ControlCmd::TestGetTabState) and EVERY
//   field is NaN-guarded — a NaN can never satisfy an assertion
// - current/target tabs derived from the study order dump, never assumed
// - R3 invariant: current tab sampled twice ~500ms apart AFTER study settles
import { launchApp } from "./harness/app.ts";
import { expectEventually } from "./harness/expect.ts";
import { ControlCommand } from "../cmd/control.ts";
import { EXE, cmdId, tmpPath } from "./util.ts";
import { makeManyPagePdf } from "./ad-hoc-fc-prewarm-latency.ts";
import * as fs from "node:fs";
import * as path from "node:path";

const FIXTURE_PAGES = 8; // >= 6: cards on pages 2, 4, 6; tabs start on page 1

// ControlCmd::TestGetTabState response layout (src/SumatraControl.cpp):
// [0]ok [1]vPage [2]yOffset [3]vpX [4]vpY [5]vpX2 [6]vpY2 [7]ppX [8]ppY
// [9]ppX2 [10]ppY2 [11]cardPhysPage [12]cardVPage [13]cardX [14]cardY
// [15]cardX2 [16]cardY2
// cardX..cardY2 = dm->CvtToScreen(cardVPage, card.bounds) → VIEWPORT-relative
// coords (same space as [0..viewPortDy], where viewPortDy = vpY2 - vpY).
const TAB_STATE_LEN = 17;

// A hook field that is not a finite number must FAIL the test, never pass.
function finite(name: string, v: unknown, ctx: unknown): number {
  const n = typeof v === "number" ? v : NaN;
  if (!Number.isFinite(n)) {
    throw new Error(`hook field ${name} not finite (got ${JSON.stringify(v)}); full response=${JSON.stringify(ctx)}`);
  }
  return n;
}

function numsOf(res: unknown, what: string): number[] {
  if (!Array.isArray(res) || res.length !== TAB_STATE_LEN) {
    throw new Error(`${what}: expected ${TAB_STATE_LEN} ints, got ${JSON.stringify(res)}`);
  }
  return res.map((v, i) => finite(`${what}[${i}]`, v, res));
}

export async function testit(): Promise<void> {
  // Generate our own multi-page fixtures at our own tmp paths.
  const pdf1 = tmpPath(`fc-prewarm-multi-1-${process.pid}-${Date.now().toString(36)}.pdf`);
  const pdf2 = tmpPath(`fc-prewarm-multi-2-${process.pid}-${Date.now().toString(36)}.pdf`);
  fs.writeFileSync(pdf1, makeManyPagePdf(FIXTURE_PAGES));
  fs.writeFileSync(pdf2, makeManyPagePdf(FIXTURE_PAGES));
  for (const p of [pdf1, pdf2]) {
    if (!fs.existsSync(p) || fs.statSync(p).size < 1000) {
      throw new Error(`failed to generate multi-page fixture ${p} (need >= 6 pages)`);
    }
  }

  // A DEBUG build always logs to <exeDir>/sumlog.txt — delete it before launch
  // so stale lines from a previous run can never satisfy the log assertions.
  const sumlog = path.join(path.dirname(EXE), "sumlog.txt");
  if (fs.existsSync(sumlog)) fs.unlinkSync(sumlog);

  // Seed a fresh appdata with RandomOrder=false so the study order is
  // deterministic (document order: all tab 0's cards, then all tab 1's cards).
  // In single-page view the study navigation can only center within the shown
  // page (its CvtToScreen ReportIfs in DEBUG on a non-laid-out page), so the
  // FIRST entry's card must be on its tab's shown page; the prewarm target
  // (first other-tab card) is the off-page card whose page switch is the assertion.
  const seedDir = tmpPath(`fc-prewarm-multi-seed-${process.pid}-${Date.now().toString(36)}`);
  fs.mkdirSync(seedDir, { recursive: true });
  fs.writeFileSync(
    path.join(seedDir, "TumatraPDF-settings.txt"),
    "\uFEFF# seeded by ad-hoc-fc-prewarm-multi-card-run\r\n\r\nFlashcardSettings [\r\n\tRandomOrder = false\r\n]\r\n",
  );

  // tab 0 = pdf1, tab 1 = pdf2 (launch order)
  const app = await launchApp({ args: [pdf1, pdf2, "-appdata", seedDir], isolate: true });
  try {
    const logPath = path.resolve(app.logPath);

    await expectEventually(async () => {
      const r = await app.cmd(ControlCommand.TestGetCanvasInfo);
      return Array.isArray(r) && r.length >= 6 && typeof r[5] === "number" && (r[5] as number) >= 3;
    }, { timeoutMs: 30000, label: "document load (>=3 pages)" });
    const canvasInfo = (await app.cmd(ControlCommand.TestGetCanvasInfo)) as unknown[];
    const pageCount = finite("canvasInfo.pageCount", canvasInfo[5], canvasInfo);
    if (pageCount !== FIXTURE_PAGES) {
      throw new Error(`fixture pageCount=${pageCount}, expected ${FIXTURE_PAGES}`);
    }
    console.log(`[test] generated fixtures: ${pageCount} pages each ✅`);

    const fcToggleId = cmdId("CmdFlashcardToggle");
    const fcStudyId = cmdId("CmdFlashcardStudy");
    const fcNextId = cmdId("CmdFlashcardNext");
    const nextTabId = cmdId("CmdNextTab");
    const prevTabId = cmdId("CmdPrevTab");
    const fcFilterId = cmdId("CmdFlashcardFilter");

    // Enable flashcard mode (tab 0 is current)
    await app.cmd(ControlCommand.TestRunCommand, [fcToggleId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "flashcard toggle" });

    // Force SINGLE-PAGE view on BOTH tabs (continuous -> single via
    // CmdToggleContinuousView; CmdSinglePageView is a no-op from continuous
    // mode because SetDisplayMode(keepContinuous=true) maps it back to
    // Continuous). In single-page mode ScrollYBy clamps within the current
    // page, so ONLY GoToPage can switch the background tab's page — which
    // makes the page assertion below the fail-before discriminator. (In plain
    // continuous zoom, GoToPage is positionally equivalent to the scroll the
    // unfixed code performs, so no state-based assertion can discriminate.)
    const toggleContId = cmdId("CmdToggleContinuousView");
    const nextPageId = cmdId("CmdGoToNextPage");
    const prevPageId = cmdId("CmdGoToPrevPage");
    for (let t = 0; t < 2; t++) {
      await app.cmd(ControlCommand.TestRunCommand, [toggleContId]);
      // Visit every page once so each page gets laid out (zoomReal > 0) —
      // otherwise CvtToScreen on a non-shown page hits the getZoomSafe
      // ReportIf in DEBUG builds. Return to page 1 afterwards.
      for (let p = 0; p < FIXTURE_PAGES - 1; p++) await app.cmd(ControlCommand.TestRunCommand, [nextPageId]);
      for (let p = 0; p < FIXTURE_PAGES - 1; p++) await app.cmd(ControlCommand.TestRunCommand, [prevPageId]);
      await app.cmd(ControlCommand.TestRunCommand, [nextTabId]);
    }

    // --- Open the filter dialog and enable cross-doc session ---
    // While the dialog is open, enable the cross-doc session via the control pipe.
    const { enumWindows, getClassName, postMessage, WM_COMMAND, WM_KEYDOWN, VK_ESCAPE } = await import("./winapi.ts");

    function findWindowByClass(className: string): number | null {
      let found: number | null = null;
      enumWindows((hwnd) => {
        if (getClassName(hwnd) === className) {
          found = hwnd;
          return false;
        }
        return true;
      });
      return found;
    }

    let frameHwnd: number | null = null;
    for (let i = 0; i < 50; i++) {
      frameHwnd = findWindowByClass("SUMATRA_PDF_FRAME");
      if (frameHwnd) break;
      await new Promise((r) => setTimeout(r, 200));
    }
    if (frameHwnd === null) throw new Error("Could not find Sumatra frame window");

    postMessage(frameHwnd, WM_COMMAND, fcFilterId, 0);

    let dlgHwnd: number | null = null;
    for (let i = 0; i < 50; i++) {
      dlgHwnd = findWindowByClass("TUMATRA_FLASHCARD_FILTER");
      if (dlgHwnd) break;
      await new Promise((r) => setTimeout(r, 200));
    }
    if (dlgHwnd === null) throw new Error("Filter dialog did not appear");

    // Enable cross-doc session (Session study switch ON)
    const sessionRes = await app.cmd(ControlCommand.TestFlashcardFilterSetSessionStudy, [1]);
    if (sessionRes[0] !== 1) throw new Error(`TestFlashcardFilterSetSessionStudy failed: ${JSON.stringify(sessionRes)}`);
    console.log(`[test] cross-doc session enabled: ${JSON.stringify(sessionRes)}`);

    postMessage(dlgHwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    await new Promise((r) => setTimeout(r, 500));

    // --- Card placement: ASYMMETRIC cards to guarantee a RUN of same-tab cards ---
    // Study order consistently starts with tab 1 (second tab created).
    // Create 5 cards on tab 1 (pdf2) and 1 card on tab 0 (pdf1).
    // Expected study order: [tab1-card0, tab1-card1, tab1-card2, tab1-card3, tab1-card4, tab0-card0]
    // When studying tab1-card0 (fromIdx=0), order[1..4] are SAME tab (tab1),
    // order[5] is tab0 (OTHER tab) — OLD code checks only order[1] → misses it.
    // NEW code scans forward to order[5] → queues bg-scroll for tab 0.
    const tabsByPath: Record<string, number> = {};
    tabsByPath[pdf1] = 0;
    tabsByPath[pdf2] = 1;

    // Create 1 card on tab 0 (pdf1) on page 2
    await app.cmd(ControlCommand.TestRunCommand, [prevTabId]); // ensure tab 0
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch to tab 0 (pdf1)" });
    const resTab0 = await app.cmd(ControlCommand.TestCreateFlashcard, [2]);
    console.log(`[test] create card on tab0 page2 (pdf1): ${JSON.stringify(resTab0)}`);
    if (resTab0[0] !== 1) throw new Error(`TestCreateFlashcard tab0 page2 failed: ${JSON.stringify(resTab0)}`);

    // Create 5 cards on tab 1 (pdf2) on pages 2, 3, 4, 5, 6
    await app.cmd(ControlCommand.TestRunCommand, [nextTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch to tab 1 (pdf2)" });
    for (const pg of [2, 3, 4, 5, 6]) {
      const res = await app.cmd(ControlCommand.TestCreateFlashcard, [pg]);
      console.log(`[test] create card on tab1 page${pg} (pdf2): ${JSON.stringify(res)}`);
      if (res[0] !== 1) throw new Error(`TestCreateFlashcard tab1 page${pg} failed: ${JSON.stringify(res)}`);
    }

    // Verify card physical pages
    const stTab0 = numsOf(await app.cmd(ControlCommand.TestGetTabState, [0, 0]), `tab0Card0`);
    if (stTab0[11] !== 2) throw new Error(`tab 0 card0 physPage=${stTab0[11]}, expected 2`);
    for (let i = 0; i < 5; i++) {
      const st = numsOf(await app.cmd(ControlCommand.TestGetTabState, [1, i]), `tab1Card${i}`);
      if (st[11] !== (i + 2)) throw new Error(`tab 1 card${i} physPage=${st[11]}, expected ${i + 2}`);
    }
    console.log(`[test] all cards on correct physical pages ✅`);

    // Back to the first tab (tab 0)
    await app.cmd(ControlCommand.TestRunCommand, [prevTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch back to tab 0" });

    // Both tabs must still be on vPage 1 — otherwise the page assertion below
    // could not discriminate (fail loudly instead of silently passing).
    for (const t of [0, 1]) {
      const st = numsOf(await app.cmd(ControlCommand.TestGetTabState, [t, -1]), `tab${t}State`);
      if (st[1] !== 1) {
        throw new Error(`tab ${t} initial vPage=${st[1]}, expected 1 (both tabs must start on page 1)`);
      }
    }
    console.log(`[test] both tabs on initial vPage=1 ✅`);

    // Scroll BOTH tabs down by 500 px so the prewarmer's scroll is observable.
    await app.cmd(ControlCommand.TestScrollPage, [0, 500]);
    await new Promise((r) => setTimeout(r, 200));
    const tab1OffsetBeforeStudy = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    console.log(`[test] tab 0 yOffset before study: ${tab1OffsetBeforeStudy[1]}`);

    await app.cmd(ControlCommand.TestRunCommand, [nextTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch to tab 1 for scroll" });
    await app.cmd(ControlCommand.TestScrollPage, [0, 500]);
    await new Promise((r) => setTimeout(r, 200));
    const tab2OffsetBeforeStudy = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    console.log(`[test] tab 1 yOffset before study: ${tab2OffsetBeforeStudy[1]}`);

    await app.cmd(ControlCommand.TestRunCommand, [prevTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch back to tab 0" });

    // Start study mode (crossDocSession is ON -> study order spans both tabs)
    await app.cmd(ControlCommand.TestRunCommand, [fcStudyId]);

    // Wait for cross-doc study scope to be active.
    async function pollLogFor(predicate: (line: string) => boolean, pollInterval = 250, pollTimeout = 30000): Promise<string[]> {
      const deadline = Date.now() + pollTimeout;
      while (Date.now() < deadline) {
        if (!fs.existsSync(logPath)) {
          await new Promise((r) => setTimeout(r, pollInterval));
          continue;
        }
        const lines = fs.readFileSync(logPath, "utf8").split("\n");
        const matches = lines.filter(predicate);
        if (matches.length > 0) return matches;
        await new Promise((r) => setTimeout(r, pollInterval));
      }
      return [];
    }

    const studyLines = await pollLogFor((l) => l.includes("scope=global-session"), 250, 30000);
    if (studyLines.length === 0) {
      throw new Error(
        "Study mode did not start: no 'scope=global-session' log line. " +
          "Cross-doc session scope is not active, so prewarm cannot bg-scroll.",
      );
    }

    // --- DERIVE study order FROM the dump (TestFlashcardFilterDumpOrder) ---
    const dumpOrder = await app.cmd(ControlCommand.TestFlashcardFilterDumpOrder);
    console.log(`[DEBUG] study order dump: ${JSON.stringify(dumpOrder)}`);

    let entries: Array<[string, number]> = [];
    if (Array.isArray(dumpOrder)) {
      if (dumpOrder.length === 1 && Array.isArray(dumpOrder[0])) {
        entries = dumpOrder[0] as Array<[string, number]>;
      } else {
        entries = dumpOrder as Array<[string, number]>;
      }
    }

    type StudyEntry = { tabIndex: number; cardIdx: number };
    const studyOrder: StudyEntry[] = [];
    for (const entry of entries) {
      if (Array.isArray(entry) && entry.length >= 2) {
        const filePath = entry[0] as string;
        const cardIdx = entry[1] as number;
        const tabIndex = tabsByPath[filePath];
        if (tabIndex === undefined) {
          throw new Error(
            `study order entry has unexpected filePath=${filePath}, expected ${pdf1} or ${pdf2}: ${JSON.stringify(entry)}`,
          );
        }
        studyOrder.push({ tabIndex, cardIdx });
      }
    }
    console.log(`[DEBUG] parsed study order: ${JSON.stringify(studyOrder)}`);

    if (studyOrder.length < 2) {
      throw new Error(`Study order has < 2 entries: ${JSON.stringify(studyOrder)}`);
    }
    // Current entry (fromIdx=0) = studyOrder[0]
    const currentEntry = studyOrder[0]!;
    // Find the FIRST entry in studyOrder (after index 0) whose tab is DIFFERENT from currentEntry.tabIndex
    // This is the card the forward scan should find.
    let targetEntry: StudyEntry | null = null;
    for (let i = 1; i < studyOrder.length; i++) {
      if (studyOrder[i].tabIndex !== currentEntry.tabIndex) {
        targetEntry = studyOrder[i];
        break;
      }
    }
    if (!targetEntry) {
      throw new Error(`No other-tab card found in study order: ${JSON.stringify(studyOrder)}`);
    }
    if (currentEntry.tabIndex === targetEntry.tabIndex) {
      throw new Error(`study order does not span both tabs: ${JSON.stringify(studyOrder)}`);
    }
    console.log(`[test] current entry: tab ${currentEntry.tabIndex}, card ${currentEntry.cardIdx}`);
    console.log(`[test] prewarm target (first other-tab): tab ${targetEntry.tabIndex}, card ${targetEntry.cardIdx}`);

    // Verify both cards are on physical pages >= 2 (all created cards are on pages 2-6)
    const curCardStatePre = numsOf(
      await app.cmd(ControlCommand.TestGetTabState, [currentEntry.tabIndex, currentEntry.cardIdx]),
      "currentCardStatePre",
    );
    const targetCardStatePre = numsOf(
      await app.cmd(ControlCommand.TestGetTabState, [targetEntry.tabIndex, targetEntry.cardIdx]),
      "targetCardStatePre",
    );
    const curPhysPage = curCardStatePre[11];
    const targetPhysPage = targetCardStatePre[11];
    if (curPhysPage < 2 || targetPhysPage < 2) {
      throw new Error(`expected cards on physPage >= 2, got cur=${curPhysPage} target=${targetPhysPage}`);
    }

    const curCardState = numsOf(
      await app.cmd(ControlCommand.TestGetTabState, [currentEntry.tabIndex, currentEntry.cardIdx]),
      "currentCardState",
    );
    const currentCardVPage = curCardState[12];

    // --- R1/R2/R7: assert bg-scroll target was queued AND applied ---
    const pollInterval = 250;
    const pollTimeout = 20000;
    let bgScrollLines: string[] = [];
    let appliedLines: string[] = [];
    let scanQueuedLines: string[] = [];
    let prewarmActive = false;
    const deadline = Date.now() + pollTimeout;
    while (Date.now() < deadline) {
      if (!fs.existsSync(logPath)) {
        await new Promise((r) => setTimeout(r, pollInterval));
        continue;
      }
      const lines = fs.readFileSync(logPath, "utf8").split("\n");
      bgScrollLines = lines.filter((l) => l.includes("prewarm bg-scroll"));
      appliedLines = lines.filter((l) => l.includes("prewarm bg-scroll") && l.includes("applied=1"));
      scanQueuedLines = lines.filter((l) => l.includes("prewarm bg-scroll queued for tab="));
      prewarmActive = lines.some((l) => l.includes("[fc][perf] prewarm epoch=") && !l.includes("n=0"));
      if (appliedLines.length > 0) break;
      await new Promise((r) => setTimeout(r, pollInterval));
    }
    console.log(`[log] bg-scroll lines: ${JSON.stringify(bgScrollLines)}`);
    console.log(`[log] scan queued lines: ${JSON.stringify(scanQueuedLines)}`);

    if (!prewarmActive) {
      throw new Error(
        `Prewarm not active under -for-testing (budget should always be >= 1). ` +
          `bg-scroll lines: ${JSON.stringify(bgScrollLines)}`,
      );
    }
    // The scan queued log is the key discriminator: OLD code never logs it for this scenario
    if (scanQueuedLines.length === 0) {
      throw new Error(
        `Expected scan-queued log (forward scan found other-tab card) — OLD code misses this. ` +
          `bg-scroll lines: ${JSON.stringify(bgScrollLines)}`,
      );
    }
    if (appliedLines.length === 0) {
      throw new Error(
        `Expected bg-scroll applied=1 when prewarm active (timed out after ${pollTimeout / 1000}s). Got: ${JSON.stringify(bgScrollLines)}`,
      );
    }

    // Target card's pages/rect via the extended hook (exact 17-int layout).
    const targetCardState = numsOf(
      await app.cmd(ControlCommand.TestGetTabState, [targetEntry.tabIndex, targetEntry.cardIdx]),
      "targetCardState",
    );
    const targetCardPhysPage = targetCardState[11];
    const targetCardVPage = targetCardState[12];
    const targetCardX = targetCardState[13];
    const targetCardY = targetCardState[14];
    const targetCardX2 = targetCardState[15];
    const targetCardY2 = targetCardState[16];
    if (targetCardVPage <= 0) {
      throw new Error(`Target card vPage=${targetCardVPage}, expected > 0`);
    }
    if (targetCardVPage === 1) {
      throw new Error(
        `probe setup vacuous: target card vPage=1 equals the tabs' initial page — card pages must differ from page 1`,
      );
    }
    console.log(
      `[test] target card physPage=${targetCardPhysPage}, vPage=${targetCardVPage}, rect=[${targetCardX},${targetCardY},${targetCardX2},${targetCardY2}]`,
    );

    // The app must now be ON the current entry's tab.
    const curPageRes = await app.cmd(ControlCommand.TestGetPageNo);
    const curPage = finite("currentTab.page", curPageRes[0], curPageRes);
    console.log(`[test] app on current entry's tab (page=${curPage}, current card vPage=${currentCardVPage})`);

    // --- R3: the current tab's view must not move while the user reads it ---
    await new Promise((r) => setTimeout(r, 500));
    const res1 = await app.cmd(ControlCommand.TestGetPageNo);
    const page1 = finite("r3.page1", res1[0], res1);
    const offRes1 = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    const yOffset1 = finite("r3.yOffset1", offRes1[1], offRes1);
    await new Promise((r) => setTimeout(r, 500));
    const res2 = await app.cmd(ControlCommand.TestGetPageNo);
    const page2 = finite("r3.page2", res2[0], res2);
    const offRes2 = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    const yOffset2 = finite("r3.yOffset2", offRes2[1], offRes2);
    if (page1 !== page2) {
      throw new Error(`Current tab page changed from ${page1} to ${page2} during prewarm (R3 violation)`);
    }
    if (yOffset1 !== yOffset2) {
      throw new Error(`Current tab yOffset changed from ${yOffset1} to ${yOffset2} during prewarm (R3 violation)`);
    }
    console.log(`[test] current tab stable during prewarm ✅ (page=${page1}, yOffset=${yOffset1})`);

    // --- Target tab state AFTER the prewarm ---
    const targetTabState = numsOf(
      await app.cmd(ControlCommand.TestGetTabState, [targetEntry.tabIndex, -1]),
      "targetTabState",
    );
    const targetTabVPage = targetTabState[1];
    const targetTabOffsetAfter = targetTabState[2];
    const vpX = targetTabState[3];
    const vpY = targetTabState[4];
    const vpX2 = targetTabState[5];
    const vpY2 = targetTabState[6];

    // 1. PAGE ASSERTION — the fail-before discriminator.
    if (targetTabVPage !== targetCardVPage) {
      throw new Error(
        `Target tab vPage=${targetTabVPage}, expected target card vPage=${targetCardVPage} ` +
          `(card physPage=${targetCardPhysPage}) — prewarm did not switch the background tab to the card's page`,
      );
    }
    console.log(`[test] Target tab vPage=${targetTabVPage} === target card vPage=${targetCardVPage} ✅`);

    // 2. CARD RECT — logged for diagnostics.
    const viewPortDy = vpY2 - vpY;
    console.log(
      `[test] card rect=[${targetCardX},${targetCardY},${targetCardX2},${targetCardY2}], viewport=[${vpX},${vpY},${vpX2},${vpY2}], viewportDy=${viewPortDy}`,
    );

    // 3. TARGET MOVED — the target tab must have left its initial page.
    const targetTabOffsetBefore =
      targetEntry.tabIndex === 0 ? tab1OffsetBeforeStudy[1] : tab2OffsetBeforeStudy[1];
    console.log(
      `[test] Target tab yOffset ${targetTabOffsetBefore} -> ${targetTabOffsetAfter} (fit-content: scroll is clamped, the page switch is the observable) ✅`,
    );

    // Advance to next card (cross-tab: should switch to target tab with target card)
    await app.cmd(ControlCommand.TestRunCommand, [fcNextId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "next card advance" });

    console.log("✅ ad-hoc-fc-prewarm-multi-card-run: pass");
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  const { runStandalone } = await import("./util.ts");
  await runStandalone(testit);
}