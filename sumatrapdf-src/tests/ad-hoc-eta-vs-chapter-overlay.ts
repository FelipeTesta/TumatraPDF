// Ad-hoc: ETA overlay vs chapter label overlay regression test.
// Verifies the chapter label overlay has its OWN window and does NOT hide or
// overwrite the autoscroll ETA overlay.
// Functional/numeric only — no screenshots, no theme verification.
//
// Scenarios:
//   (a) autoscroll RUNNING → ETA overlay VISIBLE with non-empty caption
//   (b) flashcard ON + TOC doc → chapter overlay VISIBLE, non-empty caption,
//       ETA overlay NOT hidden (keeps its state)
//   (c) flashcard ON + no-TOC doc → no chapter overlay visible
//   (d) both overlays' rects do not overlap
//
import { ControlClient, ControlCommand, withControlledSumatra } from "../cmd/control";
import { EXE, runStandalone, cmdId, tmpPath } from "./util.ts";
import * as fs from "node:fs";
import * as path from "node:path";

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function assert(cond: boolean, msg: string): void {
  if (!cond) throw new Error(`ASSERT: ${msg}`);
}

interface OverlayState {
  ok: number;
  handle: number;
  visible: number;
  left: number;
  top: number;
  right: number;
  bottom: number;
  caption: string;
}

async function getOverlayState(
  client: ControlClient,
  cmd: ControlCommand,
): Promise<OverlayState> {
  const res = await client.request(cmd, []);
  assert(res[0] === 1, `${ControlCommand[cmd]} failed: ${JSON.stringify(res)}`);
  return {
    ok: res[0] as number,
    handle: res[1] as number,
    visible: res[2] as number,
    left: res[3] as number,
    top: res[4] as number,
    right: res[5] as number,
    bottom: res[6] as number,
    caption: String(res[7]),
  };
}

async function runCmd(client: ControlClient, cmdId: number): Promise<void> {
  const res = await client.request(ControlCommand.TestRunCommand, [cmdId]);
  if (res[0] !== 1) {
    throw new Error(`TestRunCommand(${cmdId}) failed: ${JSON.stringify(res)}`);
  }
}

async function waitForDoc(client: ControlClient): Promise<void> {
  for (let i = 0; i < 40; i++) {
    const res = await client.request(ControlCommand.TestGetPageNo, []);
    const page = res[0] as number;
    if (page > 0) return;
    await sleep(300);
  }
  throw new Error("document did not load in time");
}

// Minimal 4-page PDF with a 3-level outline (chapter / subchapter / subsubchapter).
function makeTocPdf(): Buffer {
  const objs = [
    `<< /Type /Catalog /Pages 2 0 R /Outlines 12 0 R /PageMode /UseOutlines >>`,
    `<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R 6 0 R] /Count 4 >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 8 0 R >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 9 0 R >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 10 0 R >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 11 0 R >>`,
    `<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 1) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 2) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 3) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 4) Tj ET\nendstream`,
    `<< /Type /Outlines /First 13 0 R /Last 16 0 R /Count 4 >>`,
    `<< /Title (Chapter 1) /Parent 12 0 R /Next 16 0 R /First 14 0 R /Dest [3 0 R /Fit] >>`,
    `<< /Title (Subchapter 1.1) /Parent 13 0 R /First 15 0 R /Dest [4 0 R /Fit] >>`,
    `<< /Title (Subsubchapter 1.1.1) /Parent 14 0 R /Dest [5 0 R /Fit] >>`,
    `<< /Title (Chapter 2) /Parent 12 0 R /Prev 13 0 R /Dest [6 0 R /Fit] >>`,
  ];
  let pdf = "%PDF-1.7\n%\xe2\xe3\xcf\xd3\n";
  const off: number[] = [];
  for (let i = 0; i < objs.length; i++) {
    off[i] = Buffer.byteLength(pdf, "latin1");
    pdf += `${i + 1} 0 obj\n${objs[i]}\nendobj\n`;
  }
  const xref = Buffer.byteLength(pdf, "latin1");
  const n = objs.length + 1;
  pdf += `xref\n0 ${n}\n0000000000 65535 f \n`;
  for (let i = 0; i < objs.length; i++) {
    pdf += off[i].toString().padStart(10, "0") + " 00000 n \n";
  }
  pdf += `trailer\n<< /Size ${n} /Root 1 0 R >>\nstartxref\n${xref}\n%%EOF\n`;
  return Buffer.from(pdf, "latin1");
}

// Minimal valid 2-page PDF with NO outline.
function makeNoTocPdf(): Buffer {
  const objs = [
    `<< /Type /Catalog /Pages 2 0 R >>`,
    `<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>`,
  ];
  let pdf = "%PDF-1.7\n%\xe2\xe3\xcf\xd3\n";
  const off: number[] = [];
  for (let i = 0; i < objs.length; i++) {
    off[i] = Buffer.byteLength(pdf, "latin1");
    pdf += `${i + 1} 0 obj\n${objs[i]}\nendobj\n`;
  }
  const xref = Buffer.byteLength(pdf, "latin1");
  const n = objs.length + 1;
  pdf += `xref\n0 ${n}\n0000000000 65535 f \n`;
  for (let i = 0; i < objs.length; i++) {
    pdf += off[i].toString().padStart(10, "0") + " 00000 n \n";
  }
  pdf += `trailer\n<< /Size ${n} /Root 1 0 R >>\nstartxref\n${xref}\n%%EOF\n`;
  return Buffer.from(pdf, "latin1");
}

function rectsOverlap(a: OverlayState, b: OverlayState): boolean {
  if (a.handle === 0 || b.handle === 0) return false;
  return !(a.right <= b.left || b.right <= a.left || a.bottom <= b.top || b.bottom <= a.top);
}

export async function testit(): Promise<void> {
  const dir = tmpPath("eta-vs-chapter-overlay");
  if (!fs.existsSync(dir)) fs.mkdirSync(dir, { recursive: true });
  const tocPdf = path.join(dir, "eta-chapter-toc.pdf");
  const noTocPdf = path.join(dir, "eta-chapter-no-toc.pdf");
  fs.writeFileSync(tocPdf, makeTocPdf());
  fs.writeFileSync(noTocPdf, makeNoTocPdf());

  const autoScrollToggleId = cmdId("CmdAutoScrollToggle");
  const fcToggleId = cmdId("CmdFlashcardToggle");

  // ================= Scenario (a): autoscroll running → ETA visible =================
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);

      // autoscroll off → ETA not visible
      let eta = await getOverlayState(client, ControlCommand.TestGetEtaOverlayState);
      assert(eta.visible === 0, `ETA should not be visible before autoscroll starts`);

      // start autoscroll
      await runCmd(client, autoScrollToggleId);
      await sleep(1000);

      // ETA overlay should be visible with non-empty caption
      eta = await getOverlayState(client, ControlCommand.TestGetEtaOverlayState);
      console.log(`  ETA: handle=0x${eta.handle.toString(16)} visible=${eta.visible} caption='${eta.caption}' rect=(${eta.left},${eta.top},${eta.right},${eta.bottom})`);
      assert(eta.handle !== 0, `ETA overlay handle should be non-zero while autoscroll runs`);
      assert(eta.visible === 1, `ETA overlay should be VISIBLE while autoscroll runs (regression: was hidden by chapter label)`);
      assert(eta.caption.length > 0, `ETA caption should be non-empty while autoscroll runs, got '${eta.caption}'`);

      console.log("  Scenario (a) PASS: ETA visible while autoscroll runs ✅");
    },
    [tocPdf],
    { allowedExitCodes: [5] },
  );

  // ================= Scenario (b): flashcard ON + TOC → chapter visible, ETA NOT hidden =================
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);

      // start autoscroll so ETA is visible
      await runCmd(client, autoScrollToggleId);
      await sleep(1000);
      let etaBefore = await getOverlayState(client, ControlCommand.TestGetEtaOverlayState);
      assert(etaBefore.visible === 1, `ETA should be visible before flashcard turns on`);

      // turn flashcard on
      await runCmd(client, fcToggleId);
      await sleep(1500); // wait for overlay creation + paint

      // chapter overlay should be visible with non-empty caption
      let chapter = await getOverlayState(client, ControlCommand.TestGetChapterOverlayState);
      console.log(`  Chapter: handle=0x${chapter.handle.toString(16)} visible=${chapter.visible} caption='${chapter.caption}' rect=(${chapter.left},${chapter.top},${chapter.right},${chapter.bottom})`);
      assert(chapter.handle !== 0, `Chapter overlay handle should be non-zero with flashcard on + TOC`);
      assert(chapter.visible === 1, `Chapter overlay should be VISIBLE with flashcard on + TOC`);
      assert(chapter.caption.length > 0, `Chapter caption should be non-empty, got '${chapter.caption}'`);

      // ETA overlay should STILL be visible (NOT hidden by chapter label)
      let etaAfter = await getOverlayState(client, ControlCommand.TestGetEtaOverlayState);
      console.log(`  ETA after flashcard: handle=0x${etaAfter.handle.toString(16)} visible=${etaAfter.visible} caption='${etaAfter.caption}'`);
      assert(etaAfter.visible === 1, `ETA overlay should remain VISIBLE when chapter label appears (regression: chapter label was hiding ETA)`);
      assert(etaAfter.handle === etaBefore.handle, `ETA overlay handle should not change`);
      assert(etaAfter.caption.length > 0, `ETA caption should remain non-empty`);

      // rects should not overlap
      assert(!rectsOverlap(etaAfter, chapter), `ETA and chapter overlay rects should not overlap: ETA=(${etaAfter.left},${etaAfter.top},${etaAfter.right},${etaAfter.bottom}) chapter=(${chapter.left},${chapter.top},${chapter.right},${chapter.bottom})`);

      console.log("  Scenario (b) PASS: chapter visible, ETA not hidden, rects don't overlap ✅");
    },
    [tocPdf],
    { allowedExitCodes: [5] },
  );

  // ================= Scenario (c): flashcard ON + no-TOC → no chapter overlay =================
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);

      // turn flashcard on
      await runCmd(client, fcToggleId);
      await sleep(1500);

      // chapter overlay should NOT be visible (no TOC)
      const chapter = await getOverlayState(client, ControlCommand.TestGetChapterOverlayState);
      console.log(`  Chapter (no-TOC): handle=0x${chapter.handle.toString(16)} visible=${chapter.visible} caption='${chapter.caption}'`);
      assert(chapter.visible === 0, `Chapter overlay should be HIDDEN for no-TOC document, got visible=${chapter.visible}`);
      assert(chapter.caption === "", `Chapter caption should be empty for no-TOC document, got '${chapter.caption}'`);

      console.log("  Scenario (c) PASS: no chapter overlay for no-TOC document ✅");
    },
    [noTocPdf],
    { allowedExitCodes: [5] },
  );

  console.log("✅ ad-hoc-eta-vs-chapter-overlay: all scenarios pass");
}

if (import.meta.main) {
  await runStandalone(testit);
}
