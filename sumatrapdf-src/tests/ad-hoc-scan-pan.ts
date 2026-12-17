// Ad-hoc probe (s103): dragging on a scanned-PDF page must PAN, not drag the
// page image out. Registered in tests/before-release.ts ONLY (ad-hoc rule).
//
// Cases (fixtures committed next to this file; regenerate from sumatrapdf-src/:
//   py -3 tests/ad-hoc-scan-pan-gen.py    — needs PyMuPDF):
//   notext       full-page image, no text    -> pan (s36-az baseline, green before AND after)
//   tiled-ocr    13 strips (~92%) + OCR text -> pan (s103 subject; FAILS pre-fix with
//                "image drag-out prepared" = the fail-before proof)
//   text-figure  text page + 58% figure      -> drag-out kept (s31 regression guard)
//
// Subject-exercised proof: the witness line "[drag] IsFullPageImage(page 1)" is
// logged synchronously by OnMouseLeftButtonDown (Canvas.cpp) on every click over
// an image; the probe asserts its -> 0/-> 1 plus the drag-out/skip witnesses.
//
// Run: bun tests/ad-hoc-scan-pan.ts [--no-build]
import * as fs from "node:fs";
import * as path from "node:path";
import { EXE, runStandalone, tmpPath } from "./util.ts";
import { findCanvas, launchSumatra, waitForFrame } from "./win-automation.ts";
import {
  getClientRect,
  MK_LBUTTON,
  packCoords,
  postMessage,
  sendMessage,
  sleep,
  WM_LBUTTONDOWN,
  WM_LBUTTONUP,
  WM_MOUSEMOVE,
} from "./winapi.ts";

const TESTS_DIR = import.meta.dir;
const EXE_DIR = path.dirname(EXE);
const WM_CLOSE = 0x0010; // not exported by winapi.ts; standard message, not a command id

interface ScanPanCase {
  name: string;
  pdf: string;
  pan: boolean; // expected AFTER the fix: IsFullPageImage -> 1 + "skipped as full-page"
  hasText: boolean; // witness hasText flag (fixture-validity guard: WinAnsi trap / wrong page)
}

const CASES: ScanPanCase[] = [
  { name: "notext", pdf: "ad-hoc-scan-pan-notext.pdf", pan: true, hasText: false },
  { name: "tiled-ocr", pdf: "ad-hoc-scan-pan-tiled-ocr.pdf", pan: true, hasText: true },
  { name: "text-figure", pdf: "ad-hoc-scan-pan-text-figure.pdf", pan: false, hasText: true },
];

function fail(msg: string): never {
  throw new Error(`ad-hoc-scan-pan: ${msg}`);
}

// sumlog.txt next to the exe is TRUNCATED at each startup (ad-hoc-config-iso
// precedent): the whole file is exactly this run. It is deleted before launch so
// a stale log from a previous case can never satisfy an assertion.
function findLog(): string {
  const cands = [path.join(EXE_DIR, "sumlog.txt"), path.join(tmpPath("scan-pan-log"), "sumlog.txt")];
  for (const c of cands) {
    if (fs.existsSync(c)) return c;
  }
  fail(`app log not found (looked in: ${cands.join(", ")})`);
  return "";
}

async function runCase(c: ScanPanCase): Promise<void> {
  const pdf = path.join(TESTS_DIR, c.pdf);
  if (!fs.existsSync(pdf)) {
    fail(`fixture missing: ${pdf} — regenerate: py -3 tests/ad-hoc-scan-pan-gen.py (from sumatrapdf-src/)`);
  }
  const appdata = tmpPath(`scan-pan-appdata-${c.name}`);
  const logPath = path.join(EXE_DIR, "sumlog.txt");
  try {
    fs.rmSync(logPath, { force: true });
  } catch {
    // locked by a zombie instance: findLog + the hasText assertion surface it
  }
  const proc = launchSumatra(["-appdata", appdata, pdf]);
  let frame = 0;
  try {
    frame = await waitForFrame(proc.pid);
    if (!frame) fail(`${c.name}: no frame window`);
    const canvas = findCanvas(frame);
    if (!canvas) fail(`${c.name}: no canvas window`);
    await sleep(2500); // render + settle

    const cr = getClientRect(canvas); // {left,top,right,bottom} — NOT dx/dy (2026-10-09 lesson)
    const cx = Math.round((cr.left + cr.right) / 2);
    const cy = Math.round(cr.top + (cr.bottom - cr.top) * 0.45); // page middle band in any zoom mode

    // hover FIRST: primes the async text-extraction cache (memory trap — a click
    // without prior hover sees NotExtracted and takes the area-rule-only path)
    sendMessage(canvas, WM_MOUSEMOVE, 0, packCoords(cx, cy));
    await sleep(2500);

    // left button down: IsFullPageImage logs its witness synchronously inside
    // OnMouseLeftButtonDown (Canvas.cpp), before any mouse move
    sendMessage(canvas, WM_LBUTTONDOWN, MK_LBUTTON, packCoords(cx, cy));
    await sleep(300);

    const log = fs.readFileSync(findLog(), "utf8");
    const witnesses = log.split("\n").filter((l) => l.includes("[drag] IsFullPageImage(page 1)"));
    if (witnesses.length === 0) {
      fail(`${c.name}: no IsFullPageImage witness — click missed the page image? log tail:\n${log.slice(-600)}`);
    }
    const w = witnesses[witnesses.length - 1].trim();
    const dragOut = log.includes("[drag] image drag-out prepared");
    const skipped = log.includes("[drag] image at pos skipped as full-page");

    // Only move when the PAN path was taken: if drag-out armed, a move would
    // enter the modal OLE drag loop (DoDragDrop) and hang the app — so release
    // immediately instead (the pre-fix behavior is itself the subject).
    if (!dragOut) {
      for (let dy = 20; dy <= 80; dy += 20) {
        sendMessage(canvas, WM_MOUSEMOVE, MK_LBUTTON, packCoords(cx, cy + dy));
        await sleep(60);
      }
      await sleep(300);
    }
    sendMessage(canvas, WM_LBUTTONUP, 0, packCoords(cx, cy + 80));
    await sleep(300);

    const hasText1 = w.includes("hasText=1");
    if (hasText1 !== c.hasText) {
      fail(
        `${c.name}: witness hasText=${hasText1 ? 1 : 0}, expected ${c.hasText ? 1 : 0} — ` +
          `fixture degenerated (WinAnsi trap?) or wrong page clicked: ${w}`,
      );
    }
    if (!c.pan && !dragOut) {
      fail(`${c.name}: s31 figure drag-out NOT armed (witness="${w}")`);
    }
    const pans = w.includes("-> 1") && skipped && !dragOut;
    if (pans !== c.pan) {
      fail(
        `${c.name}: expected ${c.pan ? "PAN (witness -> 1 + 'skipped as full-page', no drag-out)" : "drag-out (witness -> 0 + 'image drag-out prepared')"}` +
          `; got witness="${w}" dragOut=${dragOut} skipped=${skipped}`,
      );
    }
    console.log(`PASS ${c.name}: ${w} | dragOut=${dragOut} skipped=${skipped}`);
  } finally {
    if (frame) {
      postMessage(frame, WM_CLOSE, 0, 0);
      await sleep(1200);
    }
    try {
      proc.kill(); // -appdata isolated instance: safe to kill (AGENTS rule)
    } catch {
      // already exited
    }
  }
}

export async function testit(): Promise<void> {
  for (const c of CASES) {
    await runCase(c);
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
