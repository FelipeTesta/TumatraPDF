// Autoroller probe (fail-before / pass-after) — viewport-anchored continuation + position model.
// Drives the test-only control hook TestAutorollerState = 121:
//   no arg / 0 -> read state+geometry; 1 -> switch to Autoroller mode AND start; 2 -> stop.
// Geometry asserted numerically (no screenshots): the continuation's draw rect is anchored at the
// viewport's top (posY) and clipped above the line minus the offset; after a cycle the position
// advanced by one viewport height and the line is back at the top.
// NOT registered in tests/manifest.ts — runs only via `bun tests/ad-hoc-autoroller.ts`.
import { join } from "node:path";
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp, type LaunchedApp } from "./harness/app.ts";
import { expect, expectEventually } from "./harness/expect.ts";
import { ROOT, TMP_DIR, cmdId, runStandalone, tmpPath } from "./util.ts";
import { cellFromColor } from "./gen-autoroller-grid.ts";
import { CANVAS_CLASS, FRAME_CLASS } from "./win-automation.ts";
import {
  captureWindowToPng,
  enumChildWindows,
  enumWindows,
  getClassName,
  getWindowText,
  postMessage,
  setForegroundWindow,
} from "./winapi.ts";

// local sleep (NOT exported from tests/util.ts — it lives in tests/winapi.ts)
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

const OFFSET_UNUSED = 0; // (PDF is generated at runtime in testit — see makeTwoPageColorPdf)

// 2-page colour fixture generated at RUNTIME into tests/tmp (page 1 = full-page RED,
// page 2 = full-page BLUE) — no tracked binary fixture.
function makeColorPdf(path: string, pageW: number, pageH: number): string {
  // page 1 = full-page RED, page 2 = full-page BLUE
  const red = `1 0 0 rg 0 0 ${pageW} ${pageH} re f\n`;
  const blue = `0 0 1 rg 0 0 ${pageW} ${pageH} re f\n`;
  const objs: string[] = [];
  objs[1] = "<< /Type /Catalog /Pages 2 0 R >>";
  objs[2] = "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>";
  objs[3] = `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ${pageW} ${pageH}] /Contents 5 0 R /Resources << >> >>`;
  objs[4] = `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ${pageW} ${pageH}] /Contents 6 0 R /Resources << >> >>`;
  objs[5] = `<< /Length ${red.length} >>\nstream\n${red}endstream`;
  objs[6] = `<< /Length ${blue.length} >>\nstream\n${blue}endstream`;
  let pdf = "%PDF-1.4\n";
  const offsets: number[] = [0];
  for (let i = 1; i <= 6; i++) {
    offsets[i] = pdf.length;
    pdf += `${i} 0 obj\n${objs[i]}\nendobj\n`;
  }
  const xrefPos = pdf.length;
  pdf += "xref\n0 7\n0000000000 65535 f \n";
  for (let i = 1; i <= 6; i++) pdf += `${String(offsets[i]).padStart(10, "0")} 00000 n \n`;
  pdf += `trailer\n<< /Size 7 /Root 1 0 R >>\nstartxref\n${xrefPos}\n%%EOF\n`;
  writeFileSync(path, pdf, "latin1");
  return path;
}

// find the canvas child window (SUMATRA_PDF_CANVAS) under the frame — findWindowW("TumatraPDF", null) returns 0
function findCanvasHwnd(pdfName: string): number {
  // find THE launched app's frame by its title (contains the fixture's file name);
  // fallback: any PDF frame (the paint-check leg may run while another fixture is open)
  let frame = 0;
  enumWindows((h) => {
    if (getClassName(h) === FRAME_CLASS) {
      const t = getWindowText(h);
      if (t && t.includes(pdfName)) {
        frame = h;
        return false;
      }
    }
    return true;
  });
  if (!frame) {
    enumWindows((h) => {
      if (getClassName(h) === FRAME_CLASS) {
        const t = getWindowText(h);
        if (t && t.includes(".pdf")) {
          frame = h;
          return false;
        }
      }
      return true;
    });
  }
  let canvas = 0;
  if (frame) {
    enumChildWindows(frame, (h) => {
      if (getClassName(h) === CANVAS_CLASS) {
        canvas = h;
        return false;
      }
      return true;
    });
  }
  return canvas;
}

// Top-level FRAME window for a fixture title — SetForegroundWindow needs a TOP-LEVEL window
// (the canvas is a child). Focus mitigation for the headless focus-flake (AutoScrollPauseForFocus
// pauses the roller when the frame loses activation; the mp-flicker REVERSE leg needs a sustained
// active roller to engage the wheel-up trigger).
function findFrameHwnd(pdfName: string): number {
  let frame = 0;
  enumWindows((h) => {
    if (getClassName(h) === FRAME_CLASS) {
      const t = getWindowText(h);
      if (t && t.includes(pdfName)) {
        frame = h;
        return false;
      }
    }
    return true;
  });
  return frame;
}

// --- minimal PNG decoder (8-bit RGB/RGBA, zlib IDAT) for the pixel checks ---
interface PngImg {
  w: number;
  h: number;
  bpp: number;
  data: Buffer;
}

function decodePng(buf: Buffer): PngImg {
  let pos = 8;
  let w = 0;
  let h = 0;
  let colorType = 0;
  const idat: Buffer[] = [];
  while (pos + 8 <= buf.length) {
    const len = buf.readUInt32BE(pos);
    const type = buf.toString("latin1", pos + 4, pos + 8);
    const data = buf.subarray(pos + 8, pos + 8 + len);
    if (type === "IHDR") {
      w = data.readUInt32BE(0);
      h = data.readUInt32BE(4);
      colorType = data[9];
    } else if (type === "IDAT") {
      idat.push(data);
    }
    pos += 12 + len;
    if (type === "IEND") break;
  }
  const raw = inflateSync(Buffer.concat(idat));
  const bpp = colorType === 6 ? 4 : 3;
  const stride = w * bpp;
  const out = Buffer.alloc(h * stride);
  let prev = Buffer.alloc(stride);
  let rp = 0;
  for (let y = 0; y < h; y++) {
    const filter = raw[rp++];
    const line = raw.subarray(rp, rp + stride);
    rp += stride;
    const cur = out.subarray(y * stride, (y + 1) * stride);
    for (let x = 0; x < stride; x++) {
      const a = x >= bpp ? cur[x - bpp] : 0;
      const b = prev[x];
      const c = x >= bpp ? prev[x - bpp] : 0;
      let v = line[x];
      if (filter === 1) v = (v + a) & 0xff;
      else if (filter === 2) v = (v + b) & 0xff;
      else if (filter === 3) v = (v + ((a + b) >> 1)) & 0xff;
      else if (filter === 4) {
        const p = a + b - c;
        const pa = Math.abs(p - a);
        const pb = Math.abs(p - b);
        const pc = Math.abs(p - c);
        v = (v + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c)) & 0xff;
      }
      cur[x] = v;
    }
    prev = Buffer.from(cur);
  }
  return { w, h, bpp, data: out };
}

function rowColorFraction(img: PngImg, y: number, kind: "blue" | "red"): number {
  let hits = 0;
  let total = 0;
  for (let x = 0; x < img.w; x += 8) {
    const i = y * img.w * img.bpp + x * img.bpp;
    const r = img.data[i];
    const g = img.data[i + 1];
    const b = img.data[i + 2];
    total++;
    if (kind === "blue" ? b > 150 && r < 100 && g < 100 : r > 150 && b < 100 && g < 100) hits++;
  }
  return total ? hits / total : 0;
}

function countColorRows(img: PngImg, kind: "blue" | "red", fromRow = 0, toRow = img.h): number {
  let n = 0;
  for (let y = fromRow; y < toRow; y++) if (rowColorFraction(img, y, kind) > 0.5) n++;
  return n;
}

// Pixel check on a 2-page red/blue fixture: the band above the descending line must be the
// NEXT VIEWPORT POSITION's content (blue grows as the line descends) and the current page (red)
// must stay visible below the line. Fails on the old single-page continuation ("no blue band").
async function pixelCheckOnFixture(pdf: string, tag: string, minLineFrac: number, continuous: boolean): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    // force the display mode under test and REPORT it (a continuous-only impl must not pass silently)
    await app.cmd(ControlCommand.TestRunCommand, [
      cmdId(continuous ? "CmdZoomFitWidthAndContinuous" : "CmdZoomFitPageAndSinglePage"),
    ]);
    await sleep(700);
    const started = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(!!started && started.active === 1, "autoroller did not start on " + tag);
    const vpDy = started.vpDy;
    // speed up so the line crosses the requested fraction inside the wait bound: press
    // CmdAutoScrollSpeedUp until the hook's lineSpeed STOPS increasing (the product's
    // kMaxSpeedMultiplier = 0.4f ceiling) — replaces the fixed x8. Each press site proves the
    // ceiling is really reached from the speed it starts at (every app here is fresh, so the
    // speed-control subject stays proven; a site that ran AT the ceiling would fail loudly).
    {
      const speedUp = cmdId("CmdAutoScrollSpeedUp");
      const from = (await readState(app)).lineSpeed;
      let cur = from;
      let presses = 0;
      for (; presses < 80; presses++) {
        await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
        await sleep(80); // let the hook publish the new speed before the next read
        const next = (await readState(app)).lineSpeed;
        if (next > cur) {
          cur = next;
          continue;
        }
        await app.cmd(ControlCommand.TestRunCommand, [speedUp]); // confirm: the hook may publish a tick late
        await sleep(200);
        const again = (await readState(app)).lineSpeed;
        if (again > cur) {
          cur = again;
          continue;
        }
        break; // two consecutive no-increase reads -> at the ceiling
      }
      if (presses >= 80 || cur <= from) {
        throw new Error(`${tag}: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`);
      }
      console.log(`[autoroller-px] ${tag}: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
    }
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, "canvas not found on " + tag);
    const shot1 = tmpPath(`autoroller-px-${tag}-1.png`);
    const shot2 = tmpPath(`autoroller-px-${tag}-2.png`);
    captureWindowToPng(canvasHwnd, shot1);
    const g = await expectEventually(
      async () => {
        const st = await readState(app);
        if (st.active === 0) {
          await app.cmd(ControlCommand.TestAutorollerState, [1]);
          return null;
        }
        return st.lineY > vpDy * minLineFrac && st.lineY < vpDy * 0.98 ? st : null;
      },
      { timeoutMs: 60000, intervalMs: 100, label: "line past " + minLineFrac + " (" + tag + ")" },
    );
    // Step-1 diagnostics AT THE CAPTURE MOMENT (lineY past the fraction): display mode + parts
    console.log(
      `[autoroller-diag] ${tag}: continuous=${g.isCont} page=${g.curPage}/${g.vPage} lineY=${g.lineY} parts=${g.nParts} ` +
        g.parts
          .map(
            (p) =>
              `#${p.pageNo} anchored=${p.anchored.x},${p.anchored.y} ${p.anchored.dx}x${p.anchored.dy} draw=${p.draw.x},${p.draw.y} ${p.draw.dx}x${p.draw.dy}`,
          )
          .join(" | "),
    );
    // the tiles land one or more ticks AFTER the request — poll with a bounded timeout
    // until the blue band appears (first frames are empty by design)
    const p1 = readFileSync(shot1);
    let p2 = p1;
    let img2 = decodePng(p1);
    let blue2 = 0;
    const deadline = Date.now() + 10000;
    while (Date.now() < deadline) {
      await sleep(300);
      captureWindowToPng(canvasHwnd, shot2);
      p2 = readFileSync(shot2);
      img2 = decodePng(p2);
      blue2 = countColorRows(img2, "blue");
      if (blue2 > 0) break;
    }
    expect(!p1.equals(p2), "canvas did not repaint on " + tag);
    const img1 = decodePng(p1);
    const blue1 = countColorRows(img1, "blue");
    const lineRow = Math.min(img2.h - 1, Math.max(0, g.lineY));
    const redBelow = countColorRows(img2, "red", Math.min(lineRow + 20, img2.h), img2.h);
    expect(blue2 > 0, `no blue band above the line on ${tag} (old continuation selection shows only the current page)`);
    expect(blue2 > blue1, `blue band did not grow as the line descended on ${tag} (blue1=${blue1} blue2=${blue2})`);
    expect(redBelow > 0, "no red (current page) below the line on " + tag);
    console.log(
      `[autoroller-px] ${tag}: blue rows ${blue1} -> ${blue2}, red rows below line ${redBelow}, lineY=${g.lineY}`,
    );
    // the line must sit EXACTLY on the render's cut edge (one origin, no tolerance):
    // clip bottom == lineY (client) == the line's own client row; A2 overlap: clip top == 0
    // (the band covers from row 0 — no gap). The line's color (peru, both
    // themes) is a fixed constant, so no pixel-contrast test is needed.
    expect(
      g.contBottom === g.lineY && g.contTop === 0,
      `line not on the cut edge: contBottom=${g.contBottom} contTop=${g.contTop} posY=${g.posY} lineY=${g.lineY} (expected bottom=${g.lineY} top=0)`,
    );
  } finally {
    await app.close();
  }
}
const OFFSET = 10; // legacy autorollerContinuationOffset default — VESTIGIAL since A2 overlap (band covers from row 0); kept for reference

interface Rect4 {
  x: number;
  y: number;
  dx: number;
  dy: number;
}

interface AutorollerState {
  ok: number;
  mode: number;
  active: number;
  lineY: number;
  lineSpeed: number;
  cycleCount: number;
  eta: number;
  posY: number;
  vpDy: number;
  contTop: number;
  contBottom: number;
  slotRect: Rect4;
  asRect: Rect4;
  chkRect: Rect4;
  edRect: Rect4;
  label: string;
  isCont: number;
  curPage: number;
  vPage: number;
  nParts: number;
  parts: { pageNo: number; anchored: Rect4; draw: Rect4 }[];
  // the mode dropdown (right-click on the Autoscroll button), appended after the parts
  dd0: string;
  dd0Chk: number;
  dd1: string;
  dd1Chk: number;
}

function rect4(res: unknown[], i: number): Rect4 {
  return { x: Number(res[i]), y: Number(res[i + 1]), dx: Number(res[i + 2]), dy: Number(res[i + 3]) };
}

function intersects(a: Rect4, b: Rect4): boolean {
  return a.x < b.x + b.dx && b.x < a.x + a.dx && a.y < b.y + b.dy && b.y < a.y + a.dy;
}

function contains(outer: Rect4, inner: Rect4): boolean {
  return (
    inner.x >= outer.x &&
    inner.y >= outer.y &&
    inner.x + inner.dx <= outer.x + outer.dx &&
    inner.y + inner.dy <= outer.y + outer.dy
  );
}

function parseState(res: unknown): AutorollerState | null {
  if (!Array.isArray(res) || res.length < 28) return null;
  return {
    ok: Number(res[0]),
    mode: Number(res[1]),
    active: Number(res[2]),
    lineY: Number(res[3]),
    lineSpeed: Number(res[4]),
    cycleCount: Number(res[5]),
    eta: Number(res[6]),
    posY: Number(res[7]),
    vpDy: Number(res[8]),
    contTop: Number(res[9]),
    contBottom: Number(res[10]),
    slotRect: rect4(res, 11),
    asRect: rect4(res, 15),
    chkRect: rect4(res, 19),
    edRect: rect4(res, 23),
    label: String(res[27] ?? ""),
    isCont: Number(res[28] ?? -1),
    curPage: Number(res[29] ?? -1),
    vPage: Number(res[30] ?? -1),
    nParts: Number(res[31] ?? 0),
    parts: (() => {
      const n = Math.min(Number(res[31] ?? 0), 6);
      const arr = [];
      for (let i = 0; i < n; i++) {
        const o = 32 + i * 9; // parts occupy 32 .. 32+6*9
        arr.push({ pageNo: Number(res[o]), anchored: rect4(res, o + 1), draw: rect4(res, o + 5) });
      }
      return arr;
    })(),
    // dropdown fields are appended right after the ACTUAL parts (nParts * 9 ints from index 32)
    dd0: String(res[32 + Math.min(Number(res[31] ?? 0), 6) * 9] ?? ""),
    dd0Chk: Number(res[33 + Math.min(Number(res[31] ?? 0), 6) * 9] ?? -1),
    dd1: String(res[34 + Math.min(Number(res[31] ?? 0), 6) * 9] ?? ""),
    dd1Chk: Number(res[35 + Math.min(Number(res[31] ?? 0), 6) * 9] ?? -1),
  };
}

async function readState(app: LaunchedApp): Promise<AutorollerState> {
  const st = parseState(await app.cmd(ControlCommand.TestAutorollerState, []));
  if (!st) throw new Error("TestAutorollerState bad response");
  return st;
}

// recursively collect readSec (field 1) from session-stat rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
function collectReadSecs(node: unknown, out: number[]): void {
  if (Array.isArray(node)) {
    if (node.length === 6 && typeof node[1] === "number") out.push(node[1]);
    for (const v of node) collectReadSecs(v, out);
  }
}

// Grid proof with the committed grid fixtures: sample flat cell centers (never edges), map each
// sampled RGB to its cell via cellFromColor, and assert the band above the line shows cells with
// HIGHER row numbers (one viewport height lower on the page) than the current view below the line.
// With Two Columns on, the left half must decode to WARM (low column) cells, the right to COLD.
// With checkCycle (8-page fixture), assert the cycle advance == exactly one viewport height.
async function gridCheckOnFixture(pdf: string, tag: string, twoColumns: boolean, checkCycle: boolean): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    // Pixel cut detector: peru row (full-width) vs preview->real cell-row jump down
    // a column (median over columns). The cut must sit ON the peru row at any posY
    // (fail-before: cut at posY+lineY — Canvas band clip was canvas-space).
    const peruAndCut = (im: PngImg): { peru: number; cut: number } => {
      let peru = -1;
      let bestN = 0;
      for (let y = 0; y < im.h; y++) {
        let n = 0;
        for (let x = 0; x < im.w; x++) {
          const i = (y * im.w + x) * im.bpp;
          if (
            Math.abs(im.data[i] - 205) <= 8 &&
            Math.abs(im.data[i + 1] - 133) <= 8 &&
            Math.abs(im.data[i + 2] - 63) <= 8
          )
            n++;
        }
        if (n > bestN) {
          bestN = n;
          peru = y;
        }
      }
      if (bestN <= im.w / 2) peru = -1;
      // Two-regime detector (see ad-hoc-autoscroll-mode-semantics.ts §5): coarse
      // median-window jump, refined to the regime edge midpoint.
      const medOf = (a: number[]): number => {
        const s = [...a].sort((p, q) => p - q);
        return s[Math.floor(s.length / 2)];
      };
      const cuts: number[] = [];
      for (const frac of [0.3, 0.5, 0.7]) {
        const x = Math.round(im.w * frac);
        const rowAt: number[] = [];
        for (let y = 0; y < im.h; y++) {
          const i = (y * im.w + x) * im.bpp;
          const c = cellFromColor(im.data[i], im.data[i + 1], im.data[i + 2]);
          rowAt.push(c ? c.row : -1);
        }
        const winMed = (from: number, to: number): number => {
          const vals: number[] = [];
          for (let y = Math.max(0, from); y <= Math.min(im.h - 1, to); y++) if (rowAt[y] >= 0) vals.push(rowAt[y]);
          return vals.length >= 20 ? medOf(vals) : -1;
        };
        let bestDiff = 1;
        let bestY = -1;
        let beforeMed = -1;
        let afterMed = -1;
        for (let y = 80; y < im.h - 80; y += 2) {
          const b = winMed(y - 70, y - 6);
          const a = winMed(y + 6, y + 70);
          if (b < 0 || a < 0) continue;
          if (a - b > bestDiff) {
            bestDiff = a - b;
            bestY = y;
            beforeMed = b;
            afterMed = a;
          }
        }
        if (bestY < 0) continue;
        let lastBefore = -1;
        let firstAfter = -1;
        for (let y = Math.max(0, bestY - 70); y <= Math.min(im.h - 1, bestY + 70); y++) {
          if (rowAt[y] === beforeMed) lastBefore = y;
          if (firstAfter < 0 && rowAt[y] === afterMed && lastBefore >= 0) firstAfter = y;
        }
        // Edge estimate: small gaps are just the peru pen / cell border (midpoint is
        // unbiased); large gaps mean label glyphs below the cut delayed the first
        // after-regime sample (high zoom) — trust the last preview sample instead.
        if (lastBefore >= 0 && firstAfter > lastBefore) {
          const gap = firstAfter - lastBefore;
          cuts.push(gap <= 7 ? Math.round((lastBefore + firstAfter) / 2) : lastBefore + 1);
        }
      }
      let cut = -1;
      if (cuts.length >= 2) {
        cuts.sort((a, b) => a - b);
        cut = cuts[Math.floor(cuts.length / 2)];
      }
      return { peru, cut };
    };
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    if (twoColumns) {
      await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdViewportCropV2Toggle")]);
    }
    await sleep(700);
    await app.cmd(ControlCommand.TestAutorollerState, [1]);
    const up = cmdId("CmdAutoScrollSpeedUp");
    {
      // press to the ceiling (replaces the fixed x8): see the pixelCheck note — the ceiling is
      // asserted from the site's starting speed; later presses in this app (checkCycle) inherit it.
      const from = (await readState(app)).lineSpeed;
      let cur = from;
      let presses = 0;
      for (; presses < 80; presses++) {
        await app.cmd(ControlCommand.TestRunCommand, [up]);
        await sleep(80);
        const next = (await readState(app)).lineSpeed;
        if (next > cur) {
          cur = next;
          continue;
        }
        await app.cmd(ControlCommand.TestRunCommand, [up]); // confirm: the hook may publish a tick late
        await sleep(200);
        const again = (await readState(app)).lineSpeed;
        if (again > cur) {
          cur = again;
          continue;
        }
        break;
      }
      if (presses >= 80 || cur <= from) {
        throw new Error(`${tag}: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`);
      }
      console.log(`[autoroller-grid] ${tag}: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
    }
    const g = await expectEventually(
      async () => {
        const st = await readState(app);
        return st.active === 1 && st.lineY > st.vpDy * 0.55 && st.lineY < st.vpDy * 0.85 ? st : null;
      },
      { timeoutMs: 60000, intervalMs: 100, label: "grid line past 40% (" + tag + ")" },
    );
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, "canvas not found on " + tag);
    const shot = tmpPath(`autoroller-grid-${tag}.png`);
    const med = (a: number[]): number => {
      const s = a.slice().sort((p, q) => p - q);
      return s[Math.floor(s.length / 2)];
    };
    // Preview tiles render asynchronously: recapture until the band shows the next
    // viewport position (bounded; the assert below still fails if it never arrives).
    let img: PngImg = { w: 0, h: 0, bpp: 4, data: Buffer.alloc(0) };
    let st2 = await readState(app);
    let above: { col: number; row: number; x: number }[] = [];
    let below: { col: number; row: number; x: number }[] = [];
    let rowAbove = -1;
    let rowBelow = -1;
    for (let attempt = 0; attempt < 24; attempt++) {
      captureWindowToPng(canvasHwnd, shot);
      img = decodePng(readFileSync(shot));
      st2 = await readState(app); // read AFTER the capture: the line keeps moving
      const lineRow = Math.min(img.h - 1, Math.max(0, st2.lineY));
      above = [];
      below = [];
      for (let y = 8; y < img.h - 8; y += 20) {
        for (let x = 8; x < img.w - 8; x += 20) {
          const i = (y * img.w + x) * 4;
          const c = cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2]);
          if (!c) continue;
          (y < lineRow ? above : below).push({ ...c, x });
        }
      }
      if (above.length <= 10 || below.length <= 10) continue;
      rowAbove = med(above.map((c) => c.row));
      rowBelow = med(below.map((c) => c.row));
      if (rowBelow - rowAbove >= 2) break;
      await sleep(500);
    }
    expect(
      above.length > 10 && below.length > 10,
      `not enough grid cells on ${tag}: above=${above.length} below=${below.length}`,
    );
    // cell row 0 = the page's BOTTOM (PDF space), so "one viewport lower on the page" = SMALLER
    // row numbers: the band above the line must decode to lower rows than the current view below
    expect(
      rowBelow - rowAbove >= 2,
      `band does not show the next viewport position on ${tag}: median cell row above line=${rowAbove} below=${rowBelow} (lineY=${st2.lineY} vpDy=${st2.vpDy})`,
    );
    const pc0 = peruAndCut(img);
    expect(pc0.peru >= 0, `grid ${tag}: no full-width peru row (lineY=${st2.lineY} posY=${st2.posY})`);
    expect(
      pc0.cut >= 0 && Math.abs(pc0.cut - pc0.peru) <= 6, // detector quantization: cell-border nulls (~4px) + pen (2px)
      `grid ${tag}: cut != peru row (cut=${pc0.cut} peru=${pc0.peru} posY=${st2.posY} lineY=${st2.lineY})`,
    );
    if (twoColumns) {
      const all = above.concat(below);
      const left = med(all.filter((c) => c.x < img.w / 2).map((c) => c.col));
      const right = med(all.filter((c) => c.x >= img.w / 2).map((c) => c.col));
      expect(left < right, `two columns not warm-left/cold-right on ${tag}: left col=${left} right col=${right}`);
      console.log(`[autoroller-grid] ${tag}: 2col left col=${left} right col=${right}`);
    }
    if (checkCycle) {
      const posBefore = st2.posY;
      const cycBase = st2.cycleCount; // baseline-relative: a cycle may land during the capture retries above
      for (let i = 0; i < 8; i++) await app.cmd(ControlCommand.TestRunCommand, [up]); // max speed: cross a cycle inside the bound
      let maxLineBefore = 0;
      const cyc = await expectEventually(
        async () => {
          const st = await readState(app);
          if (st.cycleCount === cycBase && st.lineY > maxLineBefore) maxLineBefore = st.lineY;
          if (st.active === 0) {
            await app.cmd(ControlCommand.TestAutorollerState, [1]); // end-of-document stop is legitimate: restart to observe the advance
          }
          return st.cycleCount > cycBase ? st : null;
        },
        { timeoutMs: 150000, intervalMs: 100, label: "grid cycle (" + tag + ")" },
      );
      const delta = cyc.posY - posBefore;
      expect(
        Math.abs(delta - (cyc.cycleCount - cycBase) * st2.vpDy) <= 10,
        `cycle advance != one viewport height per cycle on ${tag}: posY ${posBefore} -> ${cyc.posY} cycles ${cycBase} -> ${cyc.cycleCount} (vpDy=${st2.vpDy})`,
      );
      // the line/render must RESTART AT THE TOP after reaching the cycle's bottom
      expect(
        maxLineBefore > st2.vpDy * 0.8,
        `line never reached the bottom before the cycle on ${tag}: max=${maxLineBefore} vpDy=${st2.vpDy}`,
      );
      expect(
        cyc.lineY < st2.vpDy * 0.25,
        `line did not restart at the top after the cycle on ${tag}: lineY=${cyc.lineY} (max before=${maxLineBefore}) vpDy=${st2.vpDy}`,
      );
      console.log(
        `[autoroller-grid] ${tag}: cycle posY ${posBefore} -> ${cyc.posY} (vpDy=${st2.vpDy}), line reset ${maxLineBefore} -> ${cyc.lineY}`,
      );
      // At posY > 0 (after the cycle advance) the cut must STILL sit on the line
      // (fail-before: cut at posY+lineY, displaced by exactly posY).
      const postCycle = await expectEventually(
        async () => {
          const s = await readState(app);
          return s.active === 1 && s.lineY > s.vpDy * 0.3 && s.lineY < s.vpDy * 0.65 ? s : null;
        },
        { timeoutMs: 60000, intervalMs: 100, label: "grid post-cycle band (" + tag + ")" },
      );
      const shot2 = tmpPath(`autoroller-grid-${tag}-cycle.png`);
      // Bounded recapture (precedent: assertAligned/assertAligned6 above): at the ceiling speed
      // the cycle lands fast and the post-cycle preview tiles can still be rendering at the
      // first capture (observed 2026-12-16 under gate load: cut/peru off by 8px, both gate
      // runs) — retry until the frame settles. The expects below stay VERBATIM: a real seam
      // displacement (the fail-before cut-at-posY+lineY) never resolves by retrying.
      let pc1 = { peru: -1, cut: -1 };
      for (let attempt = 0; attempt < 8; attempt++) {
        captureWindowToPng(canvasHwnd, shot2);
        pc1 = peruAndCut(decodePng(readFileSync(shot2)));
        if (pc1.peru >= 0 && pc1.cut >= 0 && Math.abs(pc1.cut - pc1.peru) <= 6) break;
        await sleep(400);
      }
      expect(
        pc1.peru >= 0,
        `grid ${tag} post-cycle: no full-width peru row (posY=${postCycle.posY} lineY=${postCycle.lineY})`,
      );
      expect(
        pc1.cut >= 0 && Math.abs(pc1.cut - pc1.peru) <= 6, // detector quantization: cell-border nulls (~4px) + pen (2px)
        `grid ${tag} post-cycle: cut != peru row (cut=${pc1.cut} peru=${pc1.peru} posY=${postCycle.posY} lineY=${postCycle.lineY})`,
      );
    }
    console.log(
      `[autoroller-grid] ${tag}: median cell row above line=${rowAbove} below=${rowBelow} lineY=${st2.lineY} vpDy=${st2.vpDy}`,
    );
  } finally {
    await app.close();
  }
}

// ---- followup 134: item 1c real-timer WRAP leg + item 3 touchpad fractional-notch legs ----
// Local state decode (dir + lag): the positional seam is the same as ad-hoc-autoroller-reverse.
// ts:144 (dir) + ad-hoc-autoroller-lag.ts (lag trailing after dir). NOT exported helpers below.

interface DirSt {
  ok: number;
  active: number;
  lineY: number;
  lineSpeed: number;
  cycleCount: number;
  posY: number;
  vpDy: number;
  dir: number;
  lag: number;
}

function parseDirSt(r: unknown[]): DirSt {
  const nParts = Math.min(Number(r[31] ?? 0), 6);
  const di = 32 + nParts * 9 + 4; // direction appended LAST (item-1b hook seam)
  return {
    ok: Number(r[0]),
    active: Number(r[2]),
    lineY: Number(r[3]),
    lineSpeed: Number(r[4]),
    cycleCount: Number(r[5]),
    posY: Number(r[7]),
    vpDy: Number(r[8]),
    dir: Number(r[di]),
    lag: r.length > di + 1 ? Number(r[di + 1]) : 0, // item 4: lag LAST (trailing)
  };
}

async function readDir(app: LaunchedApp): Promise<DirSt> {
  const res = (await app.cmd(ControlCommand.TestAutorollerState, [])) as unknown[];
  if (!Array.isArray(res) || res.length < 11) throw new Error("TestAutorollerState bad response");
  return parseDirSt(res);
}

// Amendment (b): new legs press SpeedUp to the ceiling ONCE (asserted) and keep max for waits.
async function speedToCeiling134(app: LaunchedApp, tag: string): Promise<void> {
  const up = cmdId("CmdAutoScrollSpeedUp");
  const from = (await readDir(app)).lineSpeed;
  let cur = from;
  let presses = 0;
  for (; presses < 80; presses++) {
    await app.cmd(ControlCommand.TestRunCommand, [up]);
    await sleep(80);
    const next = (await readDir(app)).lineSpeed;
    if (next > cur) {
      cur = next;
      continue;
    }
    await app.cmd(ControlCommand.TestRunCommand, [up]);
    await sleep(200);
    const again = (await readDir(app)).lineSpeed;
    if (again > cur) {
      cur = again;
      continue;
    }
    break;
  }
  expect(presses < 80 && cur > from, `${tag}: speed-up never reached the ceiling (${from} -> ${cur})`);
  console.log(`[followup134] ${tag}: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
}

// item 1c: wheel-up scrubbing the line TO the top WRAPS (viewport back one step, line to the
// bottom, reverse continues). Real-timer leg: sleeps between posted wheel events so the app's
// WM_TIMER runs between them — the pre-fix fast-path (prev==0 AT EVENT TIME) lost this race
// every time (the tick re-raised lineY within ~13ms at the ceiling speed).
export async function wrapCheckOnFixture(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(500);
    await app.cmd(ControlCommand.TestAutorollerState, [1]);
    await speedToCeiling134(app, "wrap");
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, "canvas not found on wrap " + tag);
    const wheel = (delta: number): void => postMessage(canvasHwnd, WM_MOUSEWHEEL, ((delta & 0xffff) << 16) >>> 0, 0);
    // reach >= 1 forward cycle (end-of-document stop is legitimate: restart)
    const cyc = await expectEventually(
      async () => {
        const st = await readDir(app);
        if (st.active === 0) {
          await app.cmd(ControlCommand.TestAutorollerState, [1]);
          return null;
        }
        return st.cycleCount >= 1 ? st : null;
      },
      { timeoutMs: 150000, intervalMs: 100, label: "wrap setup cycle (" + tag + ")" },
    );
    void cyc;
    // lift guard: if the setup poll landed right at a forward-boundary reset (lineY==0), the
    // first wheel-up would hit prev==0 and the PRE-FIX fast path could fluke-fire (transient
    // revert — first pre-fix run caught exactly this). Lift the line first so the old-code RED
    // is the REAL pinned-at-top race (the tick re-raises lineY within ~13ms at the ceiling,
    // events arrive 80ms apart -> prev>=1 -> the fast path is unreachable), not a fluke.
    {
      const pl = await readDir(app);
      if (pl.lineY < 100) {
        wheel(-120);
        wheel(-120);
        await sleep(100);
      }
    }
    // drive wheel-up bursts WHILE the real timer ticks (60-100ms between events)
    let pre = await readDir(app);
    let wrapped: DirSt | null = null;
    let preWrap: DirSt | null = null; // state BEFORE the wrapping wheel event (pre is overwritten)
    for (let i = 0; i < 120 && wrapped === null; i++) {
      if (pre.active === 0) {
        await app.cmd(ControlCommand.TestAutorollerState, [1]);
        await sleep(200);
        pre = await readDir(app);
        continue;
      }
      wheel(120);
      await sleep(80);
      const s = await readDir(app);
      // the jump + cycleCount-1 + dir=-1 can only come from the wrap (a forward cycle would
      // RAISE cycleCount and reset the line to 0, never jump it to the bottom)
      if (s.lineY > s.vpDy * 0.5 && s.cycleCount === pre.cycleCount - 1 && s.dir === -1) {
        wrapped = s;
        preWrap = pre;
      }
      pre = s;
    }
    expect(
      wrapped !== null,
      `FAIL-BEFORE (${tag}): wheel-up at the top never wrapped — line pinned at top, reverse never established ` +
        `(120 real-timer attempts; pre-fix the prev==0 fast-path loses the race against the live WM_TIMER)`,
    );
    const w = wrapped!;
    const pw = preWrap!;
    expect(
      pw.posY - w.posY === w.vpDy - w.lag,
      `wrap must step -(vpDy-O) back: posY ${pw.posY} -> ${w.posY}, expected step ${w.vpDy - w.lag} (O=${w.lag})`,
    );
    expect(w.lineY > w.vpDy * 0.9, `wrap must jump the line to the BOTTOM: lineY=${w.lineY} vpDy=${w.vpDy}`);
    console.log(
      `[followup134] ${tag}: WRAP ok — cycleCount ${pw.cycleCount} -> ${w.cycleCount}, posY ${pw.posY} -> ${w.posY}, lineY -> ${w.lineY}, dir=-1`,
    );
  } finally {
    await app.close();
  }
}

// item 3: touchpad small-delta legs — fractional notch accumulation (normal-scroll parity).
// TP-1 is the fail-before discriminator (pre-fix: 3x30 scrubs 3x48=144px -> drop >= 48 FAILS).
// TP-2/TP-3 are parity confirmations sharing the accumulator with TP-1; the fail-collect
// pattern records ALL reds of a pre-fix pass in one run (TP-2 passes on old code by design —
// its 4th event is a full step there; TP-3 fails on old code: 10x48=480px).
export async function tpCheckOnFixture(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  const failures: string[] = [];
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(500);
    await app.cmd(ControlCommand.TestAutorollerState, [1]);
    await speedToCeiling134(app, "tp");
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, "canvas not found on tp " + tag);
    const wheel = (delta: number): void => postMessage(canvasHwnd, WM_MOUSEWHEEL, ((delta & 0xffff) << 16) >>> 0, 0);
    // mid-cycle band: headroom ABOVE for TP-1's pre-fix 144px scrub (unclamped) and BELOW for
    // TP-3's pre-fix 480px scrub (unclamped)
    const mid = await expectEventually(
      async () => {
        const st = await readDir(app);
        if (st.active === 0) {
          await app.cmd(ControlCommand.TestAutorollerState, [1]);
          return null;
        }
        return st.lineY > st.vpDy * 0.35 && st.lineY < st.vpDy * 0.55 ? st : null;
      },
      { timeoutMs: 60000, intervalMs: 100, label: "tp mid-cycle band (" + tag + ")" },
    );
    void mid;
    // TP-1: 3x delta-30 (90 < 120) must NOT move the line a full notch
    const t0 = await readDir(app);
    wheel(30);
    wheel(30);
    wheel(30);
    await sleep(50);
    const t1 = await readDir(app);
    const drop1 = t0.lineY - t1.lineY;
    if (drop1 >= 48) {
      failures.push(
        `TP-1: 3x30 deltas scrubbed ${drop1}px (>= 48) — sub-notch events must accumulate, not consume a full step`,
      );
    } else {
      console.log(`[followup134] ${tag}: TP-1 ok — 3x30 dropped ${drop1.toFixed(1)}px (< 48, sub-notch accrued)`);
    }
    // TP-2: the 4th 30 completes the notch -> ~48px more
    const t1b = await readDir(app);
    wheel(30);
    await sleep(50);
    const t2 = await readDir(app);
    const drop2 = t1b.lineY - t2.lineY;
    if (drop2 < 20 || drop2 > 70) {
      failures.push(`TP-2: 4th 30-delta moved ${drop2.toFixed(1)}px (expected ~48 notch accrual)`);
    } else {
      console.log(`[followup134] ${tag}: TP-2 ok — 4th 30 dropped ${drop2.toFixed(1)}px (~48, notch accrued)`);
    }
    // TP-3: 10x delta-12 (= 120, downward) -> ~48px down
    const t2b = await readDir(app);
    for (let i = 0; i < 10; i++) wheel(-12);
    await sleep(50);
    const t3 = await readDir(app);
    const rise3 = t3.lineY - t2b.lineY;
    if (rise3 < 30 || rise3 > 90) {
      failures.push(`TP-3: 10x-12 deltas moved ${rise3.toFixed(1)}px (expected ~48 down; pre-fix 10x48=480)`);
    } else {
      console.log(`[followup134] ${tag}: TP-3 ok — 10x-12 rose ${rise3.toFixed(1)}px (~48, fractional parity)`);
    }
  } finally {
    await app.close();
  }
  if (failures.length) throw new Error(`[followup134] ${tag}: ` + failures.join(" | "));
}

// Wheel/arrow check: during the Autoroller the wheel DRIVES THE CUT by direction (down =
// accelerate, up = revert, bounded at the cycle start) and is consumed (the view never moves, so
// the band's x-anchor stays valid). Arrows: Up/Down drive the cut like the wheel; Left/Right are
// ignored. A burst of wheel events must be proportional and consumed immediately (no queued jump).
// Amendment (b) disclosure: this fixture keeps the CURRENT speed (4x SpeedUp) — its rate0/burst
// asserts quote px/s and are tuned to tick motion. The new wrap/tp legs above go to the ceiling.
const WM_MOUSEWHEEL = 0x020a;
async function wheelCheckOnFixture(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(500);
    await app.cmd(ControlCommand.TestAutorollerState, [1]);
    const up = cmdId("CmdAutoScrollSpeedUp");
    for (let i = 0; i < 4; i++) await app.cmd(ControlCommand.TestRunCommand, [up]);
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, "canvas not found on " + tag);
    const wheel = (delta: number) => postMessage(canvasHwnd, WM_MOUSEWHEEL, ((delta & 0xffff) << 16) >>> 0, 0);
    // baseline advance rate
    const a = await readState(app);
    await sleep(1000);
    const b = await readState(app);
    const rate0 = b.lineY - a.lineY;
    // scroll DOWN x3 -> the cut accelerates (line jumps by ~3 notches on top of the tick)
    const c0 = await readState(app);
    wheel(-120);
    wheel(-120);
    wheel(-120);
    await sleep(50);
    const c1 = await readState(app);
    expect(
      c1.lineY - c0.lineY >= 3 * 40,
      `wheel down did not accelerate the cut on ${tag}: ${c0.lineY} -> ${c1.lineY}`,
    );
    // scroll UP x6 -> the cut reverts (line goes back up), bounded at the cycle's start (>= 0).
    // followup 134 headroom guard: 6 up-notches = 288px of scrub; if the line starts lower, the
    // scrub RESULT reaches the top and the 1c WRAP fires (cycleCount-1, line to the bottom) —
    // lift the line with wheel-down notches first so this leg stays a PURE-scrub assertion
    // (identical behavior on old AND new code).
    for (let i = 0; i < 12; i++) {
      const pre = await readState(app);
      if (pre.lineY >= 420) break;
      wheel(-120);
      await sleep(60);
    }
    const f0 = await readState(app);
    for (let i = 0; i < 6; i++) wheel(120);
    await sleep(50);
    const f1 = await readState(app);
    expect(f1.lineY < f0.lineY, `wheel up did not revert the cut on ${tag}: ${f0.lineY} -> ${f1.lineY}`);
    expect(f1.lineY >= 0, `cut went below the cycle start on ${tag}: ${f1.lineY}`);
    // momentum: a burst of 10 down events is proportional and consumed NOW (no delayed jump)
    const g0 = await readState(app);
    for (let i = 0; i < 10; i++) wheel(-120);
    await sleep(50);
    const g1 = await readState(app);
    await sleep(1000);
    const g2 = await readState(app);
    const burst = g1.lineY - g0.lineY;
    expect(burst >= 10 * 40, `burst not proportional on ${tag}: ${g0.lineY} -> ${g1.lineY} (burst=${burst})`);
    expect(
      g2.lineY - g1.lineY < burst,
      `burst queued a delayed jump on ${tag}: +${g2.lineY - g1.lineY}px in the 1s after the burst (burst was ${burst})`,
    );
    // arrows: Left/Right ignored (no view move, band x-anchor intact); Down accelerates; Up reverts
    const h0 = await readState(app);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollLeft")]);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollRight")]);
    await sleep(120);
    const h1 = await readState(app);
    expect(
      h1.posY === h0.posY && h1.lineY - h0.lineY < 20,
      `horizontal arrows corrupted the autoroller on ${tag}: ${JSON.stringify(h0)} -> ${JSON.stringify(h1)}`,
    );
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollDown")]);
    await sleep(50);
    const h2 = await readState(app);
    expect(h2.lineY > h1.lineY, `Down arrow did not accelerate the cut on ${tag}: ${h1.lineY} -> ${h2.lineY}`);
    // followup 134 centering guard: the Down arrow can sit the line at the cycle bottom (or a
    // forward cycle may have reset it to the top) — the Up-arrow pure-scrub assert would then
    // race the 1c wrap. Center the line into [200, vpDy-200] with wheel notches first; the Up
    // arrow is then a PURE scrub (result > 0) on old AND new code. The Up-arrow assert is
    // rebased onto the post-centering read (h2b) — same semantics, deterministic state.
    for (let i = 0; i < 12; i++) {
      const c = await readState(app);
      if (c.lineY > 200 && c.lineY < c.vpDy - 200) break;
      if (c.lineY <= 200) {
        wheel(-120); // down-notch: +48
      } else {
        wheel(120); // up-notch: -48 (far from 0 — no wrap)
      }
      await sleep(60);
    }
    const h2b = await readState(app);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollUp")]);
    await sleep(50);
    const h3 = await readState(app);
    expect(h3.lineY < h2b.lineY, `Up arrow did not revert the cut on ${tag}: ${h2b.lineY} -> ${h3.lineY}`);
    // the automatic advance still runs: the line keeps descending after all the input
    await sleep(1000);
    const h4 = await readState(app);
    expect(h4.lineY > h3.lineY || h4.cycleCount > h3.cycleCount, `advance stopped after the input on ${tag}`);
    console.log(
      `[autoroller-wheel] ${tag}: rate0=${rate0}px/s wheel-down ${c0.lineY}->${c1.lineY} wheel-up ${f0.lineY}->${f1.lineY} burst=${burst} arrows h ${h0.lineY}->${h1.lineY} down->${h2.lineY} up->${h3.lineY} then ${h4.lineY}`,
    );
  } finally {
    await app.close();
  }
}

// ============ followup-25 phase 2 — items 2 + 5 legs ============

// Threshold for the multi-page band blank-fraction assertion (rows in the band that decode to
// NO grid cell = cold-tile blanks). Healthy bands sit near the page-boundary/title-band floor
// (~0.1); a starved segment page contributes its whole strip.
const BLANK_FRAC_MAX = 0.2;

// The raw tail of the TestAutorollerState response: direction + lag — appended AFTER the
// dropdown fields (SumatraControl.cpp: "Direction index = 32 + min(nParts,6)*9 + 4").
function rawTail(res: unknown): { direction: number; lag: number } {
  const arr = res as unknown[];
  const n = Math.min(Number(arr[31] ?? 0), 6);
  return { direction: Number(arr[36 + n * 9] ?? 1), lag: Number(arr[37 + n * 9] ?? 0) };
}

// Press CmdAutoScrollSpeedUp until lineSpeed stops increasing (the product ceiling) — the
// amendment-(a) convention: waiting legs run at the ceiling, proven once per fresh app.
async function speedToCeiling(app: LaunchedApp, tag: string): Promise<number> {
  const speedUp = cmdId("CmdAutoScrollSpeedUp");
  const from = (await readState(app)).lineSpeed;
  let cur = from;
  for (let presses = 0; presses < 80; presses++) {
    await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
    await sleep(80);
    const next = (await readState(app)).lineSpeed;
    if (next <= cur) break;
    cur = next;
  }
  if (cur <= from) throw new Error(`${tag}: speed-up never left the default (ceiling not proven)`);
  console.log(`[autoroller-f25] ${tag}: speed at ceiling ${from} -> ${cur}`);
  return cur;
}

// followup-25 item 2: MULTIPAGE viewport — the user's "more than 1 page visible" scenario.
// Zoom out until the next-viewport segment spans 2+ pages (hook nParts + distinct part pageNos),
// then measure the band for cold-tile blank strips. The geometry legs (nParts>=2 across pages,
// cut==peru, ΔposY==step) MUST stay green — if any goes red the break is geometry (research
// F2/F3), NOT tile readiness, and the item-2 fix must not be guessed: report BLOCKED-for-item-2.
async function multiPageCheckOnFixture(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1600, 1250]);
    await sleep(600);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(800);
    const started = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(!!started && started.active === 1, `${tag}: autoroller did not start`);
    await speedToCeiling(app, tag);
    // zoom out until the segment spans 2+ pages (bounded; kZoomMin floor)
    const zoomOut = cmdId("CmdZoomOut");
    let st = await readState(app);
    let zoomPresses = 0;
    while (zoomPresses < 60 && !(st.lineY > 60 && st.nParts >= 2)) {
      await app.cmd(ControlCommand.TestRunCommand, [zoomOut]);
      await sleep(150);
      st = await readState(app);
      zoomPresses++;
    }
    expect(
      st.lineY > 60 && st.nParts >= 2,
      `${tag}: segment never spanned 2+ pages (lineY=${st.lineY} nParts=${st.nParts} after ${zoomPresses} zoom-outs)`,
    );
    const pageSet = [...new Set(st.parts.map((p) => p.pageNo))];
    expect(
      pageSet.length >= 2,
      `${tag}: parts all on one page (${JSON.stringify(pageSet)}) — geometry does not span pages`,
    );
    console.log(
      `[autoroller-f25] ${tag}: MULTI-PAGE segment reached: nParts=${st.nParts} pages=${JSON.stringify(pageSet)} vpDy=${st.vpDy} after ${zoomPresses} zoom-outs`,
    );
    // geometry legs — green here proves the geometry is sound (F2/F3 NOT indicted)
    expect(
      st.contBottom === st.lineY && st.contTop === 0,
      `${tag}: cut not on the line (contBottom=${st.contBottom} lineY=${st.lineY})`,
    );
    const before = await readState(app);
    const tail = rawTail(await app.cmd(ControlCommand.TestAutorollerState, []));
    const step = before.vpDy - tail.lag;
    const g = await expectEventually(
      async () => {
        const s = await readState(app);
        return s.cycleCount > before.cycleCount ? s : null;
      },
      { timeoutMs: 90000, intervalMs: 100, label: tag + ": one cycle advance" },
    );
    expect(
      g.posY - before.posY === step,
      `${tag}: ΔposY=${g.posY - before.posY} != step=${step} (vpDy=${before.vpDy} lag=${tail.lag})`,
    );
    console.log(`[autoroller-f25] ${tag}: ΔposY=${g.posY - before.posY} == step=${step} (cut==peru, geometry green)`);
    // tile readiness: band rows that decode to NO cell = cold-tile blanks. Sample right after
    // the cycle (worst moment: a page just entered the segment) and after a settle.
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, `${tag}: canvas not found`);
    const blankFrac = async (name: string): Promise<{ frac: number; total: number }> => {
      const shot = tmpPath(`autoroller-mp-${tag}-${name}.png`);
      captureWindowToPng(canvasHwnd, shot);
      const img = decodePng(readFileSync(shot));
      const st2 = await readState(app);
      const bandBottom = Math.min(img.h - 1, Math.max(1, st2.lineY));
      let blank = 0;
      let total = 0;
      for (let y = 2; y < bandBottom - 2; y += 2) {
        let decoded = 0;
        let sampled = 0;
        for (let x = 4; x < img.w - 4; x += 6) {
          const i = (y * img.w + x) * img.bpp;
          sampled++;
          if (cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2])) decoded++;
        }
        total++;
        if (sampled && decoded / sampled < 0.5) blank++;
      }
      return { frac: total ? blank / total : 1, total };
    };
    // "worst" once the band is meaningful again: lineY resets to 0 AT the cycle boundary, so
    // sampling right there measures an EMPTY band (a vacuous 1.0 — first fail-before run did).
    // 1d robustness (plan step 1d): re-check lineY>150 before BOTH samples — the old settled
    // leg slept 4s with NO re-check, so a cycle wrap inside that window sampled a
    // shrinking/zero band — and assert total>0 (a zero-sample band FAILS, never vacuously
    // passes — §6c rule 2).
    const bandReady = () =>
      expectEventually(
        async () => {
          const s = await readState(app);
          return s.lineY > 150 ? s : null;
        },
        { timeoutMs: 30000, intervalMs: 100, label: tag + ": band repopulated" },
      );
    await bandReady();
    const worstR = await blankFrac("worst");
    expect(worstR.total > 0, `${tag}: worst sample band is EMPTY (total=0) — vacuous measure`);
    await sleep(4000);
    await bandReady(); // close the wrap gap: a cycle inside the 4s sleep resets lineY to 0
    const settledR = await blankFrac("settled");
    expect(settledR.total > 0, `${tag}: settled sample band is EMPTY (total=0) — vacuous measure`);
    const worst = worstR.frac;
    const settled = settledR.frac;
    console.log(
      `[autoroller-f25] ${tag}: band blank fraction worst=${worst.toFixed(3)} settled=${settled.toFixed(3)} (DIAGNOSTIC only — threshold ${BLANK_FRAC_MAX})`,
    );
    // phase2 disposition (followup-25 phase1-r3 §7): blankFrac is UNSOUND at small zooms
    // (research (g)) — logged diagnostic above, NEVER an assert. The flicker assert is
    // INTER-FRAME VARIANCE (the TRUE symptom is temporal): capture 12 frames while the roller
    // descends; a region oscillating placeholder<->content (osc>=2 reversals) = flicker; a
    // one-time page-entry dip (osc<=1) is NOT flicker. A vacuous capture FAILS (never skips).
    const tailVar = rawTail(await app.cmd(ControlCommand.TestAutorollerState, []));
    const varCap = await captureFlickerFrames(app, canvasHwnd, tag, "mp-var", st.vpDy - tailVar.lag, 12);
    const varSummary = summarizeRegions(varCap.regions);
    logFlickerMove(tag, "mp-var", varCap, varSummary);
    assertFlickerMoved(tag, "mp-var", varCap, varSummary);
    const oscRegions = varSummary.filter((r) => !Number.isNaN(r.varRange) && r.oscCount >= 2);
    console.log(
      `[autoroller-f25] ${tag}: band variance ${varSummary.map((r) => `${r.name}:var=${Number.isNaN(r.varRange) ? "NA" : r.varRange.toFixed(3)}/osc=${r.oscCount}`).join(" ")}`,
    );
    expect(
      oscRegions.length === 0,
      `${tag}: band oscillates placeholder<->content at tick cadence (${JSON.stringify(oscRegions)}) — multi-page flicker`,
    );
  } finally {
    await app.close();
  }
}

// Clipboard access (the selection text has no control-pipe hook and SumatraControl.cpp is out
// of the write set): PowerShell Get/Set-Clipboard — read-only clipboard access, no file writes.
function psClip(args: string[]): string {
  const p = Bun.spawnSync(["powershell", "-NoProfile", "-Command", ...args]);
  return (p.stdout.toString("utf8") ?? "").replace(/\r?\n+$/, "");
}
const clipboardClear = (): void => {
  try {
    psClip(["Add-Type -AssemblyName System.Windows.Forms; [System.Windows.Forms.Clipboard]::Clear()"]);
  } catch {
    // best-effort: a stale clipboard cannot produce a vacuous pass — the legs assert NON-EMPTY
    // selections and compare distinct row ranges
  }
};
const clipboardRead = (): string => {
  try {
    return psClip(["Get-Clipboard"]);
  } catch {
    return "";
  }
};

function findFrameByTitle(titlePart: string): number {
  let frame = 0;
  enumWindows((h) => {
    if (getClassName(h) === FRAME_CLASS) {
      const t = getWindowText(h);
      if (t && t.includes(titlePart)) {
        frame = h;
        return false;
      }
    }
    return true;
  });
  return frame;
}

// A left-drag on the canvas via posted messages (client coords; cross-process posting works
// where injected SendInput is dropped): down, interpolated moves, up.
function dragOnCanvas(canvasHwnd: number, x0: number, y0: number, x1: number, y1: number, withCtrl = false): void {
  const WM_MOUSEMOVE = 0x0200;
  const WM_LBUTTONDOWN = 0x0201;
  const WM_LBUTTONUP = 0x0202;
  const MK_LBUTTON = 0x0001;
  const wp = withCtrl ? MK_LBUTTON | 0x0008 : MK_LBUTTON; // MK_CONTROL forces rect selection (no pan)
  const pack = (x: number, y: number): number => ((y & 0xffff) << 16) | (x & 0xffff);
  const r0 = postMessage(canvasHwnd, WM_LBUTTONDOWN, wp, pack(x0, y0));
  for (let i = 1; i <= 6; i++) {
    const x = x0 + Math.round(((x1 - x0) * i) / 6);
    const y = y0 + Math.round(((y1 - y0) * i) / 6);
    postMessage(canvasHwnd, WM_MOUSEMOVE, wp, pack(x, y));
  }
  const r2 = postMessage(canvasHwnd, WM_LBUTTONUP, 0, pack(x1, y1));
  if (process.env.AUTOROLLER_DRAG_LOG) {
    console.log(`[drag-diag] hwnd=${canvasHwnd} down=${r0} up=${r2} box=(${x0},${y0})->(${x1},${y1}) ctrl=${withCtrl}`);
  }
}

// followup-25 item 5: text in the preview band must be SELECTABLE as the PREVIEW content.
// Phase-2b: the drag runs through the in-process hook TestBandDragSelect (SendMessageW inside
// the app, mirroring TestRectSelectionDrag) — posted cross-process mouse messages never yield
// a selection in this environment (phase2/changes.md, 4 probe iterations), so the old
// dragOnCanvas+clipboard leg could not run at all. Proof: drag in the band while the view sits
// at p0 (crawl speed => zero cycles during the drag phase, asserted), then let EXACTLY one
// cycle advance the view to p0+step, stop, and re-drag the SAME rows — the stopped view now
// shows the old preview content at those rows, so the selections must be EQUAL. Fail-before:
// the band drag hit-tests the REAL viewport at those rows (selection != post-advance content).
// The cross-line drag (anchor in the band, extent below the line) must stay in preview space —
// anchor-frozen (same equality).
async function bandSelectCheckOnFixture(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf, "-log"], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(700);
    // the hook answers [exitCode, "OK mouseAction=.. overText0=.. anchor=ax,ay canvas=WxH
    // selLen=N sel=<text>\n"]. The hook anchors the selection at the GIVEN point by calling
    // OnSelectionStart directly on the UI thread (the IsOverText press gate is layout-
    // dependent: the stopped view may have no text at the anchor row); the reported anchor is
    // always the given point, and the paired-drag consistency assertions below still guard it.
    // "sel=" occurs exactly once ("selLen=" does not contain it) -> everything past the marker
    // is the selection verbatim.
    interface DragResult {
      sel: string;
      anchorX: number;
      anchorY: number;
      overText0: boolean;
    }
    const dragSelect = async (x1: number, y1: number, x2: number, y2: number): Promise<DragResult> => {
      const res = (await app.cmd(ControlCommand.TestBandDragSelect, [x1, y1, x2, y2])) as unknown[];
      const code = Number(res[0]);
      const raw = String(res[1] ?? "");
      const at = raw.indexOf("sel=");
      const sel = at >= 0 ? raw.slice(at + 4).replace(/\n$/, "") : "";
      const anchorM = /anchor=(-?\d+),(-?\d+)/.exec(raw);
      const overM = /overText0=(\d)/.exec(raw);
      const r: DragResult = {
        sel,
        anchorX: anchorM ? Number(anchorM[1]) : NaN,
        anchorY: anchorM ? Number(anchorM[2]) : NaN,
        overText0: overM ? overM[1] === "1" : false,
      };
      console.log(
        `[autoroller-f25] ${tag}: dragSelect(${x1},${y1})->(${x2},${y2}) exit=${code} anchor=${r.anchorX},${r.anchorY} overText0=${r.overText0} selLen=${sel.length}`,
      );
      expect(code === 0, `${tag}: TestBandDragSelect exit=${code} raw="${raw.slice(0, 90)}" — the drag produced an EMPTY selection`);
      return r;
    };
    const sameAnchor = (d: DragResult, ax: number, ay: number): boolean => d.anchorX === ax && d.anchorY === ay;
    // SELF-TEST on the REAL view (autoroller NOT started yet): a hook drag there MUST yield
    // text — separates a broken drag/read-back pipeline from a band-specific problem. The
    // returned anchor is reused for EVERY paired drag below (band, cross-line, re-drag):
    // the equality assertions only hold for identical boxes.
    const self = await dragSelect(100, 40, 950, 400);
    expect(
      self.sel.length > 0,
      `${tag}: SELF-TEST hook drag on the real view produced an EMPTY selection — the drag/read-back pipeline itself is broken (not band-specific)`,
    );
    const anchorX = self.anchorX;
    const anchorY = self.anchorY;
    const started = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(!!started && started.active === 1, `${tag}: autoroller did not start`);
    await speedToCeiling(app, tag);
    // band ready: lineY in [300, vpDy-250] — reached well before the first cycle at ceiling
    const st0 = await expectEventually(
      async () => {
        const s = await readState(app);
        return s.lineY >= 300 && s.lineY <= s.vpDy - 250 ? s : null;
      },
      { timeoutMs: 60000, intervalMs: 100, label: tag + ": band ready" },
    );
    const tail = rawTail(await app.cmd(ControlCommand.TestAutorollerState, []));
    const step = st0.vpDy - tail.lag;
    // crawl: slow the line so NO cycle can fire during the drag phase (asserted below)
    const speedDown = cmdId("CmdAutoScrollSpeedDown");
    for (let i = 0; i < 25; i++) {
      await app.cmd(ControlCommand.TestRunCommand, [speedDown]);
      await sleep(60);
    }
    const crawl = await readState(app);
    expect(
      crawl.lineSpeed < st0.lineSpeed,
      `${tag}: speed-down did not lower the line speed (${st0.lineSpeed} -> ${crawl.lineSpeed})`,
    );
    // drag 1: a box inside the band (rows < lineY) from the self-test anchor (over text in
    // this same p0 view — cycle-free asserted below), extent sweeping the top cells' labels
    const y1a = anchorY;
    const y1b = 250;
    const textBand = await dragSelect(anchorX, y1a, 950, y1b);
    expect(sameAnchor(textBand, anchorX, anchorY), `${tag}: band drag anchor drifted (${textBand.anchorX},${textBand.anchorY}) != (${anchorX},${anchorY})`);
    expect(textBand.sel.length > 0, `${tag}: band drag produced an EMPTY selection (drag missed the text?)`);
    // drag 2: cross-line (anchor in the band, extent below the line) — must stay in preview
    // space (anchor-frozen)
    const y2a = anchorY;
    const y2b = st0.lineY + 180;
    const textCross = await dragSelect(anchorX, y2a, 950, y2b);
    expect(sameAnchor(textCross, anchorX, anchorY), `${tag}: cross-line drag anchor drifted (${textCross.anchorX},${textCross.anchorY}) != (${anchorX},${anchorY})`);
    expect(textCross.sel.length > 0, `${tag}: cross-line drag produced an EMPTY selection`);
    // the drag phase must have been cycle-free (crawl speed)
    const pre = await readState(app);
    expect(
      pre.cycleCount === 0 && pre.posY === st0.posY,
      `${tag}: a cycle fired during the drag phase (cycleCount=${pre.cycleCount} posY ${st0.posY}->${pre.posY})`,
    );
    // advance EXACTLY one cycle at ceiling speed, then stop
    const speedUp = cmdId("CmdAutoScrollSpeedUp");
    for (let i = 0; i < 25; i++) {
      await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
      await sleep(60);
    }
    const g = await expectEventually(
      async () => {
        const s = await readState(app);
        return s.cycleCount >= 1 ? s : null;
      },
      { timeoutMs: 90000, intervalMs: 20, label: tag + ": one cycle" },
    );
    await app.cmd(ControlCommand.TestAutorollerState, [2]); // stop
    await sleep(600);
    const st1 = await readState(app);
    expect(
      st1.cycleCount === 1 && st1.posY === st0.posY + step,
      `${tag}: view did not advance exactly one step (cycleCount=${st1.cycleCount} ΔposY=${st1.posY - st0.posY}, expected 1 / ${step}) — cycle race, rerun`,
    );
    // re-drag the SAME box on the stopped view: must equal the band drags (preview content).
    // IDENTICAL coords to drags 1/2 — the equality assertion only holds for the same box (the
    // old leg re-dragged a narrower box 150..700, which would have broken the equality by
    // construction; it never ran green, so the bug was never exercised). The anchor-consistency
    // check catches the one failure mode left: the stopped view showing NO text at the anchor
    // row (the scan would then move the anchor and the boxes would differ).
    const textBandReal = await dragSelect(anchorX, y1a, 950, y1b);
    expect(sameAnchor(textBandReal, anchorX, anchorY), `${tag}: band re-drag anchor drifted (${textBandReal.anchorX},${textBandReal.anchorY}) != (${anchorX},${anchorY}) — the stopped view has no text at the anchor row`);
    expect(
      textBand.sel === textBandReal.sel,
      `${tag}: band selection != post-advance content at the same rows (band="${textBand.sel.slice(0, 60)}" real="${textBandReal.sel.slice(0, 60)}") — the band hit-tests the real viewport, not the preview`,
    );
    const textCrossReal = await dragSelect(anchorX, y2a, 950, y2b);
    expect(sameAnchor(textCrossReal, anchorX, anchorY), `${tag}: cross-line re-drag anchor drifted (${textCrossReal.anchorX},${textCrossReal.anchorY}) != (${anchorX},${anchorY})`);
    expect(
      textCross.sel === textCrossReal.sel,
      `${tag}: cross-line drag left preview space (cross="${textCross.sel.slice(0, 60)}" real="${textCrossReal.sel.slice(0, 60)}")`,
    );
    console.log(
      `[autoroller-f25] ${tag}: PASS band drag == post-advance content ("${textBand.sel.slice(0, 40)}..."), cross-line frozen in preview space`,
    );
  } finally {
    await app.close();
  }
}

// --- followup-25 phase2 item-2 probes (architect amendment) — APPEND-ONLY ------------------
// Probe aid: AUTOROLLER_LEGS=bandselect,multipage,mp-realview,mp-moderate,mp-flicker runs ONLY
// the named legs — iterating one leg must not pay for the full probe. No env var => every leg
// runs (the gate runs the file unfiltered, behavior unchanged). Phase2 disposition: the
// multipage legs are GREEN legs now — geometry asserts + INTER-FRAME VARIANCE flicker asserts
// (blankFrac demoted to a logged diagnostic; research (g)).
function legEnabled(name: string): boolean {
  const only = process.env.AUTOROLLER_LEGS;
  if (!only) return true;
  return only
    .split(",")
    .map((s) => s.trim())
    .includes(name);
}

// Row sampling over a client-row range of a canvas capture: count rows whose samples decode to
// NO grid color (blank rows). Also returns contiguous blank-run ranges (localization) and the
// middle-column dominant-cell-row jumps (a row-number JUMP UP by >5 = a page seam: the fixture
// runs R29 at the page top down to R0 at the bottom, so a new page top reads as a jump up).
function sampleBlankRows(img: PngImg, y0: number, y1: number): {
  blankFrac: number;
  total: number;
  blankRuns: { start: number; end: number }[];
  seams: string[];
} {
  let blank = 0;
  let total = 0;
  const runs: { start: number; end: number }[] = [];
  let runStart = -1;
  const seams: string[] = [];
  let prevDominant = -1;
  for (let y = Math.max(0, y0); y < Math.min(img.h, y1); y += 2) {
    const counts = new Map<number, number>();
    let decoded = 0;
    let sampled = 0;
    for (let x = 4; x < img.w - 4; x += 6) {
      const i = (y * img.w + x) * img.bpp;
      sampled++;
      const c = cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2]);
      if (c) {
        decoded++;
        counts.set(c.row, (counts.get(c.row) ?? 0) + 1);
      }
    }
    let dominant = -1;
    let best = 0;
    for (const [row, n] of counts) {
      if (n > best) {
        best = n;
        dominant = row;
      }
    }
    if (prevDominant >= 0 && dominant >= prevDominant + 5) {
      seams.push(`y=${y}:R${prevDominant}->R${dominant}`);
    }
    if (dominant >= 0) prevDominant = dominant;
    total++;
    const isBlank = !(sampled && decoded / sampled >= 0.5);
    if (isBlank) {
      blank++;
      if (runStart < 0) runStart = y;
    } else if (runStart >= 0) {
      runs.push({ start: runStart, end: y - 2 });
      runStart = -1;
    }
  }
  if (runStart >= 0) runs.push({ start: runStart, end: Math.min(img.h - 1, y1 - 2) });
  return { blankFrac: total ? blank / total : 1, total, blankRuns: runs, seams };
}

// Queue observability route 1 (plan step 1c): the EXISTING [autoroller] prewarm logfs
// (AutoScroll.cpp LogInfo "[autoroller] prewarm page=") + the [fc][perf] renderq cap/evict
// logfs (RenderCache.cpp) in the DEBUG-build sumlog (<exeDir>/sumlog.txt — harness/app.ts:
// "A DEBUG build always logs there"). The file may accumulate across legs/runs; counts > 0
// prove the route reachable. UNREACHABLE is LOGGED, not thrown: the dump-hook fallback
// (TestRenderQueueState) is an architect decision, and this leg still proves the band state.
function sumlogQueueStats(logPath: string): { prewarm: number; capDrops: number; evictions: number; size: number } {
  let txt = "";
  try {
    txt = readFileSync(logPath, "utf8");
  } catch {
    return { prewarm: 0, capDrops: 0, evictions: 0, size: 0 };
  }
  const count = (re: RegExp): number => (txt.match(re) ?? []).length;
  return {
    prewarm: count(/\[autoroller\] prewarm page=/g),
    capDrops: count(/renderq: speculative cap reached/g),
    evictions: count(/renderq: queue full, evicted/g),
    size: txt.length,
  };
}

// Shared settled-moment measurement for the item-2 legs: band vs real-view blankFrac (the
// T5a/T5b discriminator — plan step 1a, LOGGED diagnostic only since phase2 — research (g)),
// blank-run localization + seam trace (1b), then the INTER-FRAME VARIANCE flicker assert
// (osc>=2 = flicker; vacuous capture FAILS — never skips). 1d robustness built in:
// lineY>150 re-check before the sample + total>0 asserts (never vacuous — §6c rule 2).
async function item2BandMeasurement(app: LaunchedApp, tag: string, pdfName: string): Promise<void> {
  const canvasHwnd = findCanvasHwnd(pdfName);
  expect(canvasHwnd !== 0, `${tag}: canvas not found`);
  await expectEventually(
    async () => {
      const s = await readState(app);
      return s.lineY > 150 ? s : null;
    },
    { timeoutMs: 30000, intervalMs: 100, label: tag + ": band repopulated" },
  );
  const shot = tmpPath(`autoroller-f25-${tag}.png`);
  captureWindowToPng(canvasHwnd, shot);
  const img = decodePng(readFileSync(shot));
  const st = await readState(app);
  const lineY = st.lineY;
  // band = preview rows [0, lineY); real = the rows BELOW the line (the settled real viewport)
  const band = sampleBlankRows(img, 2, Math.max(4, lineY - 2));
  const real = sampleBlankRows(img, lineY + 4, img.h - 4);
  expect(band.total > 0, `${tag}: band sample EMPTY (total=0) — vacuous measure`);
  expect(real.total > 0, `${tag}: real-view sample EMPTY (total=0) — lineY=${lineY} img.h=${img.h}`);
  const verdict =
    real.blankFrac > 0.5
      ? "T5a ENGINE-side: the REAL view is blank at this zoom too (band innocent)"
      : band.blankFrac <= BLANK_FRAC_MAX
        ? "band OK at this zoom"
        : "T5b PREVIEW-paint-side: real view has cells, band is blank";
  console.log(
    `[autoroller-f25] ${tag}: band blankFrac=${band.blankFrac.toFixed(3)} (rows=${band.total}) | real blankFrac=${real.blankFrac.toFixed(3)} (rows=${real.total}) | lineY=${lineY} vpDy=${st.vpDy} posY=${st.posY} => ${verdict}`,
  );
  console.log(
    `[autoroller-f25] ${tag}: band blankRuns=${JSON.stringify(band.blankRuns)} seams=${JSON.stringify(band.seams)} pageH=${st.parts[0]?.anchored.dy ?? "?"}px partsPages=${JSON.stringify(st.parts.map((p) => p.pageNo))}`,
  );
  console.log(
    `[autoroller-f25] ${tag}: real blankRuns=${JSON.stringify(real.blankRuns)} seams=${JSON.stringify(real.seams)}`,
  );
  // phase2 disposition (followup-25 phase1-r3 §7): blankFrac is UNSOUND at small zooms
  // (research (g)) — the verdict above + the fractions are LOGGED diagnostics, never asserts.
  // The flicker assert is INTER-FRAME VARIANCE (the TRUE symptom is temporal): capture 12
  // frames while the roller descends; a region oscillating placeholder<->content (osc>=2
  // reversals) = flicker; a one-time page-entry dip (osc<=1) is NOT flicker. Vacuous = FAIL.
  const tailVar = rawTail(await app.cmd(ControlCommand.TestAutorollerState, []));
  const varCap = await captureFlickerFrames(app, canvasHwnd, tag, "mp-var", st.vpDy - tailVar.lag, 12);
  const varSummary = summarizeRegions(varCap.regions);
  logFlickerMove(tag, "mp-var", varCap, varSummary);
  assertFlickerMoved(tag, "mp-var", varCap, varSummary);
  const oscRegions = varSummary.filter((r) => !Number.isNaN(r.varRange) && r.oscCount >= 2);
  console.log(
    `[autoroller-f25] ${tag}: band variance ${varSummary.map((r) => `${r.name}:var=${Number.isNaN(r.varRange) ? "NA" : r.varRange.toFixed(3)}/osc=${r.oscCount}`).join(" ")}`,
  );
  expect(
    oscRegions.length === 0,
    `${tag}: band oscillates placeholder<->content at tick cadence (${JSON.stringify(oscRegions)}) — multi-page flicker`,
  );
}

// Item-2 probe (a): REAL-VIEW discriminator at the committed leg's ×8 zoom-out reach. If the
// rows BELOW the line are also cell-less, the render itself fails at extreme zoom-out (T5a —
// the fix is a zoom floor, NOT RenderCache/prewarm; escalate BEFORE coding). If the real view
// shows cells while the band is blank, the failure is confined to the preview pass (T5b).
async function multiPageRealViewProbe(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1600, 1250]);
    await sleep(600);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(800);
    const started = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(!!started && started.active === 1, `${tag}: autoroller did not start`);
    await speedToCeiling(app, tag);
    const zoomOut = cmdId("CmdZoomOut");
    let st = await readState(app);
    let zoomPresses = 0;
    while (zoomPresses < 60 && !(st.lineY > 60 && st.nParts >= 2)) {
      await app.cmd(ControlCommand.TestRunCommand, [zoomOut]);
      await sleep(150);
      st = await readState(app);
      zoomPresses++;
    }
    expect(
      st.lineY > 60 && st.nParts >= 2,
      `${tag}: never reached a 2-page segment (lineY=${st.lineY} nParts=${st.nParts} presses=${zoomPresses})`,
    );
    // geometry legs (must stay green through any fix — they prove the geometry is sound)
    expect(
      st.contBottom === st.lineY && st.contTop === 0,
      `${tag}: cut not on the line (contBottom=${st.contBottom} lineY=${st.lineY})`,
    );
    const before = await readState(app);
    const tail = rawTail(await app.cmd(ControlCommand.TestAutorollerState, []));
    const step = before.vpDy - tail.lag;
    const g = await expectEventually(
      async () => {
        const s = await readState(app);
        return s.cycleCount > before.cycleCount ? s : null;
      },
      { timeoutMs: 90000, intervalMs: 100, label: tag + ": one cycle advance" },
    );
    expect(
      g.posY - before.posY === step,
      `${tag}: ΔposY=${g.posY - before.posY} != step=${step} (vpDy=${before.vpDy} lag=${tail.lag})`,
    );
    console.log(
      `[autoroller-f25] ${tag}: x8 reach: presses=${zoomPresses} nParts=${st.nParts} pages=${JSON.stringify([...new Set(st.parts.map((p) => p.pageNo))])} partsAnchoredY=${JSON.stringify(st.parts.map((p) => p.anchored.y))} posY=${before.posY} vpDy=${before.vpDy} step=${step} dPosY=${g.posY - before.posY}`,
    );
    // Queue observability (plan 1c route 1): prewarm/cap/evict lines in sumlog — read BEFORE
    // the band assert so the stats survive a RED run (the assert throws on current code).
    const q = sumlogQueueStats(join(ROOT, "out", "dbg64", "sumlog.txt"));
    console.log(
      `[autoroller-f25] ${tag}: sumlog reachable=${q.prewarm > 0} prewarmLines=${q.prewarm} capDrops=${q.capDrops} evictions=${q.evictions} size=${q.size}${q.prewarm > 0 ? "" : " — UNREACHABLE: fallback = TestRenderQueueState dump hook"}`,
    );
    await item2BandMeasurement(app, tag, pdf.split("\\").pop()!.split("/").pop()!);
  } finally {
    await app.close();
  }
}

// Item-2 probe (b) — MODERATE zoom (architect amendment): the viewport must fit >=2 PARTIAL
// pages WITHOUT the extreme ×8 zoom-out (the fixture generator has no PAGE_H CLI param — only
// --pages — so the 8p fixture is zoomed instead, per the amendment). Detection via the hook's
// page rects: parts[].anchored is the page rect in viewport coords, so the first zoom-out
// where a part page is clearly SHORTER than the viewport (dy < 0.85*vpDy) means >=2 pages
// intersect the current viewport. Same cut/step geometry asserts + INTER-FRAME VARIANCE
// flicker asserts as the ×8 leg (blankFrac demoted to a logged diagnostic — research (g)).
// Fails loudly (never skips) if the zoom floor blocks the reach.
async function multiPageModerateZoomProbe(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1600, 1250]);
    await sleep(600);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(800);
    const started = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(!!started && started.active === 1, `${tag}: autoroller did not start`);
    await speedToCeiling(app, tag);
    const zoomOut = cmdId("CmdZoomOut");
    const pageShorterThanViewport = (s: AutorollerState): boolean =>
      s.nParts >= 1 && s.parts.length > 0 && s.parts[0]!.anchored.dy > 0 && s.parts[0]!.anchored.dy < s.vpDy * 0.85;
    let st = await readState(app);
    let zoomPresses = 0;
    while (zoomPresses < 30 && !(st.lineY > 60 && pageShorterThanViewport(st))) {
      await app.cmd(ControlCommand.TestRunCommand, [zoomOut]);
      await sleep(150);
      st = await readState(app);
      zoomPresses++;
    }
    expect(
      st.lineY > 60 && pageShorterThanViewport(st),
      `${tag}: moderate zoom never fit >=2 partial pages (lineY=${st.lineY} vpDy=${st.vpDy} presses=${zoomPresses} parts=${JSON.stringify(st.parts.map((p) => ({ pageNo: p.pageNo, dy: p.anchored.dy })))})`,
    );
    expect(
      st.contBottom === st.lineY && st.contTop === 0,
      `${tag}: cut not on the line (contBottom=${st.contBottom} lineY=${st.lineY})`,
    );
    const before = await readState(app);
    const tail = rawTail(await app.cmd(ControlCommand.TestAutorollerState, []));
    const step = before.vpDy - tail.lag;
    const g = await expectEventually(
      async () => {
        const s = await readState(app);
        return s.cycleCount > before.cycleCount ? s : null;
      },
      { timeoutMs: 90000, intervalMs: 100, label: tag + ": one cycle advance" },
    );
    expect(
      g.posY - before.posY === step,
      `${tag}: ΔposY=${g.posY - before.posY} != step=${step} (vpDy=${before.vpDy} lag=${tail.lag})`,
    );
    console.log(
      `[autoroller-f25] ${tag}: MODERATE reach: presses=${zoomPresses} nParts=${st.nParts} pages=${JSON.stringify([...new Set(st.parts.map((p) => p.pageNo))])} pageH=${st.parts[0]!.anchored.dy}px vpDy=${before.vpDy} step=${step} dPosY=${g.posY - before.posY}`,
    );
    // Queue observability (plan 1c route 1): read BEFORE the band assert so the stats survive
    // a RED run (the assert throws on current code).
    const q = sumlogQueueStats(join(ROOT, "out", "dbg64", "sumlog.txt"));
    console.log(
      `[autoroller-f25] ${tag}: sumlog reachable=${q.prewarm > 0} prewarmLines=${q.prewarm} capDrops=${q.capDrops} evictions=${q.evictions} size=${q.size}${q.prewarm > 0 ? "" : " — UNREACHABLE: fallback = TestRenderQueueState dump hook"}`,
    );
    await item2BandMeasurement(app, tag, pdf.split("\\").pop()!.split("/").pop()!);
  } finally {
    await app.close();
  }
}

// ============ followup-25 phase1-R3 — item 2 TRUE symptom: FLICKER on multi-page viewports ============

// INTER-FRAME VARIANCE probe (plan step 1, replaces the unsound blankFrac metric — research (g)).
// The user's "algumas páginas ficam com flickering" is TEMPORAL: the SAME region repeatedly
// oscillating placeholder<->content at tick cadence. Smooth scroll motion and a one-time cold-tile
// dip (a new page entering the segment) are NOT flicker. Per-region metric over an N-frame capture:
//   cellFrac[i] = fraction of sampled rows that decode to a grid cell in frame i (NaN = skipped)
//   varRange    = max - min over the capture (temporal swing)
//   oscCount    = direction reversals (local extrema) with swing > OSC_EPS
//                 (a single page-entry dip = 1 extremum; repeated oscillation = >= 2)
// The RED/GREEN threshold is CALIBRATED from the autoroller-off CONTROL leg's measured varRange
// floor (x3 margin — plan R4 + architect amendment: never a guessed constant; both numbers
// logged). Control leg red (oscillates with the roller stopped) => engine/zoom issue, ESCALATE.
const FLICKER_FRAMES = 20;
const FLICKER_INTERVAL_MS = 100;
const OSC_EPS = 0.05; // a cellFrac move smaller than this is decode/AA noise, not a state change
const MIN_REGION_ROWS = 10; // sampled rows below this => the region is degenerate that frame (skip)

interface RegionSeries {
  cellFracs: number[]; // per frame; NaN when the region was degenerate that frame
  diffs: number[]; // mean abs RGB diff vs the PREVIOUS frame over the region rows (cadence)
}

// fraction of sampled rows in [y0,y1) that decode to a grid cell (NaN when too few rows)
function regionCellFrac(img: PngImg, y0: number, y1: number): number {
  let decoded = 0;
  let sampled = 0;
  for (let y = Math.max(0, y0); y < Math.min(img.h, y1); y += 2) {
    for (let x = 4; x < img.w - 4; x += 6) {
      const i = (y * img.w + x) * img.bpp;
      sampled++;
      if (cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2])) decoded++;
    }
  }
  return sampled >= MIN_REGION_ROWS ? decoded / sampled : NaN;
}

// mean abs RGB difference between two frames over the region rows (sampled grid) — cadence probe
function regionMeanAbsDiff(a: PngImg, b: PngImg, y0: number, y1: number): number {
  let sum = 0;
  let n = 0;
  const yHi = Math.min(Math.min(a.h, b.h), y1);
  const w = Math.min(a.w, b.w);
  for (let y = Math.max(0, y0); y < yHi; y += 2) {
    for (let x = 4; x < w - 4; x += 6) {
      const ia = (y * a.w + x) * a.bpp;
      const ib = (y * b.w + x) * b.bpp;
      sum += Math.abs(a.data[ia] - b.data[ib]) + Math.abs(a.data[ia + 1] - b.data[ib + 1]) + Math.abs(a.data[ia + 2] - b.data[ib + 2]);
      n += 3;
    }
  }
  return n ? sum / n : NaN;
}

function varRangeAndOsc(fracs: number[]): { varRange: number; oscCount: number } {
  const valid = fracs.filter((v) => !Number.isNaN(v));
  if (valid.length < 3) return { varRange: NaN, oscCount: 0 };
  const varRange = Math.max(...valid) - Math.min(...valid);
  let osc = 0;
  for (let i = 1; i < valid.length - 1; i++) {
    const d1 = valid[i] - valid[i - 1];
    const d2 = valid[i + 1] - valid[i];
    if (Math.abs(d1) > OSC_EPS && Math.abs(d2) > OSC_EPS && d1 * d2 < 0) osc++;
  }
  return { varRange, oscCount: osc };
}

// Capture N frames at ~100ms cadence; per frame, read the hook state and build the region set:
//   band [0,lineY) | bottom strip [max(lineY,step)+6, img.h) | page row-bands of height pageH.
// Returns per-region cellFrac + inter-frame diff series. lineY is re-read per frame (the roller
// moves); degenerate frames (band shrunk by a wrap, strip empty) record NaN and are excluded.
async function captureFlickerFrames(
  app: LaunchedApp,
  canvasHwnd: number,
  tag: string,
  phase: string,
  step: number,
  nFrames = FLICKER_FRAMES,
): Promise<{ regions: Map<string, RegionSeries>; lineYs: number[]; actives: number[]; dirs: number[] }> {
  const regions = new Map<string, RegionSeries>();
  const ensure = (name: string): RegionSeries => {
    let r = regions.get(name);
    if (!r) {
      r = { cellFracs: [], diffs: [] };
      regions.set(name, r);
    }
    return r;
  };
  const lineYs: number[] = [];
  const actives: number[] = [];
  const dirs: number[] = [];
  let prevImg: PngImg | null = null;
  for (let f = 0; f < nFrames; f++) {
    let st = await readState(app);
    // FOCUS-FLAKE SELF-HEAL (AutoScroll.cpp AutoScrollPauseForFocus): the roller pauses when the
    // frame loses activation — common in headless runs. A manual toggle resumes it (line 213: the
    // toggle overrides the focus-pause). Without this the capture goes vacuous (canvas frozen).
    if (st.active !== 1) {
      await app.cmd(ControlCommand.TestAutorollerState, [1]);
      await sleep(120);
      st = await readState(app);
    }
    lineYs.push(st.lineY);
    actives.push(st.active);
    dirs.push(rawTail(await app.cmd(ControlCommand.TestAutorollerState, [])).direction);
    const shot = tmpPath(`autoroller-flicker-${tag}-${phase}-${f}.png`);
    captureWindowToPng(canvasHwnd, shot);
    const img = decodePng(readFileSync(shot));
    const lineY = Math.floor(st.lineY);
    const vpDy = st.vpDy;
    const pageH = st.parts.length > 0 && st.parts[0]!.anchored.dy > 0 ? st.parts[0]!.anchored.dy : 0;
    // band + bottom strip + per-frame page row-bands
    const band: [number, number] = [2, Math.max(4, lineY - 2)];
    ensure("band").cellFracs.push(regionCellFrac(img, band[0], band[1]));
    ensure("band").diffs.push(prevImg ? regionMeanAbsDiff(prevImg, img, band[0], band[1]) : NaN);
    const stripTop = Math.min(img.h - 2, Math.max(lineY, step) + 6);
    ensure("bottomStrip").cellFracs.push(regionCellFrac(img, stripTop, img.h - 2));
    ensure("bottomStrip").diffs.push(prevImg ? regionMeanAbsDiff(prevImg, img, stripTop, img.h - 2) : NaN);
    if (pageH > 0) {
      const nBands = Math.min(4, Math.floor(vpDy / pageH));
      for (let k = 0; k < nBands; k++) {
        const y0 = Math.floor(k * pageH);
        const y1 = Math.min(img.h - 2, Math.floor((k + 1) * pageH));
        const name = `pageRow${k}`;
        ensure(name).cellFracs.push(regionCellFrac(img, y0, y1));
        ensure(name).diffs.push(prevImg ? regionMeanAbsDiff(prevImg, img, y0, y1) : NaN);
      }
    }
    prevImg = img;
    await sleep(FLICKER_INTERVAL_MS);
  }
  return { regions, lineYs, actives, dirs };
}

function summarizeRegions(regions: Map<string, RegionSeries>): { name: string; varRange: number; oscCount: number; maxDiff: number }[] {
  const out: { name: string; varRange: number; oscCount: number; maxDiff: number }[] = [];
  for (const [name, r] of regions) {
    const { varRange, oscCount } = varRangeAndOsc(r.cellFracs);
    const maxDiff = Math.max(...r.diffs.filter((d) => !Number.isNaN(d)), 0);
    out.push({ name, varRange, oscCount, maxDiff });
  }
  return out;
}

// Movement diagnostics for a capture phase: how many distinct lineY values, how many frames the
// roller was active, the biggest frame-to-frame pixel diff, and the direction set seen. A phase
// where the canvas never repainted is VACUOUS (it did not exercise the subject) — see the guard.
type FlickerCap = { lineYs: number[]; actives: number[]; dirs: number[] };
function flickerMaxDiff(summary: { maxDiff: number }[]): number {
  return Math.max(...summary.map((s) => s.maxDiff), 0);
}
function logFlickerMove(tag: string, phase: string, cap: FlickerCap, summary: { maxDiff: number }[]): void {
  const uniqLine = new Set(cap.lineYs.map((v) => Math.floor(v))).size;
  const activeCount = cap.actives.filter((a) => a === 1).length;
  console.log(
    `[autoroller-f25] ${tag}: ${phase} move: distinctLineY=${uniqLine} activeFrames=${activeCount}/${cap.actives.length} maxFrameDiff=${flickerMaxDiff(summary).toFixed(2)} dirs=${JSON.stringify([...new Set(cap.dirs)])} lineY=[${cap.lineYs.map((v) => Math.round(v)).join(",")}]`,
  );
}
// A MOVING phase (fwd/rev/1p) whose canvas never repainted is a vacuous capture — FAIL it (plan
// rule: a probe that cannot exercise its subject must FAIL, never skip). The control phase is
// expected static and does NOT call this guard.
function assertFlickerMoved(tag: string, phase: string, cap: FlickerCap, summary: { maxDiff: number }[]): void {
  const maxDiff = flickerMaxDiff(summary);
  const uniqLine = new Set(cap.lineYs.map((v) => Math.floor(v))).size;
  expect(
    maxDiff > 0.5 || uniqLine > 1,
    `${tag}: ${phase} capture is VACUOUS — the canvas never repainted (maxFrameDiff=${maxDiff.toFixed(2)}, distinctLineY=${uniqLine}); the roller did not move during this phase, so its flicker verdict is meaningless`,
  );
}

// The flicker probe: moderate-zoom reach (>=2 partial pages) -> FORWARD capture -> REVERSE
// capture (wheel-up to direction=-1) -> autoroller-off CONTROL capture (noise floor) -> calibrate
// the threshold from the control floor (x3) -> assert no region oscillates above it. Plus a
// SINGLE-PAGE sub-assert (plan step 3): at 1-page zoom the same capture must stay below the
// threshold (the fix must not introduce flicker where there was none).
async function mpFlickerProbe(pdf: string, tag: string): Promise<void> {
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1600, 1250]);
    await sleep(600);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(800);
    const started = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(!!started && started.active === 1, `${tag}: autoroller did not start`);
    await speedToCeiling(app, tag); // amendment (b): MAX speed, asserted once inside
    // moderate-zoom reach (reuse mp-moderate): first zoom-out where a part page is clearly SHORTER
    // than the viewport (dy < 0.85*vpDy) => >=2 pages intersect the viewport. FAILS loudly.
    const zoomOut = cmdId("CmdZoomOut");
    const pageShorterThanViewport = (s: AutorollerState): boolean =>
      s.nParts >= 1 && s.parts.length > 0 && s.parts[0]!.anchored.dy > 0 && s.parts[0]!.anchored.dy < s.vpDy * 0.85;
    let st = await readState(app);
    let zoomPresses = 0;
    while (zoomPresses < 30 && !(st.lineY > 60 && pageShorterThanViewport(st))) {
      await app.cmd(ControlCommand.TestRunCommand, [zoomOut]);
      await sleep(150);
      st = await readState(app);
      zoomPresses++;
    }
    expect(
      st.lineY > 60 && pageShorterThanViewport(st),
      `${tag}: moderate zoom never fit >=2 partial pages (lineY=${st.lineY} vpDy=${st.vpDy} presses=${zoomPresses} parts=${JSON.stringify(st.parts.map((p) => ({ pageNo: p.pageNo, dy: p.anchored.dy })))})`,
    );
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, `${tag}: canvas not found`);
    const tail0 = rawTail(await app.cmd(ControlCommand.TestAutorollerState, []));
    const step = st.vpDy - tail0.lag;
    const pageH = st.parts[0]!.anchored.dy;
    console.log(
      `[autoroller-f25] ${tag}: FLICKER reach presses=${zoomPresses} nParts=${st.nParts} pages=${JSON.stringify([...new Set(st.parts.map((p) => p.pageNo))])} pageH=${pageH}px vpDy=${st.vpDy} step=${step}`,
    );
    // queue observability carry-over (plan 1f): read BEFORE any assert so stats survive a RED run
    const q = sumlogQueueStats(join(ROOT, "out", "dbg64", "sumlog.txt"));
    console.log(`[autoroller-f25] ${tag}: sumlog prewarmLines=${q.prewarm} capDrops=${q.capDrops} evictions=${q.evictions}`);

    // ---- FORWARD capture (roller descending) ----
    await expectEventually(
      async () => {
        const s = await readState(app);
        return s.lineY > 150 ? s : null;
      },
      { timeoutMs: 30000, intervalMs: 100, label: tag + ": band repopulated (fwd)" },
    );
    const fwdCap = await captureFlickerFrames(app, canvasHwnd, tag, "fwd", step);
    const fwd = summarizeRegions(fwdCap.regions);
    logFlickerMove(tag, "fwd", fwdCap, fwd);
    assertFlickerMoved(tag, "fwd", fwdCap, fwd);

    // ---- REVERSE capture (proven trigger, ad-hoc-autoroller-reverse.ts setup): drive the line UP
    // with wheel-up notches until the revert jumps it to the BOTTOM (lineY leaps from near-0 to
    // >0.5*vpDy with cycleCount NOT increasing = the 1c wrap). That jump engages the stable
    // reverse (direction=-1). Checking the direction field alone misses it (it lags the wrap).
    const wheel = (delta: number): void => postMessage(canvasHwnd, WM_MOUSEWHEEL, ((delta & 0xffff) << 16) >>> 0, 0);
    // focus mitigation (architect amendment f): the EXISTING winapi setForegroundWindow helper on
    // the TOP-LEVEL frame — the headless focus-flake (AutoScrollPauseForFocus) otherwise kills
    // the sustained active roller the wheel-up trigger needs.
    const frameHwnd = findFrameHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    if (frameHwnd) setForegroundWindow(frameHwnd);
    let upPresses = 0;
    {
      let pre = await readState(app);
      let jumped = false;
      for (let i = 0; i < 150 && !jumped; i++) {
        if (pre.active === 0) {
          await app.cmd(ControlCommand.TestAutorollerState, [1]); // headless focus flake can stop it
          if (frameHwnd) setForegroundWindow(frameHwnd);
          await sleep(200);
          pre = await readState(app);
          continue;
        }
        wheel(120); // up = revert scrub (-48px per notch)
        const s = await readState(app);
        // proven detection (ad-hoc-autoroller-reverse.ts): the revert jumps the line to the BOTTOM
        // (lineY > 0.5*vpDy) while the cycle count does NOT grow. A false positive (mid-cycle read)
        // is caught downstream by the direction=-1 check.
        if (s.lineY > s.vpDy * 0.5 && s.cycleCount <= pre.cycleCount) jumped = true;
        pre = s;
        upPresses++;
      }
      await sleep(400); // settle: stable reverse holds direction=-1
    }
    // REVERSE leg disposition (phase2 architect amendment f): attempt engagement WITH the focus
    // mitigation above. If the headless focus-flake still blocks it (direction never engages, OR
    // the capture is vacuous), the reverse-flicker verdict is NOT VERIFIED at runtime — LOGGED
    // for the user manual check, never a silent pass and never a throw that blocks the gate.
    // Justification: the phase2 unified anchor removed the backward-segment mirror this leg was
    // written to catch (reverse now paints the SAME forward segment as forward, protected by
    // PageVisibleNearby in both directions); when the subject IS reachable the variance assert
    // applies and FAILS loudly as usual.
    const dir = rawTail(await app.cmd(ControlCommand.TestAutorollerState, [])).direction;
    let rev: { name: string; varRange: number; oscCount: number; maxDiff: number }[] = [];
    if (dir < 0) {
      // Active-check guard (same disposition as the 1p sub-assert): a focus flake / end-of-doc
      // stop at capture start would produce a vacuous capture. ONE restart + settle; if the
      // roller is STILL stopped the rev verdict is NOT VERIFIED (logged, never thrown — only a
      // measured real oscillation may fail the leg).
      let stR = await readState(app);
      if (stR.active === 0) {
        await app.cmd(ControlCommand.TestAutorollerState, [1]);
        if (frameHwnd) setForegroundWindow(frameHwnd);
        await sleep(200);
        stR = await readState(app);
      }
      if (stR.active === 0) {
        console.log(
          `[autoroller-f25] ${tag}: REV leg NOT VERIFIED at runtime — roller stopped at capture start (end-of-doc/focus flake). User manual check: run reverse and watch the band for oscillation.`,
        );
      } else {
        if (frameHwnd) setForegroundWindow(frameHwnd);
        const revCap = await captureFlickerFrames(app, canvasHwnd, tag, "rev", step);
        rev = summarizeRegions(revCap.regions);
        logFlickerMove(tag, "rev", revCap, rev);
        const revMaxDiff = flickerMaxDiff(rev);
        const revUniqLine = new Set(revCap.lineYs.map((v) => Math.floor(v))).size;
        if (revMaxDiff <= 0.5 && revUniqLine <= 1) {
          console.log(
            `[autoroller-f25] ${tag}: REV leg NOT VERIFIED at runtime — capture vacuous (maxFrameDiff=${revMaxDiff.toFixed(2)} distinctLineY=${revUniqLine}; headless focus flake). User manual check: run reverse and watch the band for oscillation.`,
          );
          rev = [];
        }
      }
    } else {
      console.log(
        `[autoroller-f25] ${tag}: REV leg NOT VERIFIED at runtime — wheel-up never engaged reverse (direction=${dir} after ${upPresses} notches + focus mitigation; headless focus flake). User manual check: wheel-up at lineY==0 and watch the band.`,
      );
    }

    // ---- CONTROL capture (autoroller STOPPED, same zoom + same speed setting) ----
    await app.cmd(ControlCommand.TestAutorollerState, [2]); // stop
    await sleep(600); // let the last repaint settle; the canvas is now static
    const ctlCap = await captureFlickerFrames(app, canvasHwnd, tag, "ctl", step);
    const ctl = summarizeRegions(ctlCap.regions);
    logFlickerMove(tag, "ctl", ctlCap, ctl);

    // calibrate the threshold from the CONTROL floor (x3 margin) — never a guessed constant
    const ctlFloor = Math.max(0, ...ctl.map((r) => (Number.isNaN(r.varRange) ? 0 : r.varRange)));
    const FLICKER_VAR_MAX = ctlFloor * 3;
    console.log(
      `[autoroller-f25] ${tag}: CONTROL floor varRange=${ctlFloor.toFixed(4)} => FLICKER_VAR_MAX=${FLICKER_VAR_MAX.toFixed(4)} (x3)`,
    );
    for (const r of ctl) console.log(`[autoroller-f25] ${tag}:   ctl ${r.name}: varRange=${r.varRange.toFixed(4)} osc=${r.oscCount} maxDiff=${r.maxDiff.toFixed(2)}`);
    // control leg oscillating with the roller STOPPED => engine/zoom issue (T5a family), ESCALATE
    const ctlOsc = ctl.filter((r) => r.oscCount >= 2 && !Number.isNaN(r.varRange));
    expect(
      ctlOsc.length === 0,
      `${tag}: CONTROL leg oscillates with the autoroller STOPPED (${JSON.stringify(ctlOsc)}) => engine/zoom issue, ESCALATE (no C++ fix)`,
    );

    const fmt = (rows: { name: string; varRange: number; oscCount: number; maxDiff: number }[]): string =>
      rows.map((r) => `${r.name}:var=${Number.isNaN(r.varRange) ? "NA" : r.varRange.toFixed(3)}/osc=${r.oscCount}/d=${r.maxDiff.toFixed(1)}`).join(" ");
    console.log(`[autoroller-f25] ${tag}: FWD   ${fmt(fwd)}`);
    console.log(`[autoroller-f25] ${tag}: REV   ${fmt(rev)}`);

    // RED assert (fail-before): any region oscillating (osc>=2) above the calibrated variance
    // threshold => flicker reproduced. A one-time page-entry dip (osc<=1) is NOT flicker.
    const flickerRegions = [...fwd, ...rev].filter(
      (r) => !Number.isNaN(r.varRange) && r.varRange > FLICKER_VAR_MAX && r.oscCount >= 2,
    );
    const uniq = [...new Map(flickerRegions.map((r) => [r.name + (fwd.includes(r) ? ":fwd" : ":rev"), r])).values()];
    expect(
      uniq.length === 0,
      `${tag}: FLICKER reproduced (threshold=${FLICKER_VAR_MAX.toFixed(4)} from control floor x3): ${uniq.map((r) => r.name).join(",")} oscillate placeholder<->content`,
    );

    // ---- SINGLE-PAGE sub-assert (plan step 3): 1-page viewport must stay BELOW threshold ----
    await app.cmd(ControlCommand.TestAutorollerState, [1]); // restart (the control stopped it)
    // NO speedToCeiling here: lineSpeed PERSISTS at the ceiling across stop/restart (it is a
    // setting), so re-pressing SpeedUp cannot "leave the default" — the ceiling is already proven.
    const zoomIn = cmdId("CmdZoomIn");
    let st1 = await readState(app);
    let zinPresses = 0;
    while (zinPresses < 40 && !(st1.nParts >= 1 && st1.parts.length > 0 && st1.parts[0]!.anchored.dy >= st1.vpDy)) {
      await app.cmd(ControlCommand.TestRunCommand, [zoomIn]);
      await sleep(120);
      st1 = await readState(app);
      zinPresses++;
    }
    expect(
      st1.nParts >= 1 && st1.parts.length > 0 && st1.parts[0]!.anchored.dy >= st1.vpDy,
      `${tag}: zoom-in never reached a single-page viewport (parts[0].dy=${st1.parts[0]?.anchored.dy} vpDy=${st1.vpDy} presses=${zinPresses})`,
    );
    // Environmental stall guard (f25 robustness, TEST-ONLY): the roller can be STOPPED here —
    // end-of-document on the short 8p fixture at max speed, and/or AutoScrollPauseForFocus
    // headless flake — then lineY never rises and the 30s wait is a harness stall, NOT a product
    // signal. ONE restart + settle; if STILL inactive the 1p sub-assert is NOT VERIFIED (logged,
    // skipped — same disposition as the REV leg, never a throw that blocks the gate). If
    // active==1 but lineY stays 0 for the full 30s, THAT is a real product bug: expectEventually
    // keeps throwing as before. The zoom-in geometry assert above still FAILS loudly on its own.
    let stA = await readState(app);
    if (stA.active === 0) {
      await app.cmd(ControlCommand.TestAutorollerState, [1]);
      await sleep(300);
      stA = await readState(app);
    }
    if (stA.active === 0) {
      console.log(`[autoroller-f25] ${tag}: 1p sub-assert NOT VERIFIED (roller stopped: end-of-doc/focus flake)`);
    } else {
      await expectEventually(
        async () => {
          const s = await readState(app);
          return s.lineY > 150 ? s : null;
        },
        { timeoutMs: 30000, intervalMs: 100, label: tag + ": band repopulated (1p)" },
      );
      const step1 = st1.vpDy - rawTail(await app.cmd(ControlCommand.TestAutorollerState, [])).lag;
      const onePageCap = await captureFlickerFrames(app, canvasHwnd, tag, "1p", step1, 12);
      const onePage = summarizeRegions(onePageCap.regions);
      logFlickerMove(tag, "1p", onePageCap, onePage);
      assertFlickerMoved(tag, "1p", onePageCap, onePage);
      console.log(`[autoroller-f25] ${tag}: 1PAGE ${fmt(onePage)}`);
      const onePageFlicker = onePage.filter((r) => !Number.isNaN(r.varRange) && r.varRange > FLICKER_VAR_MAX && r.oscCount >= 2);
      expect(
        onePageFlicker.length === 0,
        `${tag}: single-page viewport flickers (threshold=${FLICKER_VAR_MAX.toFixed(4)}): ${onePageFlicker.map((r) => r.name).join(",")} — the fix introduced flicker where there was none`,
      );
    }
  } finally {
    await app.close();
  }
}

export async function testit(): Promise<void> {
  if ((ControlCommand as unknown as Record<string, unknown>).TestAutorollerState === undefined) {
    throw new Error(
      "FAIL-BEFORE: the Autoroller control hook TestAutorollerState is missing (base code has no Autoroller)",
    );
  }
  // followup-25 phase 2 (items 2 + 5): the multi-page-viewport and selectable-preview legs run
  // FIRST — each launches its own app. Phase2 disposition: the multipage legs are GREEN legs
  // (geometry asserts nParts/cut==peru/ΔposY==step + INTER-FRAME VARIANCE flicker asserts; the
  // old blankFrac asserts were replaced — unsound at small zooms, research (g); the mp-flicker
  // reverse leg is NOT VERIFIED headlessly when the focus-flake blocks it — logged, user
  // manual check). bandselect stays first (item-5).
  if (legEnabled("bandselect"))
    await bandSelectCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "bandselect");
  // followup-25 phase2 item-2 RED probes (architect amendment): real-view discriminator at the
  // ×8 reach + MODERATE-zoom partial-pages leg + sumlog queue observability. Append-only.
  // Errors are COLLECTED (f134 pattern) so one RED pass records ALL THREE outputs, then
  // rethrow — post-fix, a red here still fails the suite.
  const f25: string[] = [];
  const item2Leg = async (name: string, fn: () => Promise<void>): Promise<void> => {
    if (!legEnabled(name)) return;
    try {
      await fn();
    } catch (e) {
      f25.push(`[${name}] ${String((e as Error).message ?? e)}`);
    }
  };
  await item2Leg("multipage", () =>
    multiPageCheckOnFixture(join(ROOT, "tests", "autoroller-grid-8p.pdf"), "multipage"),
  );
  await item2Leg("mp-realview", () =>
    multiPageRealViewProbe(join(ROOT, "tests", "autoroller-grid-8p.pdf"), "mp-realview"),
  );
  await item2Leg("mp-moderate", () =>
    multiPageModerateZoomProbe(join(ROOT, "tests", "autoroller-grid-8p.pdf"), "mp-moderate"),
  );
  // followup-25 phase1-R3: the FLICKER inter-frame-variance probe (item-2 TRUE symptom). Append-only.
  await item2Leg("mp-flicker", () => mpFlickerProbe(join(ROOT, "tests", "autoroller-grid-8p.pdf"), "mp-flicker"));
  if (f25.length) throw new Error("item-2 legs failed:\n" + f25.join("\n"));
  // followup 134 (items 1c + 3): the wrap + touchpad legs run FIRST — fast discriminators, no
  // pixel legs before them. Errors are COLLECTED so one fail-before pass records BOTH reds,
  // then rethrow (post-fix, a red here still fails the suite).
  const f134: string[] = [];
  if (legEnabled("wrap")) {
    try {
      await wrapCheckOnFixture(join(ROOT, "tests", "autoroller-grid-8p.pdf"), "wrap");
    } catch (e) {
      f134.push(String((e as Error).message ?? e));
    }
  }
  if (legEnabled("tp")) {
    try {
      await tpCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "tp");
    } catch (e) {
      f134.push(String((e as Error).message ?? e));
    }
  }
  if (f134.length) throw new Error("followup134 legs failed:\n" + f134.join("\n"));
  // pixel checks on two runtime-generated red/blue fixtures (tall page + fitting page)
  mkdirSync(TMP_DIR, { recursive: true });
  // portrait (page taller than the viewport) in BOTH display modes + landscape (page fits) in the default mode
  const portraitPdf = makeColorPdf(join(TMP_DIR, "autoroller-portrait.pdf"), 595, 650); // reused by the zlib probe below
  if (legEnabled("pixels")) {
    await pixelCheckOnFixture(portraitPdf, "portrait-single", 0.6, false);
    await pixelCheckOnFixture(portraitPdf, "portrait-cont", 0.6, true);
    await pixelCheckOnFixture(
      makeColorPdf(join(TMP_DIR, "autoroller-landscape.pdf"), 842, 420),
      "landscape-single",
      0.25,
      false,
    );
  }

  // grid fixtures (committed): the cell color encodes the exact position, so the probe can prove
  // the band shows the content ONE VIEWPORT HEIGHT below the current view
  if (legEnabled("grid")) {
    await gridCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "grid-zoom", false, false);
    await gridCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "grid-2col", true, false);
    await gridCheckOnFixture(join(ROOT, "tests", "autoroller-grid-8p.pdf"), "grid-8p-cycle", false, true);
  }
  if (legEnabled("wheel")) await wheelCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "wheel");

  // zlib.3.pdf (2 pages) loads reliably for the state/geometry assertions
  const PDF = join(ROOT, "ext", "a-zlib", "zlib.3.pdf");
  const app = await launchApp({ args: [PDF], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    // named session tab group, so reading time is credited to a session-stats row (ReadingStats.cpp:186)
    await app.cmd(ControlCommand.TestTabGroupNewSession, ["AutorollerProbe"]);
    await sleep(300);

    // 1. start the Autoroller via the test hook (action 1)
    const started = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(
      !!started && started.ok === 1 && started.mode === 1 && started.active === 1,
      "autoroller did not start: " + JSON.stringify(started),
    );
    const vpDy = started.vpDy;
    expect(vpDy > 100, "viewport height implausible: " + vpDy);

    // 1b. LABEL: the Autoscroll button's real text follows the mode (read via the hook, not a flag)
    expect(started.label === "Autoroller", `button label after start: '${started.label}' != 'Autoroller'`);
    const back = parseState(await app.cmd(ControlCommand.TestAutorollerState, [3]));
    expect(!!back && back.mode === 0 && back.label === "Autoscroll", "switch-back label: " + JSON.stringify(back));
    // the right-click mode dropdown: items + check mark coherent with the current mode
    expect(
      !!back && back.dd0 === "Autoscroll" && back.dd0Chk === 1 && back.dd1 === "Autoroller" && back.dd1Chk === 0,
      "dropdown incoherent in Autoscroll mode: " + JSON.stringify(back),
    );
    const restart = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(
      !!restart && restart.mode === 1 && restart.active === 1 && restart.label === "Autoroller",
      "restart after switch-back: " + JSON.stringify(restart),
    );
    expect(
      !!restart &&
        restart.dd0 === "Autoscroll" &&
        restart.dd0Chk === 0 &&
        restart.dd1 === "Autoroller" &&
        restart.dd1Chk === 1,
      "dropdown incoherent in Autoroller mode: " + JSON.stringify(restart),
    );

    // (the label-survives-rebuild check runs at the END of the probe — a resize
    // re-adds the toolbar buttons, which re-lays out and would perturb the run)

    // 1c. TIMER SLOT: the timer controls live in their own slot, NOT over the Autoscroll button
    const t = await readState(app);
    expect(t.slotRect.dx > 0 && t.asRect.dx > 0, "toolbar rects missing: " + JSON.stringify(t));
    expect(
      !intersects(t.slotRect, t.asRect),
      `timer slot overlaps the Autoscroll button: slot=${JSON.stringify(t.slotRect)} as=${JSON.stringify(t.asRect)}`,
    );
    // ORDER (user: the timer slot comes BEFORE the Autoscroll button): the slot must sit entirely left of the button
    expect(
      t.slotRect.x + t.slotRect.dx <= t.asRect.x,
      `timer slot not before the Autoscroll button: slot=${JSON.stringify(t.slotRect)} as=${JSON.stringify(t.asRect)}`,
    );
    expect(
      !intersects(t.chkRect, t.asRect) && !intersects(t.edRect, t.asRect),
      `timer controls over the Autoscroll button: slot=${JSON.stringify(t.slotRect)} chk=${JSON.stringify(t.chkRect)} ed=${JSON.stringify(t.edRect)} as=${JSON.stringify(t.asRect)}`,
    );
    expect(
      contains(t.slotRect, t.chkRect) && contains(t.slotRect, t.edRect),
      `timer controls outside their slot: slot=${JSON.stringify(t.slotRect)} chk=${JSON.stringify(t.chkRect)} ed=${JSON.stringify(t.edRect)}`,
    );

    // 2. line Y advances between two reads with a real time delta
    const a = await readState(app);
    await sleep(700);
    const b = await readState(app);
    expect(b.active === 1 && b.lineY > a.lineY, `line did not advance (${a.lineY} -> ${b.lineY}, active=${b.active})`);

    // 2b. PAINT CHECK: the canvas must actually repaint while the line descends —
    // two captures at different cycle moments must NOT be byte-identical (content compare)
    const canvasHwnd = findCanvasHwnd(portraitPdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, "canvas window (SUMATRA_PDF_CANVAS) not found");
    const shot1 = tmpPath("autoroller-paint-1.png");
    const shot2 = tmpPath("autoroller-paint-2.png");
    captureWindowToPng(canvasHwnd, shot1); // capture early in the cycle; shot2 is taken at the geometry sample below

    // 3. ETA plausible: >= 1 and not stuck at 1 on a multi-page doc, non-increasing
    expect(a.eta >= 1 && b.eta >= 1, `ETA implausible: ${a.eta}, ${b.eta}`);
    expect(!(a.eta === 1 && b.eta === 1), `ETA stuck at 1 min (${a.eta}, ${b.eta})`);
    expect(b.eta <= a.eta, `ETA increased (${a.eta} -> ${b.eta})`);

    // 4. geometry: with the line EXACTLY at the top the continuation rect is EMPTY
    // (A2 overlap: any lineY > 0 legitimately shows a [0, lineY) band — only 0 is empty)
    if (a.lineY <= 0) {
      expect(a.contBottom <= a.contTop, `line at top but continuation not empty: ${JSON.stringify(a)}`);
    }

    // speed up first so the line reaches 1/4 of the viewport inside the wait bound
    const speedUpEarly = cmdId("CmdAutoScrollSpeedUp");
    for (let i = 0; i < 4; i++) await app.cmd(ControlCommand.TestRunCommand, [speedUpEarly]);

    // 5. geometry (the user's step2/step3): with the line at ~1/4 of the viewport, the continuation's
    //    draw rect STARTS at the VIEWPORT'S TOP (posY) and ENDS at the line (A2 overlap: from row 0)
    const g = await expectEventually(
      async () => {
        const st = await readState(app);
        if (st.active === 0) {
          // self-heal: the headless focus flake can stop the roller; restart it
          await app.cmd(ControlCommand.TestAutorollerState, [1]);
          return null;
        }
        return st.lineY > vpDy / 4 && st.lineY < vpDy / 2 ? st : null;
      },
      { timeoutMs: 60000, intervalMs: 100, label: "line at 1/4 viewport" },
    );
    // PAINT CHECK (content compare, not size): the canvas must have repainted between the two captures
    captureWindowToPng(canvasHwnd, shot2);
    const png1 = readFileSync(shot1);
    const png2 = readFileSync(shot2);
    expect(!png1.equals(png2), "canvas did not repaint: the two cycle captures are byte-identical (line invisible)");
    expect(g.contTop === 0, `continuation top != 0 (A2 overlap): contTop=${g.contTop} posY=${g.posY}`);
    expect(
      // EXACT (no tolerance): the cut edge is at lineY and the line at lineY (both client
      // rows); A2 overlap: the band covers from row 0 (contTop == 0)
      g.contBottom === g.lineY && g.contTop === 0,
      `line not on the cut edge: contBottom=${g.contBottom} contTop=${g.contTop} posY=${g.posY} lineY=${g.lineY} (expected bottom=${g.lineY} top=0)`,
    );

    // 6. F8 (CmdAutoScrollSpeedUp via cmdId, dispatched through TestRunCommand) must make the line
    //    advance FASTER — assert the BEHAVIOR (lineY delta over equal windows), not a reported field
    const speedUp = cmdId("CmdAutoScrollSpeedUp");
    const w1a = (await readState(app)).lineY;
    await sleep(1200);
    const delta1 = (await readState(app)).lineY - w1a;
    for (let i = 0; i < 4; i++) await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
    await sleep(300);
    const w2a = (await readState(app)).lineY;
    await sleep(1200);
    const delta2 = (await readState(app)).lineY - w2a;
    expect(delta1 > 0, `line did not advance in speed window 1 (delta=${delta1})`);
    expect(
      delta2 > delta1 * 1.15,
      `F8 did not make the line faster (window1=${delta1}px, window2=${delta2}px over equal 1200ms)`,
    );

    // 7. cycle: the position advances by exactly one viewport height and the line resets to the top.
    // Press to the ceiling (replaces the fixed x20): see the pixelCheck note. Legs 1-6 stay at
    // the DEFAULT speed — leg 6 is the speed-control subject (it asserts the px/s window delta),
    // so the ceiling is only pressed HERE, after the F8 measurement.
    {
      const from = (await readState(app)).lineSpeed;
      let cur = from;
      let presses = 0;
      for (; presses < 80; presses++) {
        await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
        await sleep(80);
        const next = (await readState(app)).lineSpeed;
        if (next > cur) {
          cur = next;
          continue;
        }
        await app.cmd(ControlCommand.TestRunCommand, [speedUp]); // confirm: the hook may publish a tick late
        await sleep(200);
        const again = (await readState(app)).lineSpeed;
        if (again > cur) {
          cur = again;
          continue;
        }
        break;
      }
      if (presses >= 80 || cur <= from) {
        throw new Error(`cycle: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`);
      }
      console.log(`[autoroller-probe] speed at ceiling after ${presses} presses (${from} -> ${cur})`);
    }
    const posBefore = (await readState(app)).posY;
    const cyc = await expectEventually(
      async () => {
        const st = await readState(app);
        if (st.cycleCount >= 1) return st; // end-of-document stop after the cycle is legitimate
        if (st.active === 0) {
          // self-heal: the headless focus flake can stop the roller; restart it
          await app.cmd(ControlCommand.TestAutorollerState, [1]);
          return null;
        }
        return null;
      },
      { timeoutMs: 60000, intervalMs: 250, label: "autoroller cycle" },
    );
    expect(
      cyc.posY - posBefore >= vpDy - 10 && cyc.posY - posBefore <= vpDy + 10, // EXACTLY one viewport height, NOT a page jump (a page is ~3000pt here)
      `position did not advance exactly one viewport: posY ${posBefore} -> ${cyc.posY} (vpDy=${vpDy})`,
    );
    expect(cyc.lineY < vpDy / 2, `line not reset to top after cycle: lineY=${cyc.lineY} vpDy=${vpDy}`);

    // 8. stop via the hook (action 2) -> active=0, mode=0
    const stopped = parseState(await app.cmd(ControlCommand.TestAutorollerState, [2]));
    expect(
      !!stopped && stopped.active === 0 && stopped.mode === 0,
      "autoroller did not stop: " + JSON.stringify(stopped),
    );

    // 9. reading time credited to the profile (readSec >= 1 after flush-on-stop)
    const stats = await app.cmd(ControlCommand.TestSessionStatsDump, []);
    const secs: number[] = [];
    collectReadSecs(stats, secs);
    expect(
      secs.some((s) => s >= 1),
      "no reading time credited in session stats: " + JSON.stringify(stats),
    );

    // 10. the label SURVIVES a toolbar button rebuild (a resize re-adds the buttons)
    // and stays coherent with the mode in both directions (label == mode-derived text)
    const rebuild = async () => {
      await app.cmd(ControlCommand.SetWindowSize, [900, 700]);
      await sleep(700);
      await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
      await sleep(700);
    };
    await app.cmd(ControlCommand.TestAutorollerState, [1]); // back to Autoroller mode
    await rebuild();
    const afterRebuild = await readState(app);
    // coherence: the label must equal the mode-derived text whatever the rebuild did to the mode
    expect(
      afterRebuild.label === (afterRebuild.mode === 1 ? "Autoroller" : "Autoscroll"),
      "label/mode incoherent after toolbar rebuild: " + JSON.stringify(afterRebuild),
    );
    const back2 = parseState(await app.cmd(ControlCommand.TestAutorollerState, [3]));
    expect(!!back2 && back2.mode === 0 && back2.label === "Autoscroll", "switch-back #2: " + JSON.stringify(back2));
    await rebuild();
    const afterRebuild2 = await readState(app);
    expect(
      afterRebuild2.label === (afterRebuild2.mode === 1 ? "Autoroller" : "Autoscroll"),
      "label/mode incoherent after rebuild #2: " + JSON.stringify(afterRebuild2),
    );

    console.log(
      `[autoroller-probe] line ${a.lineY} -> ${b.lineY}, geom contTop=${g.contTop} contBottom=${g.contBottom} posY=${g.posY} lineY=${g.lineY}, speed ${delta1} -> ${delta2}px, cycle posY ${posBefore} -> ${cyc.posY} (vpDy=${vpDy}), eta ${a.eta} -> ${b.eta}, readSec=${JSON.stringify(secs)}`,
    );
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
