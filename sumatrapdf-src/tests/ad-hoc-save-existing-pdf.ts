// Ad-hoc test for Save existing PDF command and test-mode auto-answer.
// Register ONLY in tests/before-release.ts (not tests/all.ts).
//
// Covers:
//  1. Save existing PDF command (CmdSaveAnnotations) - creates annotation, saves, reopens, verifies persisted
//  2. CmdDiscardChanges - verifies file on disk is unchanged
//  3. Test mode auto-answer (TUMATRAPDF_TEST_SAVE_CHOICE=discard) - no prompt blocks quit
//
// Design (G4 fix): the app is NEVER quit while it has pending changes relying on the
// save-prompt auto-answer race. After creating an annotation the state is SETTLED
// explicitly (CmdDiscardChanges or CmdSaveAnnotations) BEFORE quitting, so the quit path never
// shows a modal. Every proc exit is bounded; the app is KILLED if it does not exit.
// Run: bun tests/ad-hoc-save-existing-pdf.ts [--no-build]

import { mkdirSync, readFileSync, rmSync, writeFileSync, copyFileSync } from "node:fs";
import { join } from "node:path";
import { EXE, runStandalone, tmpPath, cmdId } from "./util.ts";
import { ControlClient, ControlCommand, uniquePipeName } from "../cmd/control.ts";
import { acquireTestRunLock, releaseTestRunLock } from "./harness/testlock.ts";

const PDF = join("ext", "a-zlib", "zlib.3.pdf");

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function fileBytes(path: string): Buffer {
  return readFileSync(path);
}

// Launch the app on a control pipe, wait for the doc to load, return client+proc.
async function openDoc(pdfPath: string, env?: Record<string, string>) {
  await acquireTestRunLock();
  const pipeName = uniquePipeName("save-test");
  const proc = Bun.spawn(
    [EXE, "-for-testing", "-dbg-control", pipeName, pdfPath],
    { stdout: "ignore", stderr: "pipe", env },
  );
  let client: ControlClient;
  try {
    client = await ControlClient.connect(pipeName, 30000);
  } catch (e) {
    proc.kill();
    await proc.exited;
    releaseTestRunLock();
    throw e;
  }
  // Wait for the document to load (bounded 30s)
  for (let i = 0; i < 60; i++) {
    const res = await client.request(ControlCommand.TestGetPageNo);
    const page = res[0] as number;
    if (page > 0) {
      return { client, proc };
    }
    await sleep(500);
  }
  throw new Error("document did not load in time");
}

// Create a text annotation via the real command (TC2 path). The point is DERIVED
// from the live canvas geometry (TestGetCanvasInfo): a hardcoded (100,100) is only
// valid for the DEFAULT layout - portable settings (out/dbg64/TumatraPDF-settings.txt)
// shift the canvas and put (100,100) off the page. Center of the FIRST shown page.
async function createAnnotation(client: ControlClient) {
  let point: [number, number] | null = null;
  for (let i = 0; i < 20 && !point; i++) {
    // Response: [ok, canvasX, canvasY, canvasW, canvasH, pageCount, x,y,w,h,pageNo ...]
    const info = (await client.request(ControlCommand.TestGetCanvasInfo)) as number[];
    if (info[0] === 1 && info[5] > 0 && info[8] > 0 && info[9] > 0) {
      point = [info[6] + Math.floor(info[8] / 2), info[7] + Math.floor(info[9] / 2)];
    } else {
      await sleep(500); // layout not settled yet (or error) - retry, bounded
    }
  }
  if (!point) {
    throw new Error("TestGetCanvasInfo never reported a shown page - cannot derive annotation point");
  }
  console.log(`Annotation point (page center): ${point[0]},${point[1]}`);
  const annotResult = await client.request(ControlCommand.TestCreateAnnotationAtPoint, [
    point[0],
    point[1],
    cmdId("CmdCreateAnnotText"),
  ]);
  console.log("Create annotation result:", annotResult);
  if (annotResult[0] !== 1) {
    throw new Error("Failed to create annotation: " + JSON.stringify(annotResult));
  }
  await sleep(1000); // let the annotation bookkeeping settle
}

// Graceful quit with a bounded exit wait; KILL if the app does not exit.
async function quitBounded(client: ControlClient, proc: Bun.Subprocess) {
  try {
    await client.quit();
  } catch {
    /* pipe may already be closed if the app exited */
  }
  const exited = await Promise.race([
    proc.exited,
    new Promise<"timeout">((resolve) => setTimeout(() => resolve("timeout"), 30000)),
  ]);
  if (exited === "timeout") {
    proc.kill();
    await proc.exited;
    throw new Error("SumatraPDF did not exit within 30s of Quit");
  }
  releaseTestRunLock();
}

export async function testit(): Promise<void> {
  const dir = tmpPath("ad-hoc-save-existing-pdf");
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(dir, { recursive: true });

  // Repo-relative fixture (cwd = sumatrapdf-src): a hardcoded absolute path
  // broke the copy in CI with ENOENT while passing on the dev machine.
  const pdfAbs = PDF;

  // =====================================================================
  // Phase 0: baseline open + quit (no changes) — must exit cleanly
  // =====================================================================
  console.log("Phase 0: baseline open + quit");
  {
    const testPdf = join(dir, "test0.pdf");
    copyFileSync(pdfAbs, testPdf);
    const { client, proc } = await openDoc(testPdf);
    await quitBounded(client, proc);
    console.log("Phase 0 passed (clean exit)");
  }

  // =====================================================================
  // Phase 0b: create annotation, settle with CmdDiscardChanges, quit.
  // File on disk must be unchanged (discard).
  // =====================================================================
  console.log("Phase 0b: create annotation, CmdDiscardChanges, quit");
  {
    const testPdf = join(dir, "test0b.pdf");
    copyFileSync(pdfAbs, testPdf);
    const before = fileBytes(testPdf);
    const { client, proc } = await openDoc(testPdf);
    await createAnnotation(client);
    // Settle explicitly: discard changes so the quit path shows no modal
    const discardRes = await client.request(ControlCommand.TestRunCommand, [cmdId("CmdDiscardChanges")]);
    console.log("Discard result:", discardRes);
    await sleep(1500);
    await quitBounded(client, proc);
    const after = fileBytes(testPdf);
    if (!before.equals(after)) {
      throw new Error(`Phase 0b: file changed after discard (size before=${before.length} after=${after.length})`);
    }
    console.log("Phase 0b passed (discard, file unchanged)");
  }

  // =====================================================================
  // Phase 1: create annotation, settle with CmdSaveAnnotations, quit, reopen, verify
  // the annotation persisted (file grew via incremental save).
  // =====================================================================
  console.log("Phase 1: create annotation, CmdSaveAnnotations, quit, verify persisted");
  {
    const testPdf = join(dir, "test1.pdf");
    copyFileSync(pdfAbs, testPdf);
    const before = fileBytes(testPdf).length;
    const { client, proc } = await openDoc(testPdf);
    await createAnnotation(client);
    // Settle explicitly: save the annotation in place
    const saveRes = await client.request(ControlCommand.TestRunCommand, [cmdId("CmdSaveAnnotations")]);
    console.log("Save result:", saveRes);
    await sleep(1500);
    await quitBounded(client, proc);

    // The saved file must be larger than the original (incremental save appends the annot)
    const after = fileBytes(testPdf).length;
    if (after <= before) {
      throw new Error(`Phase 1: file did not grow after save (before=${before} after=${after})`);
    }

    // Reopen must be clean (no unsaved-changes prompt) and quit cleanly
    const { client: c2, proc: p2 } = await openDoc(testPdf);
    await quitBounded(c2, p2);
    console.log(`Phase 1 passed (save, file grew ${before}->${after}, clean reopen + quit)`);
  }

  // =====================================================================
  // Phase 2: create annotation, settle with CmdDiscardChanges, quit,
  // verify file bytes unchanged.
  // =====================================================================
  console.log("Phase 2: create annotation, CmdDiscardChanges, verify unchanged");
  {
    const testPdf = join(dir, "test2.pdf");
    copyFileSync(pdfAbs, testPdf);
    const before = fileBytes(testPdf);
    const { client, proc } = await openDoc(testPdf);
    await createAnnotation(client);
    const discardRes = await client.request(ControlCommand.TestRunCommand, [cmdId("CmdDiscardChanges")]);
    console.log("Discard result:", discardRes);
    await sleep(1500);
    await quitBounded(client, proc);
    const after = fileBytes(testPdf);
    if (!before.equals(after)) {
      throw new Error(`Phase 2: file changed after discard (size before=${before.length} after=${after.length})`);
    }
    console.log("Phase 2 passed (discard, file unchanged)");
  }

  // =====================================================================
  // Phase 3: test-mode auto-answer. Create annotation, then quit via the
  // control pipe (CmdExit path). With -for-testing + TUMATRAPDF_TEST_SAVE_CHOICE=discard
  // the save prompt auto-answers discard and the app must NOT hang.
  // =====================================================================
  console.log("Phase 3: test-mode auto-answer (quit with pending changes)");
  {
    const testPdf = join(dir, "test3.pdf");
    copyFileSync(pdfAbs, testPdf);
    const { client, proc } = await openDoc(testPdf, { TUMATRAPDF_TEST_SAVE_CHOICE: "discard" });
    await createAnnotation(client);
    // Quit via control pipe — triggers CmdExit → save prompt → auto-answered discard
    await quitBounded(client, proc);
    console.log("Phase 3 passed (auto-answer, no hang)");
  }

  console.log("\n✅ All tests passed!");
}

if (import.meta.main) {
  await runStandalone(testit);
}
