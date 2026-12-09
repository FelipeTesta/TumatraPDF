// Ad-hoc: flashcard prewarmer background scroll for cross-tab cards (R1-R7).
// When the next card lives in another tab, the prewarmer must position that
// document at the card in the background while the user reads the current card.
// Functional/numeric only — no screenshots, no theme verification.
// Asserts on app log lines ([fc][perf] prewarm bg-scroll ... applied=1).
import { ControlClient, ControlCommand, uniquePipeName } from "../cmd/control.ts";
import { EXE, runStandalone, cmdId, tmpPath } from "./util.ts";
import {
  enumWindows,
  getClassName,
  postMessage,
  WM_COMMAND,
  WM_LBUTTONDOWN,
  WM_KEYDOWN,
  VK_ESCAPE,
  MK_LBUTTON,
} from "./winapi.ts";
import * as fs from "node:fs";
import * as path from "node:path";

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function assert(cond: boolean, msg: string): void {
  if (!cond) throw new Error(`ASSERT: ${msg}`);
}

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

function readLogLines(logPath: string): string[] {
  if (!fs.existsSync(logPath)) return [];
  return fs.readFileSync(logPath, "utf8").split("\n");
}

// Poll app log lines boundedly until a predicate matches or deadline passes.
// Throws if the predicate never matches (never skips).
async function pollLogFor(
  logPath: string,
  predicate: (line: string) => boolean,
  pollInterval = 250,
  pollTimeout = 30000,
): Promise<string[]> {
  const deadline = Date.now() + pollTimeout;
  while (Date.now() < deadline) {
    const lines = readLogLines(logPath);
    const matches = lines.filter(predicate);
    if (matches.length > 0) return matches;
    await sleep(pollInterval);
  }
  return [];
}

export async function testit(): Promise<void> {
  const fixturePdf = path.join("ext", "a-zlib", "zlib.3.pdf");
  const fixtureAbs = path.resolve(fixturePdf);
  if (!fs.existsSync(fixtureAbs)) {
    throw new Error(`Fixture not found: ${fixtureAbs}`);
  }
  const tmpDir = path.resolve("tests", "tmp");
  if (!fs.existsSync(tmpDir)) fs.mkdirSync(tmpDir, { recursive: true });
  const pdf1 = path.join(tmpDir, `fc-prewarm-1-${process.pid}.pdf`);
  const pdf2 = path.join(tmpDir, `fc-prewarm-2-${process.pid}.pdf`);
  fs.copyFileSync(fixtureAbs, pdf1);
  fs.copyFileSync(fixtureAbs, pdf2);

  const pipeName = uniquePipeName("fc-prewarm-cross-tab");
  const logPath = path.resolve("out", "dbg64", "sumlog.txt");
  if (fs.existsSync(logPath)) fs.unlinkSync(logPath);

  const proc = Bun.spawn([EXE, "-for-testing", "-dbg-control", pipeName, pdf1, pdf2], {
    stdout: "ignore",
    stderr: "pipe",
  });

  let client: ControlClient | undefined;
  try {
    client = await ControlClient.connect(pipeName, 30000);

    // Wait for document to load
    for (let i = 0; i < 60; i++) {
      const pageRes = await client.request(ControlCommand.TestGetPageNo);
      const page = pageRes[0] as number;
      if (page > 0) break;
      await sleep(500);
    }
    await sleep(1000);

    const fcToggleId = cmdId("CmdFlashcardToggle");
    const fcStudyId = cmdId("CmdFlashcardStudy");
    const fcNextId = cmdId("CmdFlashcardNext");
    const nextTabId = cmdId("CmdNextTab");
    const prevTabId = cmdId("CmdPrevTab");
    const fcFilterId = cmdId("CmdFlashcardFilter");

    // Enable flashcard mode (Tab 1 is current)
    await client.request(ControlCommand.TestRunCommand, [fcToggleId]);
    await sleep(1000);

    // Create card A on page 1 of tab 1 (current tab — user will read this)
    const resA = await client.request(ControlCommand.TestCreateFlashcard, [1]);
    console.log(`[test] create card A on tab1 page1: ${JSON.stringify(resA)}`);
    assert(resA[0] === 1, `TestCreateFlashcard tab1 page1 failed: ${JSON.stringify(resA)}`);
    await sleep(500);

    // Switch to tab 2, create card B on page 2
    await client.request(ControlCommand.TestRunCommand, [nextTabId]);
    await sleep(500);
    const resB = await client.request(ControlCommand.TestCreateFlashcard, [2]);
    console.log(`[test] create card B on tab2 page2: ${JSON.stringify(resB)}`);
    assert(resB[0] === 1, `TestCreateFlashcard tab2 page2 failed: ${JSON.stringify(resB)}`);
    await sleep(500);

    // Switch back to tab 1 — card A is here, user will read this card
    await client.request(ControlCommand.TestRunCommand, [prevTabId]);
    await sleep(500);

    // --- Enable cross-doc session via filter dialog UI automation ---
    let frameHwnd: number | null = null;
    for (let i = 0; i < 50; i++) {
      frameHwnd = findWindowByClass("SUMATRA_PDF_FRAME");
      if (frameHwnd) break;
      await sleep(200);
    }
    assert(frameHwnd !== null, "Could not find Sumatra frame window");

    postMessage(frameHwnd, WM_COMMAND, fcFilterId, 0);

    let dlgHwnd: number | null = null;
    for (let i = 0; i < 50; i++) {
      dlgHwnd = findWindowByClass("TUMATRA_FLASHCARD_FILTER");
      if (dlgHwnd) break;
      await sleep(200);
    }
    assert(dlgHwnd !== null, "Filter dialog did not appear");

    // Click inside rcCrossDoc region (Session study toggle).
    const cx = 100;
    const cy = 30;
    const lParam = (cy << 16) | (cx & 0xffff);
    postMessage(dlgHwnd, WM_LBUTTONDOWN, MK_LBUTTON, lParam);
    await sleep(300);

    postMessage(dlgHwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    await sleep(500);

    // Start study mode (crossDocSession is ON -> study order spans both tabs)
    // studyOrder[0] = card A (tab 1) -> current tab stays on tab 1
    // studyOrder[1] = card B (tab 2) -> prewarmer bg-scrolls tab 2
    await client.request(ControlCommand.TestRunCommand, [fcStudyId]);
    // Wait for cross-doc study scope to be active. BuildFilteredStudyOrder logs
    // "scope=global-session" when it rebuilds the study order, which only
    // happens after study mode is running with crossDocSession=ON. Poll
    // boundedly instead of a fixed sleep so the test is not flaky under load.
    const studyLines = await pollLogFor(logPath, (l) => l.includes("scope=global-session"), 250, 30000);
    if (studyLines.length === 0) {
      throw new Error(
        "Study mode did not start: no 'scope=global-session' log line. " +
          "Cross-doc session scope is not active, so prewarm cannot bg-scroll.",
      );
    }

    // --- R1/R2/R7: assert bg-scroll target was queued AND applied ---
    // Poll boundedly for the bg-scroll "applied=1" log line: the prewarm worker
    // is asynchronous, so a fixed sleep is too short under load (flaky test).
    // Poll every 250 ms up to 20 s. Keep the rule "budget=0 or no prewarm
    // activity => FAIL, never skip" (gate SKIP=FAIL rule depends on it).
    const pollInterval = 250;
    const pollTimeout = 20000;
    let bgScrollLines: string[] = [];
    let appliedLines: string[] = [];
    let prewarmActive = false;
    const deadline = Date.now() + pollTimeout;
    while (Date.now() < deadline) {
      const lines = readLogLines(logPath);
      bgScrollLines = lines.filter((l) => l.includes("prewarm bg-scroll"));
      appliedLines = lines.filter((l) => l.includes("prewarm bg-scroll") && l.includes("applied=1"));
      prewarmActive = lines.some((l) => l.includes("[fc][perf] prewarm epoch=") && !l.includes("n=0"));
      if (appliedLines.length > 0) break;
      await sleep(pollInterval);
    }
    console.log(`[log] bg-scroll lines: ${JSON.stringify(bgScrollLines)}`);

    // Under -for-testing FlashcardPrewarmBudget() always returns >= 1
    // (Commands_Flashcard.cpp: FlashcardPrewarmBudget skips the memory-pressure
    // / ewma>400 / tier-cap degrades), so the prewarm is guaranteed active and
    // this test proves the feature instead of passing vacuously. budget=0 can
    // still only happen outside -for-testing, where we keep the loud failure.
    if (!prewarmActive) {
      throw new Error(
        `Prewarm not active under -for-testing (budget should always be >= 1). ` +
          `bg-scroll lines: ${JSON.stringify(bgScrollLines)}`,
      );
    }
    assert(
      appliedLines.length > 0,
      `Expected bg-scroll applied=1 when prewarm active (timed out after ${pollTimeout / 1000}s). Got: ${JSON.stringify(bgScrollLines)}`,
    );

    // --- R3: current tab's view did not move while the user reads it ---
    // Study start itself navigates to card A (may scroll), so measure page
    // AFTER study start settles, then verify it stays stable across bg-scroll ticks.
    await sleep(500);
    {
      const res1 = await client.request(ControlCommand.TestGetPageNo);
      const page1 = res1[0] as number;
      await sleep(500);
      const res2 = await client.request(ControlCommand.TestGetPageNo);
      const page2 = res2[0] as number;
      assert(page1 === page2, `Current tab page changed from ${page1} to ${page2} during prewarm (R3 violation)`);
    }

    // Advance to next card (cross-tab: should switch to tab 2 with card B)
    await client.request(ControlCommand.TestRunCommand, [fcNextId]);
    await sleep(1000);

    {
      const res = await client.request(ControlCommand.TestGetPageNo);
      const pageAfterNext = res[0] as number;
      console.log(`[log] page after next-card advance: ${pageAfterNext}`);
      assert(pageAfterNext >= 1 && pageAfterNext <= 10, `Unexpected page after next-card advance: ${pageAfterNext}`);
    }

    console.log("✅ ad-hoc-fc-prewarm-cross-tab: pass");
  } finally {
    if (client) {
      try {
        await client.request(ControlCommand.Quit);
      } catch {
        /* ignore */
      }
      client.close();
    }
    proc.kill();
    await proc.exited;
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
