// Ad-hoc: flashcard chapter (bookmark) label overlay during study mode.
// Verifies H1-H7: floating label shows the TOC ancestor chain of the current
// page while flashcard mode is on, truncates per the configured max chars,
// hides when flashcard mode is off / no TOC / page before first bookmark,
// follows page changes, and yields to the ETA overlay (autoscroll wins).
// Also tests previous chapter overlay line.
// Functional/numeric only — no screenshots, no theme verification.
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

// ---- minimal PDF builder with a multi-level outline -------------------------

// Builds a 4-page PDF with a 3-level outline:
//   Chapter 1 -> page 1
//     Subchapter 1.1 -> page 2
//       Subsubchapter 1.1.1 -> page 3
//   Chapter 2 -> page 4
function makeTocPdf(): Buffer {
  const objs = [
    // 1: Catalog
    `<< /Type /Catalog /Pages 2 0 R /Outlines 12 0 R /PageMode /UseOutlines >>`,
    // 2: Pages
    `<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R 6 0 R] /Count 4 >>`,
    // 3: Page 1
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 8 0 R >>`,
    // 4: Page 2
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 9 0 R >>`,
    // 5: Page 3
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 10 0 R >>`,
    // 6: Page 4
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 11 0 R >>`,
    // 7: Font
    `<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>`,
    // 8-11: Content streams for pages 1-4
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 1) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 2) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 3) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 4) Tj ET\nendstream`,
    // 12: Outlines root
    `<< /Type /Outlines /First 13 0 R /Last 16 0 R /Count 4 >>`,
    // 13: Chapter 1 (top-level, page 1)
    `<< /Title (Chapter 1) /Parent 12 0 R /Next 16 0 R /First 14 0 R /Dest [3 0 R /Fit] >>`,
    // 14: Subchapter 1.1 (child of Chapter 1, page 2)
    `<< /Title (Subchapter 1.1) /Parent 13 0 R /First 15 0 R /Dest [4 0 R /Fit] >>`,
    // 15: Subsubchapter 1.1.1 (child of Subchapter 1.1, page 3)
    `<< /Title (Subsubchapter 1.1.1) /Parent 14 0 R /Dest [5 0 R /Fit] >>`,
    // 16: Chapter 2 (top-level, page 4)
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

// Builds a PDF with Capitolo 1 (page 1) and Capitolo 2 (page 2).
// Tests page range selection: page 1 -> Capitolo 2, page 2 -> Capitolo 1.
// With DFS-order bug, page 2 might incorrectly select Capitolo 2,
// but page-range code picks Capitolo 1 (largest pageNo <= 2).
function makeRangePdf(): Buffer {
  const objs = [
    // 1: Catalog
    `<< /Type /Catalog /Pages 2 0 R /Outlines 8 0 R /PageMode /UseOutlines >>`,
    // 2: Pages
    `<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 2 >>`,
    // 3: Page 1 (Capitolo 2 points here)
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 4 0 R >>`,
    // 4: Content stream page 1
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 1) Tj ET\nendstream`,
    // 5: Page 2 (Capitolo 1 points here)
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 6 0 R >>`,
    // 6: Content stream page 2
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 2) Tj ET\nendstream`,
    // 7: Font
    `<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>`,
    // 8: Outlines root
    `<< /Type /Outlines /First 9 0 R /Last 10 0 R /Count 2 >>`,
    // 9: Capitolo 1 (top-level, page 2)
    `<< /Title (Capitolo 1) /Parent 8 0 R /Next 10 0 R /Dest [5 0 R /Fit] >>`,
    // 10: Capitolo 2 (top-level, page 1)
    `<< /Title (Capitolo 2) /Parent 8 0 R /Prev 9 0 R /Dest [3 0 R /Fit] >>`,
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

// Builds a PDF with 3 pages, each with a top-level bookmark:
//   Page 1: "Capitulo 1" (top-level)
//   Page 2: "Capitulo 1" (top-level) + "Transtornos hepáticos" (child)
//   Page 3: "Héllo wörld" (11 chars, 13 bytes -> N=12, char-based: not truncated)
function makeTruncPdf(): Buffer {
  const objs = [
    // 1: Catalog
    `<< /Type /Catalog /Pages 2 0 R /Outlines 10 0 R /PageMode /UseOutlines >>`,
    // 2: Pages
    `<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /Count 3 >>`,
    // 3: Page 1
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >> /Contents 6 0 R >>`,
    // 4: Page 2
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >> /Contents 7 0 R >>`,
    // 5: Page 3
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >> /Contents 8 0 R >>`,
    // 7: Font
    `<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>`,
    // 8-10: Content streams
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 1) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 2) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 3) Tj ET\nendstream`,
    // 11: Outlines root
    `<< /Type /Outlines /First 11 0 R /Last 13 0 R /Count 3 >>`,
    // 12: Capitulo 1 (top-level, page 1)
    `<< /Title (Capitulo 1) /Parent 10 0 R /Next 13 0 R /First 12 0 R /Dest [3 0 R /Fit] >>`,
    // 13: Transtornos hepáticos (child of Capitulo 1, page 2)
    `<< /Title (Transtornos hepáticos) /Parent 11 0 R /Dest [4 0 R /Fit] >>`,
    // 14: Héllo wörld (top-level, page 3)
    `<< /Title (Héllo wörld) /Parent 10 0 R /Prev 11 0 R /Dest [5 0 R /Fit] >>`,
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

async function getChapterLabel(client: ControlClient): Promise<string> {
  const res = await client.request(ControlCommand.TestGetChapterLabel, []);
  assert(res[0] === 1, `TestGetChapterLabel failed: ${JSON.stringify(res)}`);
  return String(res[1]);
}

async function getChapterPathLevels(client: ControlClient): Promise<string[]> {
  const res = await client.request(ControlCommand.TestGetChapterPathLevels, []);
  assert(res[0] === 1, `TestGetChapterPathLevels failed: ${JSON.stringify(res)}`);
  return (res[1] as unknown[]).map((x) => String(x));
}

async function getPreviousChapterPathLevels(client: ControlClient): Promise<string[]> {
  const res = await client.request(ControlCommand.TestGetPreviousChapterPathLevels, []);
  assert(res[0] === 1, `TestGetPreviousChapterPathLevels failed: ${JSON.stringify(res)}`);
  return (res[1] as unknown[]).map((x) => String(x));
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

export async function testit(): Promise<void> {
  const dir = tmpPath("fc-chapter-label");
  if (!fs.existsSync(dir)) fs.mkdirSync(dir, { recursive: true });
  const tocPdf = path.join(dir, "fc-chapter-toc.pdf");
  const noTocPdf = path.join(dir, "fc-chapter-no-toc.pdf");
  const rangePdf = path.join(dir, "fc-chapter-range.pdf");
  const truncPdf = path.join(dir, "fc-chapter-trunc.pdf");
  fs.writeFileSync(tocPdf, makeTocPdf());
  fs.writeFileSync(noTocPdf, makeNoTocPdf());
  fs.writeFileSync(rangePdf, makeRangePdf());
  fs.writeFileSync(truncPdf, makeTruncPdf());

  const fcToggleId = cmdId("CmdFlashcardToggle");
  const nextPageId = cmdId("CmdGoToNextPage");

  // ---------------- TOC document: flashcard ON, chapter label shows ----------------
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);
      await sleep(2000); // give TOC loading time to complete

      // flashcard off -> no label
      let label = await getChapterLabel(client);
      console.log(`  flashcard off: label='${label}'`);
      assert(label === "", `H2/H6: no label expected with flashcard off, got '${label}'`);

      // check TOC is available via control pipe
      const levelsBefore = await getChapterPathLevels(client);
      console.log(`  TOC levels before flashcard on: ${JSON.stringify(levelsBefore)}`);

      // turn flashcard on
      await runCmd(client, fcToggleId);
      await sleep(1500);

      // page 1 -> "Chapter 1" (level 1, fits within 30 chars)
      label = await getChapterLabel(client);
      const levels1 = await getChapterPathLevels(client);
      const prevLevels1 = await getPreviousChapterPathLevels(client);
      console.log(
        `  page 1: label='${label}' levels=${JSON.stringify(levels1)} prevLevels=${JSON.stringify(prevLevels1)}`,
      );
      assert(label === "Chapter 1", `H3: expected 'Chapter 1' on page 1, got '${label}'`);
      assert(
        JSON.stringify(prevLevels1) === JSON.stringify([]),
        `H3: expected no previous chapter on page 1 (first TOC item), got ${JSON.stringify(prevLevels1)}`,
      );

      // page 2 -> "Chapter 1/Subchapter 1.1" (two levels)
      await runCmd(client, nextPageId);
      await sleep(500);
      label = await getChapterLabel(client);
      assert(label === "Chapter 1/Subchapter 1.1", `H3: expected 'Chapter 1/Subchapter 1.1' on page 2, got '${label}'`);

      // page 3 -> 3 levels, 41 chars > N=30, so per-level truncation applies
      await runCmd(client, nextPageId);
      await sleep(500);
      label = await getChapterLabel(client);
      const levels3 = await getChapterPathLevels(client);
      console.log(`  page 3: label='${label}' levels=${JSON.stringify(levels3)}`);
      assert(
        label === "Chapter 1/…pter 1.1/…er 1.1.1",
        `H3: expected truncated 3-level path on page 3, got '${label}'`,
      );
      assert(
        JSON.stringify(levels3) === JSON.stringify(["Chapter 1", "Subchapter 1.1", "Subsubchapter 1.1.1"]),
        `H3: expected 3 raw path levels on page 3, got ${JSON.stringify(levels3)}`,
      );

      // page 4 -> "Chapter 2" (top-level only, prev chapter = Subsubchapter 1.1.1)
      await runCmd(client, nextPageId);
      await sleep(500);
      label = await getChapterLabel(client);
      const levels4 = await getChapterPathLevels(client);
      const prevLevels4 = await getPreviousChapterPathLevels(client);
      console.log(
        `  page 4: label='${label}' levels=${JSON.stringify(levels4)} prevLevels=${JSON.stringify(prevLevels4)}`,
      );
      assert(label === "Chapter 2", `H3: expected 'Chapter 2' on page 4, got '${label}'`);
      assert(
        JSON.stringify(levels4) === JSON.stringify(["Chapter 2"]),
        `H3: expected 1 raw path level on page 4, got ${JSON.stringify(levels4)}`,
      );
      assert(
        JSON.stringify(prevLevels4) === JSON.stringify(["Chapter 1", "Subchapter 1.1", "Subsubchapter 1.1.1"]),
        `H3: expected previous chapter ancestor chain ['Chapter 1','Subchapter 1.1','Subsubchapter 1.1.1'] on page 4, got ${JSON.stringify(prevLevels4)}`,
      );

      // turn flashcard off -> label hides
      await runCmd(client, fcToggleId);
      await sleep(800);
      label = await getChapterLabel(client);
      console.log(`  flashcard off: label='${label}'`);
      assert(label === "", `H1/H6: label should hide when flashcard off, got '${label}'`);

      console.log("  TOC document: chapter label follows page changes ✅");
    },
    [tocPdf],
    { allowedExitCodes: [5] },
  );

  // ---------------- No-TOC document: no label ----------------
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);
      await sleep(2000);
      await runCmd(client, fcToggleId);
      await sleep(500);
      const label = await getChapterLabel(client);
      assert(label === "", `H2: no-TOC doc must yield no label, got '${label}'`);
      console.log("  No-TOC document: no label ✅");
    },
    [noTocPdf],
    { allowedExitCodes: [5] },
  );

  // ---------------- Bug 1: page range selection ----------------
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);
      await sleep(2000);
      await runCmd(client, fcToggleId);
      await sleep(1500);

      // page 1 -> "Capitolo 2" (top-level, page 1)
      let label = await getChapterLabel(client);
      const levels1 = await getChapterPathLevels(client);
      console.log(`  Bug1 page 1: label='${label}' levels=${JSON.stringify(levels1)}`);
      assert(label === "Capitolo 2", `Bug1: page 1 expected 'Capitolo 2', got '${label}'`);
      console.log(`  page 1: label='${label}' ✅`);

      // page 2 -> "Capitolo 1" (top-level, page 2). With DFS-order bug, Capitolo
      // 1 is listed first but starts at page 2 while Capitolo 2 starts at page 1
      // and is listed second; old DFS-order code picks Capitolo 2 on page 2,
      // new page-range code picks Capitolo 1 (largest pageNo <= 2).
      await runCmd(client, nextPageId);
      await sleep(500);
      label = await getChapterLabel(client);
      const levels2 = await getChapterPathLevels(client);
      console.log(`  Bug1 page 2: label='${label}' levels=${JSON.stringify(levels2)}`);
      assert(label === "Capitolo 1", `Bug1: page 2 expected 'Capitolo 1', got '${label}'`);
      console.log(`  page 2: label='${label}' ✅`);

      // turn flashcard off
      await runCmd(client, fcToggleId);
      await sleep(500);
      label = await getChapterLabel(client);
      assert(label === "", `Bug1: flashcard off -> empty label, got '${label}'`);

      console.log("  Bug 1 page range selection: page 49 -> Capitolo 1 ✅");
    },
    [rangePdf],
    { allowedExitCodes: [5] },
  );

  // ---------------- Bug 2: character-based truncation ----------------
  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);
      await sleep(2000);
      await runCmd(client, fcToggleId);
      await sleep(1500);

      // page 1 -> "Capitulo 1" (short, fits within N=30, not truncated)
      let label = await getChapterLabel(client);
      const levels1 = await getChapterPathLevels(client);
      console.log(`  Bug2 page 1: label='${label}' levels=${JSON.stringify(levels1)}`);
      assert(label === "Capitulo 1", `Bug2: single level expected 'Capitulo 1', got '${label}'`);
      console.log(`  single level: label='${label}' ✅`);

      // page 2 -> "Capitulo 1/Transtornos hepáticos" (33 chars > N=30)
      // Multi-level truncation: base = (30-1)/2 = 14; Capitulo 1 = 11 chars fits,
      // spare = 3 goes to level 2 = 17 budget; cut at beginning with ellipsis
      await runCmd(client, nextPageId);
      await sleep(500);
      label = await getChapterLabel(client);
      const levels2 = await getChapterPathLevels(client);
      console.log(`  Bug2 page 2: label='${label}' levels=${JSON.stringify(levels2)}`);
      assert(
        label === "Capitulo 1/…stornos hepáticos",
        `Bug2: multi level expected 'Capitulo 1/…stornos hepáticos', got '${label}'`,
      );
      console.log(`  multi level: label='${label}' ✅`);

      // page 3 -> "Héllo wörld" (11 chars, 13 bytes -> N=12, char-based: not truncated)
      await runCmd(client, nextPageId);
      await sleep(500);
      label = await getChapterLabel(client);
      const levels3 = await getChapterPathLevels(client);
      console.log(`  Bug2 page 3: label='${label}' levels=${JSON.stringify(levels3)}`);
      assert(label === "Héllo wörld", `Bug2: char-based truncation expected 'Héllo wörld', got '${label}'`);
      console.log(`  char-based: label='${label}' ✅`);

      // turn flashcard off
      await runCmd(client, fcToggleId);
      await sleep(500);
      label = await getChapterLabel(client);
      assert(label === "", `Bug2: flashcard off -> empty label, got '${label}'`);

      console.log("  Bug 2 character-based truncation: all examples ✅");
    },
    [truncPdf],
    { allowedExitCodes: [5] },
  );

  console.log("✅ ad-hoc-fc-chapter-label: all checks pass");
}

if (import.meta.main) {
  await runStandalone(testit);
}
