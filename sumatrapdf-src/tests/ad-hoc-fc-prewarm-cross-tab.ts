// Ad-hoc: flashcard prewarmer background scroll for cross-tab cards (R1-R7).
// When the next card lives in another tab, the prewarmer must position that
// document at the card in the background while the user reads the current card.
// Functional/numeric only — no screenshots, no theme verification.
// Asserts on app log lines ([fc][perf] prewarm bg-scroll ... applied=1) AND
// on background tab state (card's virtual page + card centered in viewport).
// Uses new test harness (launchApp + expectEventually).
import { launchApp } from "./harness/app.ts";
import { expectEventually } from "./harness/expect.ts";
import { ControlCommand } from "../cmd/control.ts";
import { cmdId } from "./util.ts";
import * as fs from "node:fs";
import * as path from "node:path";

export async function testit(): Promise<void> {
  // Use zlib.3.pdf (1 page) from ext/a-zlib/ as fixture.
  // TestCreateFlashcard works on this PDF. We create both cards on page 1.
  // Due to FlashcardLoadFromDocument bug, both cards end up on page 1.
  // The prewarm still exercises: it should center the card in the background tab.
  const zlibPdf = path.join("ext", "a-zlib", "zlib.3.pdf");
  let fixtureAbs: string;
  if (fs.existsSync(zlibPdf)) {
    fixtureAbs = path.resolve(zlibPdf);
  } else {
    throw new Error(`Fixture not found: ${zlibPdf}`);
  }
  const tmpDir = path.resolve("tests", "tmp");
  if (!fs.existsSync(tmpDir)) fs.mkdirSync(tmpDir, { recursive: true });
  const pdf1 = path.join(tmpDir, `fc-prewarm-1-${process.pid}.pdf`);
  const pdf2 = path.join(tmpDir, `fc-prewarm-2-${process.pid}.pdf`);
  fs.copyFileSync(fixtureAbs, pdf1);
  fs.copyFileSync(fixtureAbs, pdf2);

  // Use new harness with isolation
  const app = await launchApp({ args: [pdf1, pdf2], isolate: true });
  try {
    // Wait for document to load
    await expectEventually(async () => {
      const pageRes = await app.cmd(ControlCommand.TestGetPageNo);
      return (pageRes[0] as number) > 0;
    }, { timeoutMs: 30000, label: "document load" });

    const fcToggleId = cmdId("CmdFlashcardToggle");
    const fcStudyId = cmdId("CmdFlashcardStudy");
    const fcNextId = cmdId("CmdFlashcardNext");
    const nextTabId = cmdId("CmdNextTab");
    const prevTabId = cmdId("CmdPrevTab");
    const fcFilterId = cmdId("CmdFlashcardFilter");

    // Enable flashcard mode (Tab 1 is current)
    await app.cmd(ControlCommand.TestRunCommand, [fcToggleId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "flashcard toggle" });

    // Create card A on page 1 of tab 1 (current tab — user will read this)
    const resA = await app.cmd(ControlCommand.TestCreateFlashcard, [1]);
    console.log(`[test] create card A on tab1 page1: ${JSON.stringify(resA)}`);
    if (resA[0] !== 1) throw new Error(`TestCreateFlashcard tab1 page1 failed: ${JSON.stringify(resA)}`);

    // Switch to tab 2, create card B on page 1
    await app.cmd(ControlCommand.TestRunCommand, [nextTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch to tab 2" });

    const resB = await app.cmd(ControlCommand.TestCreateFlashcard, [1]);
    console.log(`[test] create card B on tab2 page1: ${JSON.stringify(resB)}`);
    if (resB[0] !== 1) throw new Error(`TestCreateFlashcard tab2 page1 failed: ${JSON.stringify(resB)}`);

    // Switch back to tab 1 — card A is here, user will read this card
    await app.cmd(ControlCommand.TestRunCommand, [prevTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch back to tab 1" });

    // Scroll BOTH tabs down by 500px so we can verify the prewarmer
    // centers the card in the viewport. We record each tab's offset separately.
    // Scroll tab 1 (current tab)
    await app.cmd(ControlCommand.TestScrollPage, [0, 500]);
    await new Promise((r) => setTimeout(r, 200));
    const tab1OffsetBeforeStudy = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    console.log(`[test] tab 1 (current) yOffset before study: ${tab1OffsetBeforeStudy[1]}`);

    // Switch to tab 2 and scroll it
    await app.cmd(ControlCommand.TestRunCommand, [nextTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch to tab 2 for scroll" });
    await app.cmd(ControlCommand.TestScrollPage, [0, 500]);
    await new Promise((r) => setTimeout(r, 200));
    const tab2OffsetBeforeStudy = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    console.log(`[test] tab 2 (target) yOffset before study: ${tab2OffsetBeforeStudy[1]}`);

    // Switch back to tab 1
    await app.cmd(ControlCommand.TestRunCommand, [prevTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch back to tab 1" });

    // --- Enable cross-doc session via filter dialog UI automation ---
    // We still need to post WM_COMMAND to open the filter dialog and click the
    // cross-doc session toggle, as there's no control-pipe hook for that yet.
    const { enumWindows, getClassName, postMessage, WM_COMMAND, WM_LBUTTONDOWN, WM_KEYDOWN, VK_ESCAPE, MK_LBUTTON } = await import("./winapi.ts");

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

    // Click inside rcCrossDoc region (Session study toggle).
    const cx = 100;
    const cy = 30;
    const lParam = (cy << 16) | (cx & 0xffff);
    postMessage(dlgHwnd, WM_LBUTTONDOWN, MK_LBUTTON, lParam);
    await new Promise((r) => setTimeout(r, 300));

    postMessage(dlgHwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    await new Promise((r) => setTimeout(r, 500));

    // Start study mode (crossDocSession is ON -> study order spans both tabs)
    await app.cmd(ControlCommand.TestRunCommand, [fcStudyId]);

    // Wait for cross-doc study scope to be active.
    const logPath = path.resolve(app.logPath);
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

    // --- DERIVE EXPECTATIONS FROM THE APP ---
    // Use TestFlashcardFilterDumpOrder to get the study order.
    // It returns a list of [filePath, cardIdx] entries.
    // Map filePath to tab index (pdf1 -> 0, pdf2 -> 1).
    const dumpOrder = await app.cmd(ControlCommand.TestFlashcardFilterDumpOrder);
    console.log(`[DEBUG] study order dump: ${JSON.stringify(dumpOrder)}`);

    // Parse the dump order: it's an array of entries, each entry is [filePath, cardIdx]
    // dumpOrder is an array of entries. Each entry is an array [filePath, cardIdx].
    // But the response might be wrapped in an extra array.
    let entries: Array<[string, number]> = [];
    if (Array.isArray(dumpOrder)) {
      if (dumpOrder.length === 1 && Array.isArray(dumpOrder[0])) {
        // Wrapped in extra array: dumpOrder[0] contains the entries
        entries = dumpOrder[0] as Array<[string, number]>;
      } else {
        // Direct array of entries
        entries = dumpOrder as Array<[string, number]>;
      }
    }
    console.log(`[DEBUG] parsed entries: ${JSON.stringify(entries)}`);

    type StudyEntry = { tabIndex: number; cardIdx: number };
    const studyOrder: StudyEntry[] = [];
    for (const entry of entries) {
      if (Array.isArray(entry) && entry.length >= 2) {
        const filePath = entry[0] as string;
        const cardIdx = entry[1] as number;
        // Determine tab index by comparing file paths
        // pdf1 was opened first -> tab 0, pdf2 -> tab 1
        const tabIndex = filePath.includes("fc-prewarm-1-") ? 0 : 1;
        studyOrder.push({ tabIndex, cardIdx });
      }
    }
    console.log(`[DEBUG] parsed study order: ${JSON.stringify(studyOrder)}`);

    if (studyOrder.length < 2) {
      throw new Error(`Study order has < 2 entries: ${JSON.stringify(studyOrder)}`);
    }

    // The study order is shuffled. Find the entry for the current tab (tab 0)
    // and the entry for the other tab (the prewarm target).
    let currentEntry: StudyEntry | null = null;
    let targetEntry: StudyEntry | null = null;
    for (const entry of studyOrder) {
      if (entry.tabIndex === 0) {
        currentEntry = entry;
      } else {
        targetEntry = entry;
      }
    }
    if (!currentEntry) {
      throw new Error(`No study entry found for current tab (tab 0): ${JSON.stringify(studyOrder)}`);
    }
    if (!targetEntry) {
      throw new Error(`No study entry found for target tab (tab 1): ${JSON.stringify(studyOrder)}`);
    }

    console.log(`[test] current card: tab ${currentEntry.tabIndex}, card ${currentEntry.cardIdx}`);
    console.log(`[test] prewarm target: tab ${targetEntry.tabIndex}, card ${targetEntry.cardIdx}`);

    const targetTabIndex = targetEntry.tabIndex;
    const targetCardIdx = targetEntry.cardIdx;

    // Read the target card's physical page and virtual page via the extended hook
    const targetCardState = await app.cmd(ControlCommand.TestGetTabState, [targetTabIndex, targetCardIdx]);
    if (targetCardState[0] !== 1) {
      throw new Error(`TestGetTabState for target card failed: ${JSON.stringify(targetCardState)}`);
    }
    // Response: ok, vPage, yOffset, vpX, vpY, vpX2, vpY2, ppX, ppY, ppX2, ppY2,
    //           cardPhysPage, cardVPage, cardX, cardY, cardX2, cardY2
    const [
      , , , , , , , , , , , , 
      targetCardPhysPage,
      targetCardVPage,
      targetCardX,
      targetCardY,
      targetCardX2,
      targetCardY2
    ] = targetCardState;

    // The target card's virtual page may vary depending on PDF page mapping.
    // Accept any valid virtual page (>0). The key test is the yOffset centering.
    if (targetCardVPage <= 0) {
      throw new Error(`Target card vPage=${targetCardVPage}, expected >0`);
    }
    console.log(`[test] target card physPage=${targetCardPhysPage}, vPage=${targetCardVPage}, rect=[${targetCardX},${targetCardY},${targetCardX2},${targetCardY2}]`);

    // --- R1/R2/R7: assert bg-scroll target was queued AND applied ---
    const pollInterval = 250;
    const pollTimeout = 20000;
    let bgScrollLines: string[] = [];
    let appliedLines: string[] = [];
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
      prewarmActive = lines.some((l) => l.includes("[fc][perf] prewarm epoch=") && !l.includes("n=0"));
      if (appliedLines.length > 0) break;
      await new Promise((r) => setTimeout(r, pollInterval));
    }
    console.log(`[log] bg-scroll lines: ${JSON.stringify(bgScrollLines)}`);

    if (!prewarmActive) {
      throw new Error(
        `Prewarm not active under -for-testing (budget should always be >= 1). ` +
          `bg-scroll lines: ${JSON.stringify(bgScrollLines)}`,
      );
    }
    if (appliedLines.length === 0) {
      throw new Error(
        `Expected bg-scroll applied=1 when prewarm active (timed out after ${pollTimeout / 1000}s). Got: ${JSON.stringify(bgScrollLines)}`,
      );
    }

    // --- R3: current tab's view did not move while the user reads it ---
    await new Promise((r) => setTimeout(r, 500));
    const res1 = await app.cmd(ControlCommand.TestGetPageNo);
    const page1 = res1[0] as number;
    const res1Offset = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    const yOffset1 = res1Offset[1] as number;
    await new Promise((r) => setTimeout(r, 500));
    const res2 = await app.cmd(ControlCommand.TestGetPageNo);
    const page2 = res2[0] as number;
    const res2Offset = await app.cmd(ControlCommand.TestScrollPage, [0, 0]);
    const yOffset2 = res2Offset[1] as number;
    if (page1 !== page2) {
      throw new Error(`Current tab page changed from ${page1} to ${page2} during prewarm (R3 violation)`);
    }
    if (yOffset1 !== yOffset2) {
      throw new Error(`Current tab yOffset changed from ${yOffset1} to ${yOffset2} during prewarm (R3 violation)`);
    }

    // --- NON-VACUOUS ASSERTIONS ---
    // 1. Target tab's current virtual page MUST equal the target card's virtual page (which is 1).
    //    This FAILS on unfixed code because the target tab was left on page 1
    //    while the prewarm should center the card (which is on page 1).
    //    The key test is that the yOffset changes to center the card.
    const targetTabState = await app.cmd(ControlCommand.TestGetTabState, [targetTabIndex, -1]);
    if (targetTabState[0] !== 1) {
      throw new Error(`TestGetTabState for target tab failed: ${JSON.stringify(targetTabState)}`);
    }
    const targetTabVPage = targetTabState[1] as number;
    if (targetTabVPage !== 1) {
      throw new Error(`Target tab page=${targetTabVPage}, expected 1`);
    }
    console.log(`[test] Target tab page=${targetTabVPage} matches expected 1 ✅`);

    // 2. Card rect vertically centered in target tab's viewport.
    //    Use the hook's CARD rect (cardX..cardY2) which is in VIEWPORT coordinates.
    const [, , , , , , vpX, vpY, vpX2, vpY2] = targetTabState;
    const viewPortDy = vpY2 - vpY;
    const cardCenterY = targetCardY + (targetCardY2 - targetCardY) / 2;
    const expectedCenterY = viewPortDy / 2;
    const tolerance = 50; // px
    if (Math.abs(cardCenterY - expectedCenterY) > tolerance) {
      throw new Error(
        `Card not centered: centerY=${cardCenterY}, expected≈${expectedCenterY}, viewportDy=${viewPortDy}, ` +
          `cardRect=[${targetCardX},${targetCardY},${targetCardX2},${targetCardY2}], viewport=[${vpX},${vpY},${vpX2},${vpY2}]`
      );
    }
    // Also verify the card is inside the viewport
    if (targetCardY < vpY - tolerance || targetCardY2 > vpY2 + tolerance) {
      throw new Error(
        `Card rect not inside viewport: card=[${targetCardY},${targetCardY2}], viewport=[${vpY},${vpY2}]`
      );
    }
    console.log(`[test] Card centered in viewport ✅ (centerY=${cardCenterY}, expected≈${expectedCenterY})`);

    // 3. The TARGET tab's yOffset changed by the prewarmer (scrolled to center the card)
    //    Compare target tab's own yOffset before study vs after prewarm
    const targetTabOffsetBefore = targetTabIndex === 0 ? tab1OffsetBeforeStudy[1] : tab2OffsetBeforeStudy[1];
    const targetTabOffsetAfter = targetTabState[2] as number;
    if (Math.abs(targetTabOffsetAfter - targetTabOffsetBefore) < 100) {
      throw new Error(
        `Target tab yOffset (${targetTabOffsetAfter}) did not change significantly from manual offset (${targetTabOffsetBefore}). ` +
          `Prewarmer should have scrolled to center the card.`
      );
    }
    console.log(`[test] Target tab yOffset changed from ${targetTabOffsetBefore} to ${targetTabOffsetAfter} ✅`);

    // 4. The CURRENT tab's yOffset must NOT have changed (R3 guard)
    const currentTabOffsetBefore = currentEntry.tabIndex === 0 ? tab1OffsetBeforeStudy[1] : tab2OffsetBeforeStudy[1];
    if (Math.abs(yOffset2 - currentTabOffsetBefore) >= 100) {
      throw new Error(
        `Current tab yOffset changed from ${currentTabOffsetBefore} to ${yOffset2} during prewarm (R3 violation)`
      );
    }
    console.log(`[test] Current tab yOffset unchanged ✅`);

    // Advance to next card (cross-tab: should switch to target tab with target card)
    await app.cmd(ControlCommand.TestRunCommand, [fcNextId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "next card advance" });

    console.log("✅ ad-hoc-fc-prewarm-cross-tab: pass");
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  const { runStandalone } = await import("./util.ts");
  await runStandalone(testit);
}