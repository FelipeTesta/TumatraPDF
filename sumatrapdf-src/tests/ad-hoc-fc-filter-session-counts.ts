// Ad-hoc: the flashcard Filter dialog must show the REAL card count of every
// open tab — including a tab whose cards were never loaded (cardsLoaded=false)
// — at dialog open AND after the "Session study" switch is toggled.
// FAILS on old code (the state dump has no cards<i>= lines / count is 0),
// PASSES after the count-only annotation scan fix.
// Functional only — no screenshots, no theme verification.
import { ControlCommand, withControlledSumatra } from "../cmd/control.ts";
import { EXE, runStandalone, cmdId, tmpPath } from "./util.ts";
import { enumWindows, getClassName, postMessage, VK_ESCAPE, WM_KEYDOWN } from "./winapi.ts";
import * as fs from "node:fs";
import * as path from "node:path";

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function assert(cond: boolean, msg: string): void {
  if (!cond) throw new Error(`ASSERT: ${msg}`);
}

export async function testit(): Promise<void> {
  const fixturePdf = path.resolve(path.join("ext", "a-zlib", "zlib.3.pdf"));
  if (!fs.existsSync(fixturePdf)) {
    throw new Error(`Fixture not found: ${fixturePdf}`);
  }
  const pdf1 = tmpPath(`fc-counts-1-${process.pid}.pdf`);
  const pdf2 = tmpPath(`fc-counts-2-${process.pid}.pdf`);
  fs.copyFileSync(fixturePdf, pdf1);
  fs.copyFileSync(fixturePdf, pdf2);

  // Seed pdf2 with ONE flashcard annotation ON DISK (separate app run, isolated
  // appdata via withControlledSumatra's isolate:true). In the probe run below
  // tab2 is never visited, so its cards stay unloaded (cardsLoaded=false) and
  // the dialog must count them from the annotations.
  await withControlledSumatra(
    EXE,
    async (client) => {
      for (let i = 0; i < 60; i++) {
        const pageRes = await client.request(ControlCommand.TestGetPageNo);
        if ((pageRes[0] as number) > 0) break;
        await sleep(500);
      }
      await sleep(1000);
      const res = await client.request(ControlCommand.TestCreateFlashcard, [1]);
      assert(res[0] === 1, `seed TestCreateFlashcard failed: ${JSON.stringify(res)}`);
      await sleep(500);
      const saveRes = await client.request(ControlCommand.TestRunCommand, [cmdId("CmdSaveAnnotations")]);
      await sleep(1000);
      console.log("seed save:", JSON.stringify(saveRes));
    },
    [pdf2],
  );

  await withControlledSumatra(
    EXE,
    async (client) => {
      for (let i = 0; i < 60; i++) {
        const pageRes = await client.request(ControlCommand.TestGetPageNo);
        if ((pageRes[0] as number) > 0) break;
        await sleep(500);
      }
      await sleep(1000);

      // Turn on flashcard mode + study so the study order is built (the docs
      // probe does the same before driving the dialog).
      await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardToggle")]);
      await sleep(1000);
      await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardStudy")]);
      await sleep(1000);

      // Tab1 (pdf1) gets NO card: its real count is 0 (pristine fixture copy).
      // Tab2 (pdf2) carries the seeded annotation on disk and is never visited,
      // so its cards stay unloaded (cardsLoaded=false) — the dialog must count
      // them from the annotations.
      const openRes = await client.request(ControlCommand.TestFlashcardFilterOpen, []);
      assert(openRes[0] === 0, `TestFlashcardFilterOpen failed: ${JSON.stringify(openRes)}`);

      let stateLines: string[] = [];
      for (let attempt = 0; attempt < 50; attempt++) {
        const st = await client.request(ControlCommand.TestFlashcardFilterGetState, []);
        stateLines = st[0] as unknown[] as string[];
        if (stateLines.some((l: string) => l.startsWith("docCount="))) break;
        await sleep(200);
      }
      console.log("dialog state (open):", stateLines.join(" | "));
      const docCountLine = stateLines.find((l: string) => l.startsWith("docCount="));
      assert(
        !!docCountLine && docCountLine.includes("docCount=2"),
        `expected docCount=2, got: ${JSON.stringify(docCountLine)}`,
      );

      // G1: real per-doc counts at dialog OPEN. cards0 = pdf1 (no cards) = 0;
      // cards1 = pdf2 (never loaded) must come from the annotation scan (> 0).
      const cards0 = stateLines.find((l: string) => l.startsWith("cards0="));
      const cards1 = stateLines.find((l: string) => l.startsWith("cards1="));
      assert(!!cards0 && cards0 === "cards0=0", `expected cards0=0 (empty doc), got: ${JSON.stringify(cards0)}`);
      assert(
        !!cards1 && Number(cards1.slice("cards1=".length)) >= 1,
        `expected cards1>=1 (count-only scan of the unloaded tab), got: ${JSON.stringify(cards1)}`,
      );

      // G2: Session study switch ON -> counts refreshed, "switch wins" intact
      const onRes = await client.request(ControlCommand.TestFlashcardFilterSetSessionStudy, [1]);
      assert(onRes[0] === 1, `TestFlashcardFilterSetSessionStudy(1) failed`);
      await sleep(500);
      const st2 = await client.request(ControlCommand.TestFlashcardFilterGetState, []);
      const lines2 = st2[0] as unknown[] as string[];
      console.log("dialog state (switch ON):", lines2.join(" | "));
      const switchLine = lines2.find((l: string) => l.startsWith("switch="));
      assert(!!switchLine && switchLine.includes("switch=1"), `expected switch=1, got: ${JSON.stringify(switchLine)}`);
      const cards1b = lines2.find((l: string) => l.startsWith("cards1="));
      assert(
        !!cards1b && Number(cards1b.slice("cards1=".length)) >= 1,
        `expected cards1>=1 after the toggle refresh, got: ${JSON.stringify(cards1b)}`,
      );
      const orderOn = await client.request(ControlCommand.TestFlashcardFilterDumpOrder, []);
      const pathsOn = (orderOn[0] as unknown[]).map((e) => (e as unknown[])[0]) as string[];
      assert(
        pathsOn.includes(pdf2),
        `switch ON must study the seeded doc (pdf2 has cards), got: ${JSON.stringify(orderOn)}`,
      );

      // Discard unsaved annotations (pdf1's new card) so Quit never blocks on
      // the modal "Unsaved changes" dialog (flashcards are annotations).
      try {
        await client.request(ControlCommand.TestRunCommand, [cmdId("CmdDiscardChanges")]);
        await sleep(500);
      } catch {
        /* CmdDiscardChanges may not exist in every build; ignore */
      }

      // Close the modal filter dialog before Quit (find by class, ESC to close)
      let dlgHwnd: number | null = null;
      for (let i = 0; i < 50; i++) {
        enumWindows((h) => {
          if (getClassName(h) === "TUMATRA_FLASHCARD_FILTER") {
            dlgHwnd = h;
            return false;
          }
          return true;
        });
        if (dlgHwnd) break;
        await sleep(200);
      }
      if (dlgHwnd) {
        postMessage(dlgHwnd, WM_KEYDOWN, VK_ESCAPE, 0);
        await sleep(500);
      }

      console.log("✅ ad-hoc-fc-filter-session-counts: pass");
    },
    [pdf1, pdf2],
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}
