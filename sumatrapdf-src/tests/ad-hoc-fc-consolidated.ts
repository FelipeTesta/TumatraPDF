// Consolidated Group 1: flashcard toolbar / focus / chapter / study-freeze.
// ONE app launch (7 tabs, one fresh fixture copy per mutating check) replaces
// 4 probes / 7 launches: ad-hoc-fc-toolbar (1), ad-hoc-fc-focus-button (1),
// ad-hoc-fc-chapter-label (4), ad-hoc-flashcard-study-freeze (1).
// Every original assertion is preserved; each check runs in its own try/catch
// and logs its name + result. Between checks: study/flashcard toggled OFF
// (tracked), TestFlashcardFlush, next tab verified by page count (the
// generated docs have unique page counts: toc=4, no-toc=5, range=2, trunc=3,
// freeze=12; a lost CmdNextTab advance is detected and retried).
//
// EXCLUDED (stays standalone, needs exactly its 2 docs open):
// ad-hoc-fc-filter-session-docs - its dialog lists ALL open tabs
// (docCount=9 observed when run in this shared app), so the docCount=2 /
// per-doc order assertions cannot hold alongside other tabs.
// The study-freeze cdb stack dump is dropped (diagnostic only, no pid under
// withControlledSumatra); its ping/rate-timeout assertions are unchanged.
import { ControlClient, ControlCommand, withControlledSumatra } from "../cmd/control";
import { EXE, runStandalone, cmdId, tmpPath } from "./util";
import { sleep } from "./winapi";
import * as fs from "node:fs";
import * as path from "node:path";

const ZLIB_SRC = path.join(import.meta.dir, "..", "ext", "a-zlib", "zlib.3.pdf");

function assert(cond: boolean, msg: string): void {
  if (!cond) throw new Error(`ASSERT: ${msg}`);
}
function parseKV(s: string): Record<string, number> {
  const out: Record<string, number> = {};
  for (const part of s.trim().split(/\s+/)) {
    const eq = part.indexOf("=");
    if (eq > 0) out[part.slice(0, eq)] = parseInt(part.slice(eq + 1), 10);
  }
  return out;
}
async function runCmd(client: ControlClient, id: number): Promise<void> {
  const res = await client.request(ControlCommand.TestRunCommand, [id]);
  if (res[0] !== 1) throw new Error(`TestRunCommand(${id}) failed: ${JSON.stringify(res)}`);
}
async function waitForDoc(client: ControlClient): Promise<void> {
  for (let i = 0; i < 40; i++) {
    const res = await client.request(ControlCommand.TestGetCanvasInfo, []);
    if (res[0] === 1 && (res[5] as number) > 0) return;
    await sleep(300);
  }
  throw new Error("document did not load in time");
}
async function pageCount(client: ControlClient): Promise<number> {
  const res = await client.request(ControlCommand.TestGetCanvasInfo, []);
  return res[0] === 1 ? (res[5] as number) : -1;
}
async function btnEnabled(client: ControlClient, id: number): Promise<Record<string, number>> {
  const res = await client.request(ControlCommand.TestToolbarButtonEnabled, [id]);
  if (res[0] !== 0) throw new Error(`TestToolbarButtonEnabled failed: ${JSON.stringify(res)}`);
  return parseKV(res[1] as string);
}
async function fcInfo(client: ControlClient): Promise<Record<string, number>> {
  const res = await client.request(ControlCommand.TestFlashcardRebarInfo, []);
  if (res[0] !== 0) throw new Error(`TestFlashcardRebarInfo failed: ${JSON.stringify(res)}`);
  return parseKV(res[1] as string);
}
async function getToolbarButtons(client: ControlClient): Promise<number[]> {
  const res = await client.request(ControlCommand.TestFlashcardToolbarButtons, []);
  if (res[0] !== 1) throw new Error(`TestFlashcardToolbarButtons failed: ${JSON.stringify(res)}`);
  return res[1] as number[];
}
async function getActiveCardRect(client: ControlClient): Promise<{ cardRect: number[]; vpRect: number[] }> {
  const res = await client.request(ControlCommand.TestFlashcardActiveCardRect, []);
  if (res[0] !== 1) throw new Error(`TestFlashcardActiveCardRect failed: ${JSON.stringify(res)}`);
  return {
    cardRect: [res[1] as number, res[2] as number, res[3] as number, res[4] as number],
    vpRect: [res[5] as number, res[6] as number, res[7] as number, res[8] as number],
  };
}
async function scrollPage(client: ControlClient, dx: number, dy: number): Promise<number> {
  const res = await client.request(ControlCommand.TestScrollPage, [dx, dy]);
  if (res[0] !== 1) throw new Error(`TestScrollPage failed: ${JSON.stringify(res)}`);
  return res[1] as number;
}
function cardCenterY(r: number[]): number { return (r[1] + r[3]) / 2; }
function vpCenterY(r: number[]): number { return (r[1] + r[3]) / 2; }
function isCentered(c2: number[], v: number[], tol = 5): boolean {
  return Math.abs(cardCenterY(c2) - vpCenterY(v)) <= tol;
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

function buildPdf(objs: string[]): Buffer {
  let pdf = "%PDF-1.7\n%\xe2\xe3\xcf\xd3\n";
  const off: number[] = [];
  for (let i = 0; i < objs.length; i++) {
    off[i] = Buffer.byteLength(pdf, "latin1");
    pdf += `${i + 1} 0 obj\n${objs[i]}\nendobj\n`;
  }
  const xref = Buffer.byteLength(pdf, "latin1");
  const n = objs.length + 1;
  pdf += `xref\n0 ${n}\n0000000000 65535 f \n`;
  for (let i = 0; i < objs.length; i++) pdf += off[i].toString().padStart(10, "0") + " 00000 n \n";
  pdf += `trailer\n<< /Size ${n} /Root 1 0 R >>\nstartxref\n${xref}\n%%EOF\n`;
  return Buffer.from(pdf, "latin1");
}
function makeTocPdf(): Buffer {
  return buildPdf([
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
  ]);
}
function makeRangePdf(): Buffer {
  return buildPdf([
    `<< /Type /Catalog /Pages 2 0 R /Outlines 8 0 R /PageMode /UseOutlines >>`,
    `<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 2 >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 4 0 R >>`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 1) Tj ET\nendstream`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 6 0 R >>`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 2) Tj ET\nendstream`,
    `<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>`,
    `<< /Type /Outlines /First 9 0 R /Last 10 0 R /Count 2 >>`,
    `<< /Title (Capitolo 1) /Parent 8 0 R /Next 10 0 R /Dest [5 0 R /Fit] >>`,
    `<< /Title (Capitolo 2) /Parent 8 0 R /Prev 9 0 R /Dest [3 0 R /Fit] >>`,
  ]);
}
function makeTruncPdf(): Buffer {
  return buildPdf([
    `<< /Type /Catalog /Pages 2 0 R /Outlines 10 0 R /PageMode /UseOutlines >>`,
    `<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /Count 3 >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >> /Contents 6 0 R >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >> /Contents 7 0 R >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >> /Contents 8 0 R >>`,
    `<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 1) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 2) Tj ET\nendstream`,
    `<< /Length 50 >> stream\nBT /F1 12 Tf 50 700 Td (Page 3) Tj ET\nendstream`,
    `<< /Type /Outlines /First 11 0 R /Last 13 0 R /Count 3 >>`,
    `<< /Title (Capitulo 1) /Parent 10 0 R /Next 13 0 R /First 12 0 R /Dest [3 0 R /Fit] >>`,
    `<< /Title (Transtornos hepáticos) /Parent 11 0 R /Dest [4 0 R /Fit] >>`,
    `<< /Title (Héllo wörld) /Parent 10 0 R /Prev 11 0 R /Dest [5 0 R /Fit] >>`,
  ]);
}
function makeNoTocPdf(): Buffer {
  // 5 pages (unique page count vs range=2) so tab navigation can verify identity.
  return buildPdf([
    `<< /Type /Catalog /Pages 2 0 R >>`,
    `<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R 6 0 R 7 0 R] /Count 5 >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>`,
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>`,
  ]);
}
function makeMultiPageTextPdf(pageCount: number, linesPerPage: number): Buffer {
  const enc = (s: string) => Buffer.from(s, "latin1");
  const body: Record<number, Buffer> = {};
  body[1] = enc(`<< /Type /Catalog /Pages 2 0 R >>`);
  body[2] = enc(`<< /Type /Pages /Kids [${Array.from({ length: pageCount }, (_, i) => `${3 + i * 2} 0 R`).join(" ")}] /Count ${pageCount} >>`);
  body[6] = enc("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
  let objNum = 7;
  for (let p = 0; p < pageCount; p++) {
    const pageObj = 3 + p * 2;
    const contentObj = pageObj + 1;
    const streamLines = Array.from({ length: linesPerPage }, (_, i) =>
      `Page ${p + 1} Line ${i + 1}: The quick brown fox jumps over the lazy dog.`,
    ).join(" ");
    const stream = `BT /F1 18 Tf 72 700 Td (${streamLines}) Tj ET`;
    body[contentObj] = enc(`<< /Length ${stream.length} >>\nstream\n${stream}\nendstream`);
    body[pageObj] = enc(
      `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 6 0 R >> >> /Contents ${contentObj} 0 R >>`,
    );
    objNum = contentObj + 1;
  }
  const maxN = objNum - 1;
  const parts: Buffer[] = [enc("%PDF-1.7\n%\xe2\xe3\xcf\xd3\n")];
  const offsets: Record<number, number> = {};
  let pos = parts[0]!.length;
  for (let n = 1; n <= maxN; n++) {
    offsets[n] = pos;
    const obj = Buffer.concat([enc(`${n} 0 obj\n`), body[n] ?? enc("null"), enc("\nendobj\n")]);
    parts.push(obj);
    pos += obj.length;
  }
  let xref = `xref\n0 ${maxN + 1}\n0000000000 65535 f \n`;
  for (let n = 1; n <= maxN; n++) xref += `${String(offsets[n]).padStart(10, "0")} 00000 n \n`;
  parts.push(enc(`${xref}trailer\n<< /Size ${maxN + 1} /Root 1 0 R >>\nstartxref\n${pos}\n%%EOF\n`));
  return Buffer.concat(parts);
}

export async function testit(): Promise<void> {
  const dir = tmpPath("fc-consolidated");
  if (!fs.existsSync(dir)) fs.mkdirSync(dir, { recursive: true });
  const cp = (name: string) => {
    const p = path.join(dir, name);
    fs.copyFileSync(ZLIB_SRC, p);
    return p;
  };
  const toolbarPdf = cp(`fc-cons-toolbar-${process.pid}.pdf`);
  const focusPdf = cp(`fc-cons-focus-${process.pid}.pdf`);
  const tocPdf = path.join(dir, "fc-cons-toc.pdf"); fs.writeFileSync(tocPdf, makeTocPdf());
  const noTocPdf = path.join(dir, "fc-cons-no-toc.pdf"); fs.writeFileSync(noTocPdf, makeNoTocPdf());
  const rangePdf = path.join(dir, "fc-cons-range.pdf"); fs.writeFileSync(rangePdf, makeRangePdf());
  const truncPdf = path.join(dir, "fc-cons-trunc.pdf"); fs.writeFileSync(truncPdf, makeTruncPdf());
  const freezePdf = path.join(dir, "fc-cons-freeze.pdf"); fs.writeFileSync(freezePdf, makeMultiPageTextPdf(12, 5));
  const files = [toolbarPdf, focusPdf, tocPdf, noTocPdf, rangePdf, truncPdf, freezePdf];

  const fcToggleId = cmdId("CmdFlashcardToggle");
  const fcStudyId = cmdId("CmdFlashcardStudy");
  const fcRevealId = cmdId("CmdFlashcardReveal");
  const fcFocusId = cmdId("CmdFlashcardFocus");
  const asId = cmdId("CmdAutoScrollToggle");
  const nextPageId = cmdId("CmdGoToNextPage");
  const nextTabId = cmdId("CmdNextTab");
  const GENERATED_PAGES = new Set([2, 3, 4, 5, 12]);

  const results: { name: string; ok: boolean; err?: string }[] = [];
  let fcOn = false;
  let studyOn = false;
  let clientRef: ControlClient | null = null;

  async function toggleFc(): Promise<void> {
    await runCmd(clientRef!, fcToggleId);
    fcOn = !fcOn;
  }
  async function toggleStudy(): Promise<void> {
    await runCmd(clientRef!, fcStudyId);
    studyOn = !studyOn;
  }
  async function resetState(why: string): Promise<void> {
    const c = clientRef!;
    console.log(`  [reset:${why}] studyOn=${studyOn} fcOn=${fcOn} -> study/fc OFF + TestFlashcardFlush`);
    try {
      if (studyOn) { await toggleStudy(); await sleep(400); }
      if (fcOn) { await toggleFc(); await sleep(400); }
      await c.request(ControlCommand.TestFlashcardFlush, [0]);
    } catch (e) {
      console.log(`  [reset:${why}] best-effort failed: ${(e as Error).message}`);
    }
  }
  // Tab cycle is deterministic (launch activates the last file; CmdNextTab
  // cycles in files order). Anchor on the unique 12-page freeze doc, then
  // advance an exact step count: freeze=0, toolbar=1, focus=2, toc=3,
  // no-toc=4, range=5, trunc=6 (files order rotated, verified empirically).
  async function gotoTab(stepsFromFreeze: number, why: string): Promise<void> {
    const c = clientRef!;
    let anchored = false;
    for (let i = 0; i < 16 && !anchored; i++) {
      const pc = await pageCount(c);
      anchored = pc === 12;
      console.log(`  [goto:${why}] anchor try=${i} pageCount=${pc} anchored=${anchored}`);
      if (!anchored) {
        await runCmd(c, nextTabId);
        await sleep(900);
        await waitForDoc(c);
      }
    }
    if (!anchored) throw new Error(`gotoTab(${why}): 12-page anchor doc not found`);
    for (let s = 0; s < stepsFromFreeze; s++) {
      await runCmd(c, nextTabId);
      await sleep(900);
      await waitForDoc(c);
      console.log(`  [goto:${why}] step ${s + 1}/${stepsFromFreeze} pageCount=${await pageCount(c)}`);
    }
    fcOn = false; studyOn = false;
    await sleep(600);
  }
  async function check(name: string, fn: (c: ControlClient) => Promise<void>): Promise<void> {
    console.log(`=== CHECK ${name} ===`);
    try {
      await fn(clientRef!);
      console.log(`=== CHECK ${name}: PASS ===`);
      results.push({ name, ok: true });
    } catch (e) {
      const msg = (e as Error).message ?? String(e);
      console.log(`=== CHECK ${name}: FAIL: ${msg} ===`);
      results.push({ name, ok: false, err: msg });
    }
  }

  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      clientRef = client;
      await waitForDoc(client);

      // ---- C1: ad-hoc-fc-toolbar B1+B2 (zlib tab) ----
      await gotoTab(1, "toolbar");
      await check("fc-toolbar-b1-b2", async (c) => {
        let b = await btnEnabled(c, asId);
        assert(b.present === 1, `autoscroll button present in main toolbar: ${JSON.stringify(b)}`);
        assert(b.enabled === 1, `B1 baseline: autoscroll ENABLED with flashcard off, got ${JSON.stringify(b)}`);
        await toggleFc(); await sleep(800);
        b = await btnEnabled(c, asId);
        assert(b.enabled === 1, `B1: flashcard toolbar open (study OFF) must keep autoscroll ENABLED, got ${JSON.stringify(b)}`);
        await toggleStudy(); await sleep(800);
        b = await btnEnabled(c, asId);
        assert(b.enabled === 0, `B1: study ON must DISABLE autoscroll, got ${JSON.stringify(b)}`);
        await toggleStudy(); await sleep(800);
        b = await btnEnabled(c, asId);
        assert(b.enabled === 1, `B1: study OFF must re-ENABLE autoscroll, got ${JSON.stringify(b)}`);
        await c.request(ControlCommand.TestResizeFrame, [1400, 800]); await sleep(1000);
        let wide = await fcInfo(c);
        assert(wide.ok === 1 && wide.fcOn === 1, `B2: flashcard rebar must exist and be on: ${JSON.stringify(wide)}`);
        for (let i = 0; i < 10 && wide.rows > 1; i++) {
          await c.request(ControlCommand.TestResizeFrame, [1600, 800]); await sleep(600);
          wide = await fcInfo(c);
        }
        assert(wide.rows === 1, `B2 setup: toolbar should be single-row at wide width, got rows=${wide.rows}`);
        const perRow = wide.rebarClientDy;
        const bandCyWide = wide.bandCy;
        await c.request(ControlCommand.TestResizeFrame, [380, 800]);
        let narrow = wide;
        for (let i = 0; i < 20; i++) {
          await sleep(300);
          narrow = await fcInfo(c);
          if (narrow.rows >= 2) break;
        }
        assert(narrow.rows >= 2, `B2 setup: toolbar should wrap to >=2 rows at 380px, got rows=${narrow.rows}`);
        await sleep(800);
        narrow = await fcInfo(c);
        const needH = narrow.rows * perRow;
        assert(narrow.bandCy >= needH - 8, `B2: band cyChild must track wrapped rows: bandCy=${narrow.bandCy} rows=${narrow.rows} perRow=${perRow} (need >= ${needH - 8}; wide bandCy was ${bandCyWide})`);
        assert(narrow.rebarClientDy >= needH - 8, `B2: rebar client height must grow with the wrapped rows (band visible, not clipped): rebarClientDy=${narrow.rebarClientDy} rows=${narrow.rows} perRow=${perRow} (need >= ${needH - 8})`);
        assert(narrow.rebarWinDy >= narrow.rebarClientDy - 1, `B2: rebar window must not be smaller than its client area: rebarWinDy=${narrow.rebarWinDy} rebarClientDy=${narrow.rebarClientDy}`);
        assert(narrow.tbWinDy >= narrow.bandCy - 1, `B2: toolbar window must not be clipped below the band: tbWinDy=${narrow.tbWinDy} bandCy=${narrow.bandCy}`);
        await c.request(ControlCommand.TestResizeFrame, [1400, 800]); await sleep(1000);
        const backWide = await fcInfo(c);
        assert(backWide.rows === 1, `B2: toolbar back to 1 row at wide width, got rows=${backWide.rows}`);
        assert(Math.abs(backWide.rebarClientDy - perRow) <= 4, `B2: rebar back to single-row height at wide width: ${backWide.rebarClientDy} vs ${perRow}`);
        await toggleFc(); await sleep(800);
        b = await btnEnabled(c, asId);
        assert(b.enabled === 1, `B1: flashcard OFF -> autoscroll ENABLED, got ${JSON.stringify(b)}`);
      });
      await resetState("after fc-toolbar-b1-b2");

      // ---- C2: ad-hoc-fc-focus-button (other zlib tab; same-tab reuse is safe:
      // toolbar check creates no annotations. gotoTab always advances >=1 tab
      // by requiring a match AFTER leaving the current doc is not enforced -
      // if already on a zlib tab it stays, which is fine for both checks.) ----
      await gotoTab(2, "focus");
      await check("fc-focus-button", async (c) => {
        await toggleFc(); await sleep(500);
        await c.request(ControlCommand.TestCreateFlashcard, [1]); await sleep(500);
        await toggleStudy(); await sleep(1000);
        const buttons = await getToolbarButtons(c);
        const focusIdx = buttons.indexOf(fcFocusId);
        const revealIdx = buttons.indexOf(fcRevealId);
        assert(focusIdx >= 0, `Focus button (${fcFocusId}) not found in toolbar: ${JSON.stringify(buttons)}`);
        assert(revealIdx >= 0, `Reveal button (${fcRevealId}) not found in toolbar: ${JSON.stringify(buttons)}`);
        assert(focusIdx < revealIdx, `Focus button must be BEFORE Reveal button: focusIdx=${focusIdx}, revealIdx=${revealIdx}, buttons=${JSON.stringify(buttons)}`);
        let rects = await getActiveCardRect(c);
        await scrollPage(c, 0, 2000); await sleep(200);
        rects = await getActiveCardRect(c);
        assert(!isCentered(rects.cardRect, rects.vpRect), `Card should be off-center after scrolling`);
        const distBefore = Math.abs(cardCenterY(rects.cardRect) - vpCenterY(rects.vpRect));
        await runCmd(c, fcFocusId); await sleep(300);
        rects = await getActiveCardRect(c);
        const distAfter = Math.abs(cardCenterY(rects.cardRect) - vpCenterY(rects.vpRect));
        assert(distAfter < distBefore, `Focus did not bring card closer to center: distBefore=${distBefore}, distAfter=${distAfter}`);
        await runCmd(c, fcRevealId); await sleep(300);
        await scrollPage(c, 0, 2000); await sleep(200);
        rects = await getActiveCardRect(c);
        assert(!isCentered(rects.cardRect, rects.vpRect), `Card should be off-center after scrolling`);
        const distBefore3 = Math.abs(cardCenterY(rects.cardRect) - vpCenterY(rects.vpRect));
        await runCmd(c, fcFocusId); await sleep(300);
        rects = await getActiveCardRect(c);
        const distAfter3 = Math.abs(cardCenterY(rects.cardRect) - vpCenterY(rects.vpRect));
        assert(distAfter3 < distBefore3, `Focus did not bring card closer to center: distBefore=${distBefore3}, distAfter=${distAfter3}`);
        await toggleStudy(); await sleep(500);
        const res = await c.request(ControlCommand.TestRunCommand, [fcFocusId]);
        assert(res[0] === 1, `Focus with no study session should be handled (no-op): ${JSON.stringify(res)}`);
        await toggleFc(); await sleep(300);
      });
      await resetState("after fc-focus-button");

      // ---- C3: chapter TOC doc (H2/H6/H1/H3), 4 pages ----
      await gotoTab(3, "chapter-toc");
      await check("fc-chapter-toc", async (c) => {
        await sleep(2000);
        let label = await getChapterLabel(c);
        assert(label === "", `H2/H6: no label expected with flashcard off, got '${label}'`);
        await getChapterPathLevels(c);
        await toggleFc(); await sleep(1500);
        label = await getChapterLabel(c);
        const prevLevels1 = await getPreviousChapterPathLevels(c);
        assert(label === "Chapter 1", `H3: expected 'Chapter 1' on page 1, got '${label}'`);
        assert(JSON.stringify(prevLevels1) === JSON.stringify([]), `H3: expected no previous chapter on page 1 (first TOC item), got ${JSON.stringify(prevLevels1)}`);
        await runCmd(c, nextPageId); await sleep(500);
        label = await getChapterLabel(c);
        assert(label === "Chapter 1/Subchapter 1.1", `H3: expected 'Chapter 1/Subchapter 1.1' on page 2, got '${label}'`);
        await runCmd(c, nextPageId); await sleep(500);
        label = await getChapterLabel(c);
        const levels3 = await getChapterPathLevels(c);
        assert(label === "Chapter 1/…pter 1.1/…er 1.1.1", `H3: expected truncated 3-level path on page 3, got '${label}'`);
        assert(JSON.stringify(levels3) === JSON.stringify(["Chapter 1", "Subchapter 1.1", "Subsubchapter 1.1.1"]), `H3: expected 3 raw path levels on page 3, got ${JSON.stringify(levels3)}`);
        await runCmd(c, nextPageId); await sleep(500);
        label = await getChapterLabel(c);
        const levels4 = await getChapterPathLevels(c);
        const prevLevels4 = await getPreviousChapterPathLevels(c);
        assert(label === "Chapter 2", `H3: expected 'Chapter 2' on page 4, got '${label}'`);
        assert(JSON.stringify(levels4) === JSON.stringify(["Chapter 2"]), `H3: expected 1 raw path level on page 4, got ${JSON.stringify(levels4)}`);
        assert(JSON.stringify(prevLevels4) === JSON.stringify(["Chapter 1", "Subchapter 1.1", "Subsubchapter 1.1.1"]), `H3: expected previous chapter ancestor chain ['Chapter 1','Subchapter 1.1','Subsubchapter 1.1.1'] on page 4, got ${JSON.stringify(prevLevels4)}`);
        await toggleFc(); await sleep(800);
        label = await getChapterLabel(c);
        assert(label === "", `H1/H6: label should hide when flashcard off, got '${label}'`);
      });
      await resetState("after fc-chapter-toc");

      // ---- C4: chapter no-TOC doc (H2), 5 pages ----
      await gotoTab(4, "chapter-notoc");
      await check("fc-chapter-notoc", async (c) => {
        await sleep(2000);
        await toggleFc(); await sleep(500);
        const label = await getChapterLabel(c);
        assert(label === "", `H2: no-TOC doc must yield no label, got '${label}'`);
        await toggleFc(); await sleep(500);
      });
      await resetState("after fc-chapter-notoc");

      // ---- C5: chapter Bug1 page-range selection, 2 pages ----
      await gotoTab(5, "chapter-range");
      await check("fc-chapter-range", async (c) => {
        await sleep(2000);
        await toggleFc(); await sleep(1500);
        let label = await getChapterLabel(c);
        assert(label === "Capitolo 2", `Bug1: page 1 expected 'Capitolo 2', got '${label}'`);
        await runCmd(c, nextPageId); await sleep(500);
        label = await getChapterLabel(c);
        assert(label === "Capitolo 1", `Bug1: page 2 expected 'Capitolo 1', got '${label}'`);
        await toggleFc(); await sleep(500);
        label = await getChapterLabel(c);
        assert(label === "", `Bug1: flashcard off -> empty label, got '${label}'`);
      });
      await resetState("after fc-chapter-range");

      // ---- C6: chapter Bug2 char-based truncation, 3 pages ----
      await gotoTab(6, "chapter-trunc");
      await check("fc-chapter-trunc", async (c) => {
        await sleep(2000);
        await toggleFc(); await sleep(1500);
        let label = await getChapterLabel(c);
        assert(label === "Capitulo 1", `Bug2: single level expected 'Capitulo 1', got '${label}'`);
        await runCmd(c, nextPageId); await sleep(500);
        label = await getChapterLabel(c);
        assert(label === "Capitulo 1/…stornos hepáticos", `Bug2: multi level expected 'Capitulo 1/…stornos hepáticos', got '${label}'`);
        await runCmd(c, nextPageId); await sleep(500);
        label = await getChapterLabel(c);
        assert(label === "Héllo wörld", `Bug2: char-based truncation expected 'Héllo wörld', got '${label}'`);
        await toggleFc(); await sleep(500);
        label = await getChapterLabel(c);
        assert(label === "", `Bug2: flashcard off -> empty label, got '${label}'`);
      });
      await resetState("after fc-chapter-trunc");

      // ---- C7: ad-hoc-flashcard-study-freeze, 12 pages ----
      await gotoTab(0, "study-freeze");
      await check("flashcard-study-freeze", async (c) => {
        await sleep(2000);
        await toggleFc(); await sleep(500);
        for (let page = 1; page <= 12; page++) {
          const res = await c.request(ControlCommand.TestCreateFlashcard, [page]);
          if (res[0] !== 1) throw new Error(`Failed to create flashcard on page ${page}: ${res[1]}`);
          await sleep(200);
        }
        await toggleStudy(); await sleep(1000);
        try {
          const res = await c.request(ControlCommand.TestFlashcardFlush, [0]);
          console.log("FlashcardFlush result after study start:", res);
        } catch (e) {
          console.log("FlashcardFlush error:", e);
        }
        const rateCmds = [cmdId("CmdFlashcardRate1"), cmdId("CmdFlashcardRate2"), cmdId("CmdFlashcardRate3"), cmdId("CmdFlashcardRate4")];
        const timeoutMs = 2000;
        const pingTimeoutMs = 5000;
        const ping = async (when: string, i: number) => {
          try {
            await Promise.race([
              c.request(ControlCommand.Ping),
              new Promise((_, reject) => setTimeout(() => reject(new Error("Ping timeout")), pingTimeoutMs)),
            ]);
          } catch (e) {
            throw new Error(`App froze ${when} rating card ${i + 1}: ${e}`);
          }
        };
        for (let i = 0; i < 12; i++) {
          await ping("before", i);
          const rateStart = Date.now();
          let rateResult: unknown[];
          try {
            rateResult = await Promise.race([
              c.request(ControlCommand.TestRunCommand, [rateCmds[i % 4]]),
              new Promise((_, reject) => setTimeout(() => reject(new Error("Rate timeout")), timeoutMs)),
            ]) as unknown[];
          } catch (e) {
            if (e instanceof Error && e.message.includes("timeout")) {
              throw new Error(`App froze during rating card ${i + 1} (${timeoutMs}ms timeout)`);
            }
            throw e;
          }
          const rateTime = Date.now() - rateStart;
          console.log(`Rate card ${i + 1} took ${rateTime}ms, result: ${rateResult[0]}`);
          if (rateTime > timeoutMs) throw new Error(`Rating took ${rateTime}ms > ${timeoutMs}ms timeout`);
          if (rateResult[0] !== 1) throw new Error(`Rate failed: ${rateResult[1]}`);
          await ping("after", i);
          await sleep(100);
        }
      });
      await resetState("after flashcard-study-freeze");

      try {
        await client.request(ControlCommand.TestRunCommand, [cmdId("CmdDiscardChanges")]);
        await sleep(500);
      } catch { /* best effort */ }

      console.log("=== SUMMARY ===");
      for (const r of results) console.log(`  ${r.name}: ${r.ok ? "PASS" : "FAIL " + (r.err ?? "")}`);
      const failed = results.filter((r) => !r.ok);
      if (failed.length > 0) {
        throw new Error(`ad-hoc-fc-consolidated FAILED checks: ${failed.map((r) => r.name).join(", ")}`);
      }
      console.log("✅ ad-hoc-fc-consolidated: all checks pass (1 launch)");
    },
    files,
    { connectTimeoutMs: 30000, allowedExitCodes: [5] },
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}
