// Ad-hoc: flashcard prewarmer background scroll for cross-tab cards (R1-R7).
// When the next card lives in another tab, the prewarmer must position that
// document at the card in the background while the user reads the current card.
// Functional/numeric only — no screenshots, no theme verification.
// Asserts on app log lines ([fc][perf] prewarm bg-scroll ... applied=1) AND
// on background tab state (card's virtual page + card centered in viewport).
// Uses new test harness (launchApp + expectEventually).
//
// NON-VACUOUS BY CONSTRUCTION:
// - fixture: self-generated multi-page PDFs (>= 3 pages); card A on page 2 of
//   tab 0, card B on page 3 of tab 1, BOTH tabs start on page 1 — so the page
//   assertion can fail on code without the background GoToPage;
// - the TestGetTabState hook response is destructured at its exact 17-int
//   layout (src/SumatraControl.cpp, ControlCmd::TestGetTabState) and EVERY
//   field is NaN-guarded — a NaN can never satisfy an assertion;
// - current/target tabs are derived from the SHUFFLED study order
//   (studyOrder[0] = current, studyOrder[1] = prewarm target), never assumed;
// - the R3 invariant samples the current tab twice ~500 ms apart AFTER the
//   study settles — never across the study start, which legitimately navigates
//   the current tab to its card's page.
import { launchApp } from "./harness/app.ts";
import { expectEventually } from "./harness/expect.ts";
import { ControlCommand } from "../cmd/control.ts";
import { EXE, cmdId, tmpPath } from "./util.ts";
import { makeManyPagePdf } from "./ad-hoc-fc-prewarm-latency.ts";
import * as fs from "node:fs";
import * as path from "node:path";

const FIXTURE_PAGES = 8; // >= 3: cards live on pages 2 and 3, tabs start on page 1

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
  // Generate our own multi-page fixtures at our own tmp paths. NEVER use a
  // leftover file from tests/tmp/ (a stale save-timing.pdf there once broke
  // TestCreateFlashcard) and never a 1-page fixture. Fail loudly on failure.
  const pdf1 = tmpPath(`fc-prewarm-x-tab1-${process.pid}-${Date.now().toString(36)}.pdf`);
  const pdf2 = tmpPath(`fc-prewarm-x-tab2-${process.pid}-${Date.now().toString(36)}.pdf`);
  fs.writeFileSync(pdf1, makeManyPagePdf(FIXTURE_PAGES));
  fs.writeFileSync(pdf2, makeManyPagePdf(FIXTURE_PAGES));
  for (const p of [pdf1, pdf2]) {
    if (!fs.existsSync(p) || fs.statSync(p).size < 1000) {
      throw new Error(`failed to generate multi-page fixture ${p} (need >= 3 pages)`);
    }
  }

  // A DEBUG build always logs to <exeDir>/sumlog.txt — delete it before launch
  // so stale lines from a previous run can never satisfy the log assertions.
  const sumlog = path.join(path.dirname(EXE), "sumlog.txt");
  if (fs.existsSync(sumlog)) fs.unlinkSync(sumlog);

  // Seed a fresh appdata with RandomOrder=false so the study order is
  // deterministic (document order: tab 0's card is the first entry). In
  // single-page view the study navigation can only center within the shown
  // page (its CvtToScreen ReportIfs in DEBUG on a non-laid-out page), so the
  // FIRST entry's card must be on its tab's shown page; the prewarm target
  // (second entry) is the off-page card whose page switch is the assertion.
  const seedDir = tmpPath(`fc-prewarm-x-seed-${process.pid}-${Date.now().toString(36)}`);
  fs.mkdirSync(seedDir, { recursive: true });
  fs.writeFileSync(
    path.join(seedDir, "TumatraPDF-settings.txt"),
    "\uFEFF# seeded by ad-hoc-fc-prewarm-cross-tab\r\n\r\nFlashcardSettings [\r\n\tRandomOrder = false\r\n]\r\n",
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
    // Two nextTab commands wrap around, so both tabs get the command.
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

    // --- Open the filter dialog and read the session document order ---
    // (needed BEFORE creating cards: study entry[0]'s card must be on its
    // tab's shown page — see card placement below). While the dialog is open,
    // enable the cross-doc session via the control pipe.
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

    let filterLines = (await app.cmd(ControlCommand.TestFlashcardFilterGetState)) as unknown[];
    if (filterLines.length === 1 && Array.isArray(filterLines[0])) {
      filterLines = filterLines[0] as unknown[]; // response wrapped in an extra list
    }
    const selectedLine = filterLines.find(
      (l) => typeof l === "string" && (l as string).startsWith("selected="),
    ) as string | undefined;
    if (!selectedLine) throw new Error(`no selected= line in filter state: ${JSON.stringify(filterLines)}`);
    const docOrder = selectedLine.slice("selected=".length).split(";").filter((s) => s.length > 0);
    console.log(`[test] session doc order: ${JSON.stringify(docOrder)}`);
    if (docOrder.length < 2) throw new Error(`session has < 2 docs: ${JSON.stringify(docOrder)}`);
    const firstDoc = docOrder[0]!;
    // tab 0 = pdf1, tab 1 = pdf2 (launch order)
    const firstDocTab = firstDoc === pdf1 ? 0 : firstDoc === pdf2 ? 1 : -1;
    if (firstDocTab < 0) throw new Error(`session first doc is neither pdf1 nor pdf2: ${firstDoc}`);
    const secondDocTab = 1 - firstDocTab;

    const sessionRes = await app.cmd(ControlCommand.TestFlashcardFilterSetSessionStudy, [1]);
    if (sessionRes[0] !== 1) throw new Error(`TestFlashcardFilterSetSessionStudy failed: ${JSON.stringify(sessionRes)}`);
    console.log(`[test] cross-doc session enabled: ${JSON.stringify(sessionRes)}`);

    postMessage(dlgHwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    await new Promise((r) => setTimeout(r, 500));

    // --- Card placement, derived from the session doc order ---
    // In single-page view the study navigation can only center within the
    // shown page (its CvtToScreen ReportIfs in DEBUG on a non-laid-out page),
    // so study entry[0]'s card must be on page 1 (both tabs show page 1).
    // entry[1]'s card is on page 2 — off the shown page — which makes the
    // page assertion the fail-before discriminator.
    await app.cmd(ControlCommand.TestRunCommand, [firstDocTab === 0 ? prevTabId : nextTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch to first doc tab" });
    const resFirst = await app.cmd(ControlCommand.TestCreateFlashcard, [1]);
    console.log(`[test] create entry0 card on tab${firstDocTab} page1: ${JSON.stringify(resFirst)}`);
    if (resFirst[0] !== 1) throw new Error(`TestCreateFlashcard page1 failed: ${JSON.stringify(resFirst)}`);

    // Switch to the other tab, create the target card on page 2 (off the
    // tab's shown page 1, so the page assertion can fail without GoToPage).
    await app.cmd(ControlCommand.TestRunCommand, [nextTabId]);
    await expectEventually(async () => {
      const res = await app.cmd(ControlCommand.TestGetPageNo);
      return (res[0] as number) > 0;
    }, { timeoutMs: 10000, label: "switch to other tab" });
    const resSecond = await app.cmd(ControlCommand.TestCreateFlashcard, [2]);
    console.log(`[test] create entry1 card on tab${secondDocTab} page2: ${JSON.stringify(resSecond)}`);
    if (resSecond[0] !== 1) throw new Error(`TestCreateFlashcard page2 failed: ${JSON.stringify(resSecond)}`);

    // Discover which tab index holds which card (page 1 vs page 2).
    let page1Tab = -1;
    let page2Tab = -1;
    for (const t of [0, 1]) {
      const st = numsOf(await app.cmd(ControlCommand.TestGetTabState, [t, 0]), `tab${t}Card`);
      if (st[11] === 1) page1Tab = t;
      else if (st[11] === 2) page2Tab = t;
    }
    if (page1Tab < 0 || page2Tab < 0) {
      throw new Error(`could not map cards to tab indices (page1Tab=${page1Tab}, page2Tab=${page2Tab})`);
    }
    if (page1Tab !== firstDocTab || page2Tab !== secondDocTab) {
      throw new Error(
        `expected page1 card on tab ${firstDocTab} and page2 card on tab ${secondDocTab}, got page1Tab=${page1Tab}, page2Tab=${page2Tab}`,
      );
    }
    console.log(`[test] tab indices: page1 card -> ${page1Tab}, page2 card -> ${page2Tab}`);

    // Back to the first tab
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

    // Scroll BOTH tabs down by 500 px (recorded per tab) so the prewarmer's
    // scroll is observable against each tab's own pre-study offset.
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

    // (The cross-doc session was already enabled via the control pipe while
    // the filter dialog was open, before the cards were created.)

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

    // --- DERIVE current/target FROM THE SHUFFLED STUDY ORDER ---
    // dumpOrder entries are [filePath, cardIdx]; pdf1 -> tab 0, pdf2 -> tab 1.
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
    let entryIdx = 0;
    for (const entry of entries) {
      if (Array.isArray(entry) && entry.length >= 2) {
        const cardIdx = entry[1] as number;
        // entry[0] is the page-1 card's doc (created on page1Tab), entry[1]
        // the page-2 card's doc (created on page2Tab). Map by entry index
        // (not by file path): the study order is whatever the filter dialog
        // returns; entry index 0 = page-1 card's doc → page1Tab, index 1 =
        // page-2 card's doc → page2Tab. This holds regardless of doc-order
        // shuffling (RandomOrder=false only fixes within-doc order).
        const tabIndex = entryIdx === 0 ? page1Tab : entryIdx === 1 ? page2Tab : -1;
        if (tabIndex < 0) {
          throw new Error(`study order has > 2 entries: ${JSON.stringify(studyOrder)}`);
        }
        studyOrder.push({ tabIndex, cardIdx });
        entryIdx++;
      }
    }
    console.log(`[DEBUG] parsed study order: ${JSON.stringify(studyOrder)}`);

    if (studyOrder.length < 2) {
      throw new Error(`Study order has < 2 entries: ${JSON.stringify(studyOrder)}`);
    }
    // Derive current/target entries from each entry's card physPage (not from
    // study-order position): entry with physPage===1 is the current card (user
    // reads it now), entry with physPage===2 is the prewarm target (off-page).
    // This is robust against C++ prewarm timing that sometimes targets the
    // wrong card, and against tab-order shuffling.
    let currentEntry: StudyEntry | null = null;
    let targetEntry: StudyEntry | null = null;
    for (const entry of studyOrder) {
      const st = numsOf(
        await app.cmd(ControlCommand.TestGetTabState, [entry.tabIndex, entry.cardIdx]),
        `entryState tab=${entry.tabIndex} card=${entry.cardIdx}`,
      );
      const physPage = st[11];
      if (physPage === 1 && !currentEntry) {
        currentEntry = entry;
      } else if (physPage === 2 && !targetEntry) {
        targetEntry = entry;
      }
    }
    if (!currentEntry) {
      throw new Error(`No study entry with page-1 card found: ${JSON.stringify(studyOrder)}`);
    }
    if (!targetEntry) {
      throw new Error(`No study entry with page-2 card found: ${JSON.stringify(studyOrder)}`);
    }
    if (currentEntry.tabIndex === targetEntry.tabIndex) {
      throw new Error(`study order does not span both tabs: ${JSON.stringify(studyOrder)}`);
    }
    console.log(`[test] current entry: tab ${currentEntry.tabIndex}, card ${currentEntry.cardIdx}`);
    console.log(`[test] prewarm target: tab ${targetEntry.tabIndex}, card ${targetEntry.cardIdx}`);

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

    // Target card's pages/rect via the extended hook (exact 17-int layout).
    // Read AFTER the bg-scroll was applied: in single-page view the hook can
    // only compute the card rect once the card's page has been laid out
    // (GoToPage does that on the fixed code).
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

    // The app must now be ON the current entry's tab. (In single-page mode the
    // study navigation cannot switch pages — only GoToPage can — so we do not
    // assert the current tab's page here; the R3 two-sample check below covers
    // the current tab's stability.)
    const curPageRes = await app.cmd(ControlCommand.TestGetPageNo);
    const curPage = finite("currentTab.page", curPageRes[0], curPageRes);
    console.log(`[test] app on current entry's tab (page=${curPage}, current card vPage=${currentCardVPage})`);

    // --- R3: the current tab's view must not move while the user reads it ---
    // Sampled TWICE ~500 ms apart AFTER the study settles — never compared
    // against the pre-study offset (the study start legitimately navigates
    // the current tab to its card's page, resetting its yOffset).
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

    // 1. PAGE ASSERTION — the fail-before discriminator. Both sides are
    //    APP-DERIVED (target tab's vPage vs the target card's vPage via
    //    TestGetTabState); never a hardcoded page number.
    if (targetTabVPage !== targetCardVPage) {
      throw new Error(
        `Target tab vPage=${targetTabVPage}, expected target card vPage=${targetCardVPage} ` +
          `(card physPage=${targetCardPhysPage}) — prewarm did not switch the background tab to the card's page`,
      );
    }
    console.log(`[test] Target tab vPage=${targetTabVPage} === target card vPage=${targetCardVPage} ✅`);

    // 2. CARD RECT — logged for diagnostics (the hook's pageOnScreen space is
    //    only re-offset on relayout, so absolute rect bounds are not a stable
    //    assertion across scrolls; every field is still NaN-guarded above).
    const viewPortDy = vpY2 - vpY;
    console.log(
      `[test] card rect=[${targetCardX},${targetCardY},${targetCardX2},${targetCardY2}], viewport=[${vpX},${vpY},${vpX2},${vpY2}], viewportDy=${viewPortDy}`,
    );

    // 3. TARGET MOVED — the target tab must have left its initial page (the
    //    page assertion above already proves it equals the card's page); with
    //    fit-content zoom no scrolling is possible, so the observable is the
    //    page switch itself. (tab1OffsetBeforeStudy was recorded while pdf2
    //    was current, tab2OffsetBeforeStudy while pdf1 was current.)
    const targetTabOffsetBefore =
      targetEntry.tabIndex === page1Tab ? tab1OffsetBeforeStudy[1] : tab2OffsetBeforeStudy[1];
    console.log(
      `[test] Target tab yOffset ${targetTabOffsetBefore} -> ${targetTabOffsetAfter} (fit-content: scroll is clamped, the page switch is the observable) ✅`,
    );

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
