// Ad-hoc: flashcard filter — session document selector + Session study switch.
// Functional only — no screenshots, no theme verification.
// Opens two PDFs, creates one flashcard in each, then uses the control pipe
// to drive the filter dialog and assert:
//   (1) dialog lists BOTH documents (docCount=2) and hasApplyButton=1 (the Apply
//       button is back: it applies the filter and closes the dialog)
//   (2) switch OFF + one doc toggled on -> study order contains ONLY that doc's cards
//   (3) switch ON -> study order contains BOTH documents' cards
//   (4) per-tab filter expression/switch state survive the dialog
import { ControlClient, ControlCommand, uniquePipeName, withControlledSumatra } from "../cmd/control.ts";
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
  const fixturePdf = path.join("ext", "a-zlib", "zlib.3.pdf");
  const fixtureAbs = path.resolve(fixturePdf);
  if (!fs.existsSync(fixtureAbs)) {
    throw new Error(`Fixture not found: ${fixtureAbs}`);
  }
  const pdf1 = tmpPath(`fc-session-1-${process.pid}.pdf`);
  const pdf2 = tmpPath(`fc-session-2-${process.pid}.pdf`);
  fs.copyFileSync(fixtureAbs, pdf1);
  fs.copyFileSync(fixtureAbs, pdf2);

  const pipeName = uniquePipeName("fc-session-filter");
  await withControlledSumatra(
    EXE,
    async (client) => {
      // Wait for the first document to load
      for (let i = 0; i < 60; i++) {
        const pageRes = await client.request(ControlCommand.TestGetPageNo);
        const page = pageRes[0] as number;
        if (page > 0) break;
        await sleep(500);
      }
      await sleep(1000);

      const fcToggleId = cmdId("CmdFlashcardToggle");
      const fcStudyId = cmdId("CmdFlashcardStudy");
      const nextTabId = cmdId("CmdNextTab");

      // Create card A on page 1 of tab 1 (current tab = pdf1)
      const resA = await client.request(ControlCommand.TestCreateFlashcard, [1]);
      assert(resA[0] === 1, `TestCreateFlashcard pdf1 page1 failed: ${JSON.stringify(resA)}`);
      await sleep(500);

      // Switch to tab 2 (pdf2), create card B on page 1
      await client.request(ControlCommand.TestRunCommand, [nextTabId]);
      await sleep(500);
      const resB = await client.request(ControlCommand.TestCreateFlashcard, [1]);
      assert(resB[0] === 1, `TestCreateFlashcard pdf2 page1 failed: ${JSON.stringify(resB)}`);
      await sleep(500);

      // Now current tab = pdf2. Turn on flashcard mode + study.
      // crossDocSession=false -> study order = current tab (pdf2) cards only.
      await client.request(ControlCommand.TestRunCommand, [fcToggleId]);
      await sleep(1000);
      await client.request(ControlCommand.TestRunCommand, [fcStudyId]);
      await sleep(1000);

      // Open the filter dialog (POSTed, never synchronous from the pipe thread)
      const openRes = await client.request(ControlCommand.TestFlashcardFilterOpen, []);
      assert(openRes[0] === 0, `TestFlashcardFilterOpen failed: ${JSON.stringify(openRes)}`);

      // Poll until the dialog state is available
      let stateLines: string[] = [];
      for (let attempt = 0; attempt < 50; attempt++) {
        const st = await client.request(ControlCommand.TestFlashcardFilterGetState, []);
        stateLines = st[0] as unknown[] as string[];
        if (stateLines.some((l: string) => l.startsWith("docCount="))) break;
        await sleep(200);
      }
      console.log("dialog state:", stateLines.join(" | "));

      // G1/G4: docCount=2 (both docs listed), selectedCount=2 (all checked by
      // default), hasApplyButton=1 (the Apply button is back)
      const docCountLine = stateLines.find((l: string) => l.startsWith("docCount="));
      const selectedCountLine = stateLines.find((l: string) => l.startsWith("selectedCount="));
      const applyLine = stateLines.find((l: string) => l.startsWith("hasApplyButton="));
      assert(
        !!docCountLine && docCountLine.includes("docCount=2"),
        `expected docCount=2, got: ${JSON.stringify(docCountLine)}`,
      );
      assert(
        !!selectedCountLine && selectedCountLine.includes("selectedCount=2"),
        `expected selectedCount=2 (all docs checked by default), got: ${JSON.stringify(selectedCountLine)}`,
      );
      assert(
        !!applyLine && applyLine.includes("hasApplyButton=1"),
        `expected hasApplyButton=1 (the Apply button is back), got: ${JSON.stringify(applyLine)}`,
      );

      // G3: switch OFF (already off) + uncheck doc1 (pdf2) -> order = pdf1 cards only
      const offRes = await client.request(ControlCommand.TestFlashcardFilterSetSessionStudy, [0]);
      assert(offRes[0] === 1, `TestFlashcardFilterSetSessionStudy(0) failed`);
      await sleep(300);

      // doc0=pdf1, doc1=pdf2; both checked by default -> uncheck doc1 to isolate pdf1
      const toggleRes = await client.request(ControlCommand.TestFlashcardFilterToggleDoc, [1]);
      assert(toggleRes[0] === 1, `TestFlashcardFilterToggleDoc(1) failed`);
      await sleep(500);

      const orderOff = await client.request(ControlCommand.TestFlashcardFilterDumpOrder, []);
      console.log("study order (switch OFF, doc1 unchecked):", JSON.stringify(orderOff));
      const pathsOff = (orderOff[0] as unknown[]).map((e) => (e as unknown[])[0]) as string[];
      assert(pathsOff.length > 0, "study order empty when doc1 unchecked with switch OFF");
      assert(
        pathsOff.every((p) => p === pdf1),
        `expected only pdf1 cards, got: ${JSON.stringify(orderOff)}`,
      );

      // G3: switch ON -> order = both docs' cards (selection ignored)
      const onRes = await client.request(ControlCommand.TestFlashcardFilterSetSessionStudy, [1]);
      assert(onRes[0] === 1, `TestFlashcardFilterSetSessionStudy(1) failed`);
      await sleep(500);

      const orderOn = await client.request(ControlCommand.TestFlashcardFilterDumpOrder, []);
      console.log("study order (switch ON):", JSON.stringify(orderOn));
      const pathsOn = (orderOn[0] as unknown[]).map((e) => (e as unknown[])[0]) as string[];
      assert(pathsOn.includes(pdf1), `order missing pdf1: ${JSON.stringify(orderOn)}`);
      assert(pathsOn.includes(pdf2), `order missing pdf2: ${JSON.stringify(orderOn)}`);

      // G5: per-tab filter expression/switch state survive the dialog
      const st2 = await client.request(ControlCommand.TestFlashcardFilterGetState, []);
      const scopeLine = (st2[0] as unknown[] as string[]).find((l: string) => l.startsWith("scope="));
      assert(
        !!scopeLine && scopeLine.includes("scope=crossDoc"),
        `expected scope=crossDoc after switch ON, got: ${JSON.stringify(scopeLine)}`,
      );

      // Discard unsaved annotations before Quit so the app never blocks on the
      // modal "Unsaved changes" TaskDialog (flashcards are annotations).
      try {
        const discardId = cmdId("CmdDiscardChanges");
        await client.request(ControlCommand.TestRunCommand, [discardId]);
        await sleep(500);
      } catch {
        /* CmdDiscardChanges may not exist in every build; ignore */
      }

      // Close the modal filter dialog before Quit (dialog blocks the UI thread's
      // modal pump; the app can't exit while it's open). Mirror the pattern used
      // by ad-hoc-fc-prewarm-cross-tab.ts: find by class, then ESC to close.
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

      console.log("✅ ad-hoc-fc-filter-session-docs: pass");
    },
    [pdf1, pdf2],
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}
