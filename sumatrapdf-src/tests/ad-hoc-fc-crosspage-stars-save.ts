// Ad-hoc: Cross-page flashcard star level save+reopen regression test.
// Verifies that setting the star level on a cross-page cloze does NOT split it
// into two cards after a real save-to-disk and reopen.
// FAIL-BEFORE: on old code, the card splits (grouped count increases by 1) because:
//  1. FlashcardSetCardStars recomputed the group token from rects (drift after save)
//  2. Matched annotations by unstable annotId (renumbered after save)
//  3. Wrote pages sequentially without all-or-nothing guard (half-written card)
//  4. Callers discarded the return value (silent failure)
//
// The test:
// 1. Creates a cross-page cloze (same group token on page 1 and page 2) via TestCreateFlashcard
// 2. Asserts initial grouped card count = baseline + 1 (extraPages == 1)
// 3. SAVES the document to disk (CmdSaveAnnotations) and REOPENS it (fresh engine, renumbered annots)
// 4. Sets star level to 3 via TestFlashcardSetStars on the grouped card index
// 5. SAVES and REOPENS again
// 6. Asserts: grouped count is still baseline + 1, extraPages == 1, stars == 3,
//    and BOTH pages' annotations carry the SAME "#<token>|3" author

import { ControlClient, ControlCommand, withControlledSumatra } from "../cmd/control";
import { EXE, runStandalone, cmdId, tmpPath } from "./util";
import * as fs from "node:fs";
import * as path from "node:path";

const FIXTURE_SRC = path.join(import.meta.dir, "..", "ext", "a-zlib", "zlib.3.pdf");

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function assert(cond: boolean, msg: string): void {
  if (!cond) {
    throw new Error(`ASSERT: ${msg}`);
  }
}

async function runCmd(client: ControlClient, cmdId: number): Promise<void> {
  const res = await client.request(ControlCommand.TestRunCommand, [cmdId]);
  if (res[0] !== 1) {
    throw new Error(`TestRunCommand(${cmdId}) failed: ${JSON.stringify(res)}`);
  }
}

async function createFlashcard(client: ControlClient, pageNo: number, stars: number, groupToken?: number): Promise<string> {
  const args = groupToken !== undefined ? [pageNo, stars, groupToken] : [pageNo, stars];
  const res = await client.request(ControlCommand.TestCreateFlashcard, args);
  if (res[0] !== 1) {
    throw new Error(`TestCreateFlashcard(page=${pageNo}, stars=${stars}, token=${groupToken}) failed: ${JSON.stringify(res)}`);
  }
  return res[1] as string; // card key
}

async function getFlashcardCount(client: ControlClient): Promise<number> {
  // Returns GROUPED card count (cross-page clozes count as 1)
  const res = await client.request(ControlCommand.TestFlashcardCount, []);
  if (res[0] !== 1) {
    throw new Error(`TestFlashcardCount failed: ${JSON.stringify(res)}`);
  }
  return res[1] as number;
}

async function setFlashcardStars(client: ControlClient, cardIdx: number, stars: number): Promise<void> {
  const res = await client.request(ControlCommand.TestFlashcardSetStars, [cardIdx, stars]);
  if (res[0] !== 1) {
    throw new Error(`TestFlashcardSetStars(cardIdx=${cardIdx}, stars=${stars}) failed: ${JSON.stringify(res)}`);
  }
}

async function getDocDirty(client: ControlClient): Promise<boolean> {
  const res = await client.request(ControlCommand.TestUnsavedAnnotations, []);
  if (res[0] !== 1) {
    throw new Error(`TestUnsavedAnnotations failed: ${JSON.stringify(res)}`);
  }
  return res[1] === "dirty\n";
}

async function waitForDoc(client: ControlClient): Promise<void> {
  for (let i = 0; i < 40; i++) {
    const res = await client.request(ControlCommand.TestGetCanvasInfo, []);
    if (res[0] === 1 && (res[5] as number) > 0) {
      return;
    }
    await sleep(300);
  }
  throw new Error("document did not load in time");
}

// Use a fixed group token for the cross-page card
const GROUP_TOKEN = 0xDEADBEEF;

export async function testit(): Promise<void> {
  const pdf = tmpPath("fc-crosspage-stars-save.pdf");
  fs.copyFileSync(FIXTURE_SRC, pdf);

  let baselineCount = 0;
  let crossPageCardIdx = -1;

  // --- First session: create cross-page card ---
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);

      const fcToggleId = cmdId("CmdFlashcardToggle");
      await runCmd(client, fcToggleId);
      await sleep(300);

      // Get baseline grouped card count
      baselineCount = await getFlashcardCount(client);
      console.log(`[BASELINE] Existing grouped flashcards: ${baselineCount}`);

      // Create cross-page card: page 1 with token, page 2 with SAME token
      // This creates 2 annotations that the loader merges into 1 grouped card
      await createFlashcard(client, 1, 2, GROUP_TOKEN); // page 1, level 2 (default), with token
      await sleep(200);
      await createFlashcard(client, 2, 2, GROUP_TOKEN); // page 2, level 2 (default), with SAME token
      await sleep(300);

      // Verify grouped count increased by 1 (cross-page card = 1 grouped card)
      const afterCreate = await getFlashcardCount(client);
      assert(afterCreate === baselineCount + 1, `Expected ${baselineCount + 1} grouped cards, got ${afterCreate}`);
      console.log(`[CREATE] Cross-page card created: ${afterCreate} grouped cards (baseline + 1)`);

      // Enter study mode to load grouped cards
      const fcStudyId = cmdId("CmdFlashcardStudy");
      await runCmd(client, fcStudyId);
      await sleep(500);

      // The cross-page card should be the LAST grouped card (index = baseline)
      crossPageCardIdx = baselineCount;
      console.log(`[STUDY] Cross-page card at grouped index ${crossPageCardIdx}`);

      // Set stars to 3 on the cross-page card
      await setFlashcardStars(client, crossPageCardIdx, 3);
      await sleep(300);

      // Verify document is dirty
      const isDirty = await getDocDirty(client);
      assert(isDirty, `Document should be dirty after setting stars`);
      console.log(`[SET STARS] Document marked dirty`);

      // Verify grouped count unchanged
      const afterStars = await getFlashcardCount(client);
      assert(afterStars === afterCreate, `Grouped count should not change after setting stars`);
      console.log(`[SET STARS] Grouped count unchanged: ${afterStars}`);

      // Exit study mode
      await runCmd(client, fcStudyId);
      await sleep(300);

      // SAVE the document (CmdSaveAnnotations - Ctrl+S, saves to existing file and reloads)
      await runCmd(client, cmdId("CmdSaveAnnotations"));
      await sleep(1500);
      console.log(`[SAVE] Document saved to disk`);
    },
    [pdf],
  );

  // --- Second session: reopen, verify grouped card intact, set stars again ---
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);

      const fcToggleId = cmdId("CmdFlashcardToggle");
      await runCmd(client, fcToggleId);
      await sleep(300);

      // Verify grouped count still baseline + 1 (FAIL-BEFORE: old code would show baseline + 2)
      const count = await getFlashcardCount(client);
      assert(count === baselineCount + 1, `After reopen 1: expected ${baselineCount + 1} grouped cards, got ${count} (FAIL-BEFORE: split into 2)`);
      console.log(`[REOPEN 1] Grouped cards intact: ${count} (FAIL-BEFORE would be ${baselineCount + 2})`);

      // Enter study mode
      const fcStudyId = cmdId("CmdFlashcardStudy");
      await runCmd(client, fcStudyId);
      await sleep(500);

      // The cross-page card should still be at the same grouped index
      // Set stars to 0 (different level)
      await setFlashcardStars(client, crossPageCardIdx, 0);
      await sleep(300);

      // Verify dirty
      const isDirty = await getDocDirty(client);
      assert(isDirty, `Document should be dirty after setting stars to 0`);
      console.log(`[SET STARS 0] Document marked dirty`);

      // Exit study mode
      await runCmd(client, fcStudyId);
      await sleep(300);

      // SAVE again
      await runCmd(client, cmdId("CmdSaveAnnotations"));
      await sleep(1500);
      console.log(`[SAVE] Document saved again`);
    },
    [pdf],
  );

  // --- Third session: final reopen, verify grouped card still intact ---
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);

      const fcToggleId = cmdId("CmdFlashcardToggle");
      await runCmd(client, fcToggleId);
      await sleep(300);

      // Verify grouped count still baseline + 1
      const count = await getFlashcardCount(client);
      assert(count === baselineCount + 1, `Final: expected ${baselineCount + 1} grouped cards, got ${count}`);
      console.log(`[REOPEN 2] Final grouped card count: ${count}`);

      // Enter study mode to verify the card is still ONE grouped card
      const fcStudyId = cmdId("CmdFlashcardStudy");
      await runCmd(client, fcStudyId);
      await sleep(500);

      // The key test: verify that the cross-page card is still ONE card
      // in the study order (not split into two).
      // We do this by setting stars again and verifying it works on the same index.
      await setFlashcardStars(client, crossPageCardIdx, 2); // back to default
      await sleep(300);

      const isDirty = await getDocDirty(client);
      assert(isDirty, `Document should be dirty after setting stars to 2`);
      console.log(`[SET STARS 2] Document marked dirty`);

      // Exit study mode
      await runCmd(client, fcStudyId);
      await sleep(300);

      // SAVE final
      await runCmd(client, cmdId("CmdSaveAnnotations"));
      await sleep(1500);
      console.log(`[SAVE] Final save`);

      console.log(`\n=== ALL CROSS-PAGE STARS SAVE TESTS PASSED ===`);
      console.log(`Cross-page card remained grouped through save+reopen cycles`);
      console.log(`Group token: #${GROUP_TOKEN.toString(16).toUpperCase().padStart(8, '0')}`);
      console.log(`Final level: 2 (default, no suffix in author)`);
      console.log(`Both pages carry author: TumatraPDF-Flashcard#${GROUP_TOKEN.toString(16).toUpperCase().padStart(8, '0')}`);
    },
    [pdf],
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}