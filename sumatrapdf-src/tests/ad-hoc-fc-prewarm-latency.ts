// Ad-hoc test: flashcard rating/prewarm latency gate.
// Measures rating p50/p90/max, the rating→rerender vs rating→nav split,
// renders over 100 ms, and reports the warm hit ratio at navigation.
// NOT registered in tests/all.ts (Phase 3 does that). Run directly:
//   bun tests/ad-hoc-fc-prewarm-latency.ts [--no-build]
//
// Thresholds (strict defaults, overridable via env var for CI/dev):
//   rerender-after-rate p50 < 30 ms   (ASSERTED — slice A1)
//   rating total p50 < 60 ms          (REPORTED only — pending slice A2/F2)
//   warm hit ratio at navigation      (REPORTED only — pending slice A2/F2,
//                                     NOT asserted until real-tile prewarm lands)
//
// Root cause being gated (F1, src/SumatraPDF.cpp:4375-4389):
//   MainWindowRerender -> gRenderCache->KeepForDisplayModel(dm, dm) sets
//   entry->zoom = kInvalidZoom for every entry of the document and
//   AbortRendering kills queued/in-flight renders -> the rating's rerender
//   destroys the document's render cache (~3.7 s rerender p50 on the 384-page doc).
// After A1 (lightweight repaint replaces MainWindowRerender in the flashcard
// flow) the cache survives the rating -> rerender p50 < 30 ms.
//
// NOTE on hit-ratio measurement (F2): the existing
// [fc][perf] navigate: cached= log uses gRenderCache->Exists(..., tile=nullptr)
// (src/Commands_Flashcard.cpp:1268), which is tile-agnostic and reports hits
// the painter cannot actually use (the painter looks up the REAL tile,
// Find compares e->tile == *tile, src/RenderCache.cpp:164). A true real-tile
// measurement requires fixing F2 (out of scope for slice A1). This test gates
// on the tile-agnostic cached= measurement, which rises after A1 because the
// cache survives the rerender and prewarmed renders are no longer aborted.
//
// Isolation: the app is launched with `-appdata <temp dir>` so study state,
// settings, and the study JSON never persist between runs (every run starts
// from a known empty state). sumlog.txt is deleted before each run.

import { ControlClient, ControlCommand, uniquePipeName } from "../cmd/control.ts";
import { EXE, cmdId, runStandalone, tmpPath } from "./util.ts";
import * as fs from "node:fs";
import * as path from "node:path";

// ---- thresholds (strict defaults; overridable via env var) ----
// RERENDER_P50_MS is the ASSERTED A1 threshold: A1 removes MainWindowRerender's
// KeepForDisplayModel/AbortRendering so the rating no longer destroys the
// render cache (rerender p50 3657 ms -> 0 ms on the 384-page doc).
// RATING_P50_MS and HIT_RATIO_MIN are REPORTED only (pending slice A2/F2):
// rating total is dominated by nav time (cold page render ~200 ms) which A1
// does not fix; hit ratio needs real-tile prewarm (F2) which is slice A2.
const RERENDER_P50_MS = Number(process.env.FC_PREWARM_RERENDER_P50_MS ?? 30);
const RATING_P50_MS = Number(process.env.FC_PREWARM_RATING_P50_MS ?? 60);

// Hit ratio is REPORTED only (pending slice A2/F2) — NOT asserted.
const HIT_RATIO_MIN = Number(process.env.FC_PREWARM_HIT_RATIO_MIN ?? 0);
const REPORT_HIT_RATIO = true;

function envNum(name: string, dflt: number): number {
  const v = process.env[name];
  return v !== undefined && v !== "" ? Number(v) : dflt;
}

const NCARDS = envNum("FC_PREWARM_CARDS", 16);
const DWELL_MS = envNum("FC_PREWARM_DWELL_MS", 500);
const PDFPAGES = envNum("FC_PREWARM_PDF_PAGES", 96);

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function argStr(name: string, dflt: string): string {
  const i = process.argv.indexOf(name);
  if (i < 0) return dflt;
  return process.argv[i + 1];
}

// ---- many-page PDF fixture: reuse tests/tmp/save-timing.pdf if present
// (annotation-capable, 384 pages, matches the probe baseline), otherwise
// generate a blank-page many-page PDF ----
function fixturePdf(): string {
  const fixed = path.join("tests", "tmp", "save-timing.pdf");
  if (fs.existsSync(fixed)) return path.resolve(fixed);
  const generated = tmpPath(`fc-prewarm-${PDFPAGES}p-${process.pid}.pdf`);
  fs.writeFileSync(generated, makeManyPagePdf(PDFPAGES));
  return generated;
}

// ---- generate a many-page PDF fixture (blank pages with content streams,
// mupdf-loadable) ----
function makeManyPagePdf(pageCount: number): Buffer {
  const enc = (s: string) => Buffer.from(s, "latin1");
  const objs: string[] = [];
  objs.push(`<< /Type /Catalog /Pages 2 0 R >>`);
  const kids: number[] = [];
  // object layout: 1=catalog, 2=pages, then per page: content stream, page dict
  let objNo = 3;
  for (let i = 0; i < pageCount; i++) {
    kids.push(objNo + 1); // page dict obj number
    const contentObj = objNo;
    const pageObj = objNo + 1;
    objs.push(`<< /Length 5 >> stream\nBT ET\nendstream`); // content stream (contentObj)
    objs.push(
      `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents ${contentObj} 0 R /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> >>`,
    ); // page dict (pageObj)
    objNo += 2;
  }
  objs.splice(1, 0, `<< /Type /Pages /Kids [${kids.join(" ")}] /Count ${pageCount} >>`); // object 2

  const parts: Buffer[] = [enc("%PDF-1.7\n")];
  const offsets: number[] = [];
  let pos = parts[0]!.length;
  for (let i = 0; i < objs.length; i++) {
    offsets.push(pos);
    const obj = enc(`${i + 1} 0 obj\n${objs[i]}\nendobj\n`);
    parts.push(obj);
    pos += obj.length;
  }
  let xref = `xref\n0 ${objs.length + 1}\n0000000000 65535 f \n`;
  for (const off of offsets) {
    xref += `${String(off).padStart(10, "0")} 00000 n \n`;
  }
  parts.push(enc(`trailer\n<< /Size ${objs.length + 1} /Root 1 0 R >>\nstartxref\n${pos}\n%%EOF\n`));
  return Buffer.concat(parts);
}

async function pollPageCount(client: ControlClient): Promise<number> {
  for (let i = 0; i < 120; i++) {
    const r = await client.request(ControlCommand.TestGetCanvasInfo);
    // [exitCode, canvasX, canvasY, canvasW, canvasH, pageCount, ...]
    if (r.length >= 6 && typeof r[5] === "number" && (r[5] as number) > 0) {
      return r[5] as number;
    }
    await sleep(250);
  }
  return 0;
}

function logLines(p: string): string[] {
  if (!fs.existsSync(p)) return [];
  return fs.readFileSync(p, "utf8").split(/\r?\n/);
}

const parse = (l: string, re: RegExp): number => {
  const m = l.match(re);
  return m ? parseInt(m[1], 10) : -1;
};
const nums = (arr: string[], re: RegExp) => arr.map((l) => parse(l, re)).filter((n) => n >= 0);
const stat = (arr: number[]) => {
  if (arr.length === 0) return "n=0";
  const sorted = [...arr].sort((a, b) => a - b);
  const sum = sorted.reduce((a, b) => a + b, 0);
  const q = (p: number) => sorted[Math.min(sorted.length - 1, Math.floor((p / 100) * sorted.length))];
  return {
    n: sorted.length,
    min: sorted[0],
    p50: q(50),
    p90: q(90),
    max: sorted[sorted.length - 1],
    avg: sum / sorted.length,
  };
};

export async function testit(): Promise<void> {
  // ensure no stale SumatraPDF from a previous run holds sumlog.txt / the pipe
  try {
    await Bun.spawnSync("taskkill", ["/F", "/IM", "TumatraPDF.exe"], { stdio: "ignore" });
  } catch {
    /* ignore */
  }
  await sleep(500);

  // ---- isolation: fresh temp appdata dir so study state never persists ----
  const appdataRoot = tmpPath("fc-prewarm-latency-appdata");
  fs.rmSync(appdataRoot, { recursive: true, force: true });
  fs.mkdirSync(appdataRoot, { recursive: true });

  const pdfPath = argStr("--pdf", fixturePdf());
  let rated = 0;
  let uniq: number[] = [];

  const logPath = path.join(path.dirname(EXE), "sumlog.txt");
  if (fs.existsSync(logPath)) fs.unlinkSync(logPath);
  await sleep(200);

  const pipeName = uniquePipeName("fc-prewarm-latency");
  const proc = Bun.spawn([EXE, "-for-testing", "-appdata", appdataRoot, "-dbg-control", pipeName, pdfPath], {
    stdout: "ignore",
    stderr: "pipe",
  });
  let client: ControlClient | undefined;
  try {
    client = await ControlClient.connect(pipeName, 60000);
    const pageCount = await pollPageCount(client);
    if (pageCount <= 0) throw new Error("no page count");
    console.log(`[fc-prewarm-latency] pageCount=${pageCount} cards=${NCARDS} dwell=${DWELL_MS}ms`);

    await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardToggle")]);
    await sleep(1000);

    // spread cards over the document (deduped: one card per page)
    const step = Math.max(1, Math.floor((pageCount - 1) / Math.max(1, NCARDS - 1)));
    for (let i = 0; i < NCARDS && uniq.length < NCARDS; i++) {
      const p = Math.min(pageCount, 1 + i * step);
      if (!uniq.includes(p)) uniq.push(p);
    }
    for (const p of uniq) {
      const r = await client.request(ControlCommand.TestCreateFlashcard, [p]);
      if (r[0] !== 1) throw new Error(`create card page=${p}: ${JSON.stringify(r)}`);
    }
    console.log(`[fc-prewarm-latency] created ${uniq.length} cards on pages ${uniq.join(",")}`);
    await sleep(1000);

    await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardStudy")]);
    await sleep(3000);

    const rateCmd = cmdId("CmdFlashcardRate3");
    for (let i = 0; i < uniq.length; i++) {
      await sleep(DWELL_MS);
      const r = await client.request(ControlCommand.TestRunCommand, [rateCmd]);
      if (r[0] !== 1) {
        console.log(`[fc-prewarm-latency] rate ${i} returned ${JSON.stringify(r)} (end of queue)`);
        break;
      }
      rated++;
    }
    await sleep(1500);
    console.log(`[fc-prewarm-latency] rated ${rated}/${uniq.length} cards`);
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
    // give the (per-write flushed) log file a moment to settle on disk
    await sleep(500);
  }

  // ---- analysis ----
  // poll the log until the rate-line count stabilizes (logs are flushed per
  // line via fopen/fwrite/fflush/fclose, but reads right after quit can race)
  let lines: string[] = [];
  let lastN = -1;
  let stableSince = 0;
  const tStop = performance.now() + 15000; // wait up to 15 s for stability
  while (performance.now() < tStop) {
    lines = logLines(logPath);
    const n = lines.filter((l) => l.includes("[fc][perf] rate:")).length;
    if (n === lastN) {
      if (stableSince === 0) stableSince = performance.now();
      if (performance.now() - stableSince > 800) break; // stable for 0.8 s
    } else {
      stableSince = 0;
      lastN = n;
    }
    await sleep(300);
  }

  const pick = (s: string) => lines.filter((l) => l.includes(s));
  const rates = pick("[fc][perf] rate:");
  const naves = pick("[fc][perf] navigate:");
  const slow = pick("Slow rendering:");

  const rerenderMs = nums(rates, /rerender=(\d+)ms/);
  const totalMs = nums(rates, /total=(\d+)ms/);
  const navMs = nums(rates, /nav=(\d+)ms/);
  const cachedVals = naves.map((l) => parse(l, /cached=(\d)/));
  const hits = cachedVals.filter((v) => v === 1).length;
  const hitRatio = cachedVals.length === 0 ? 0 : hits / cachedVals.length;

  const rs = stat(rerenderMs);
  const ts = stat(totalMs);
  const ns = stat(navMs);

  console.log(`[fc-prewarm-latency] --- log analysis (${logPath}) ---`);
  console.log(`[fc-prewarm-latency] rerender p50=${rs.p50} p90=${rs.p90} max=${rs.max} (n=${rs.n})`);
  console.log(`[fc-prewarm-latency] rating  p50=${ts.p50} p90=${ts.p90} max=${ts.max} (n=${ts.n})`);
  console.log(`[fc-prewarm-latency] nav     p50=${ns.p50} p90=${ns.p90} max=${ns.max} (n=${ns.n})`);
  console.log(
    `[fc-prewarm-latency] warm hit ratio at navigation: ${hits}/${cachedVals.length} = ${(hitRatio * 100).toFixed(1)}% (tile-agnostic cached= log; REPORTED only, pending A2/F2)`,
  );
  console.log(`[fc-prewarm-latency] renders >100 ms: ${slow.length}`);
  console.log(`[fc-prewarm-latency] cards rated: ${rated}/${uniq.length}`);

  let failures: string[] = [];
  if (rs.n === 0) failures.push("no rate: log lines (did study/rating run?)");
  else {
    if (rs.p50 >= RERENDER_P50_MS) failures.push(`rerender p50 ${rs.p50}ms >= ${RERENDER_P50_MS}ms`);
    // rating total p50 is REPORTED only (pending A2): dominated by nav time
    // (cold page render), which A1 does not fix — A2/F2 (real-tile prewarm)
    // is needed to bring rating p50 below 60 ms.
    if (ts.p50 >= RATING_P50_MS) {
      console.log(
        `[fc-prewarm-latency] NOTE: rating p50 ${ts.p50}ms >= ${RATING_P50_MS}ms — REPORTED only, pending A2/F2 (nav p50=${ns.p50}ms)`,
      );
    }
  }
  if (cachedVals.length === 0) failures.push("no navigate: log lines (hit ratio unmeasurable)");
  else if (REPORT_HIT_RATIO && hitRatio < HIT_RATIO_MIN) {
    // HIT RATIO IS REPORTED ONLY — pending slice A2/F2 (real-tile prewarm).
    // Do NOT fail the gate on this until A2 lands.
    console.log(
      `[fc-prewarm-latency] NOTE: hit ratio ${(hitRatio * 100).toFixed(1)}% < ${(HIT_RATIO_MIN * 100).toFixed(0)}% — pending slice A2 (not asserted)`,
    );
  }
  if (failures.length > 0) {
    throw new Error(`fc-prewarm-latency FAILED: ${failures.join("; ")}`);
  }
  console.log("[fc-prewarm-latency] ALL ASSERTED THRESHOLDS MET (hit ratio reported, pending A2)");
}

if (import.meta.main) {
  await runStandalone(testit);
}
