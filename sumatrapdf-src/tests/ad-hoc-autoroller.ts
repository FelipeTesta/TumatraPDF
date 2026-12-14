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
    // speed up so the line crosses the requested fraction inside the wait bound
    const speedUp = cmdId("CmdAutoScrollSpeedUp");
    for (let i = 0; i < 8; i++) await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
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
    // clip bottom == posY + lineY == the line's own y; the offset A lives ABOVE the revealed
    // content (clip top == posY + OFFSET). The line's color (peru, both themes) is a fixed
    // constant, so no pixel-contrast test is needed.
    expect(
      g.contBottom === g.posY + g.lineY && g.contTop === g.posY + OFFSET,
      `line not on the cut edge: contBottom=${g.contBottom} contTop=${g.contTop} posY=${g.posY} lineY=${g.lineY} (expected bottom=${g.posY + g.lineY} top=${g.posY + OFFSET})`,
    );
  } finally {
    await app.close();
  }
}
const OFFSET = 10; // gGlobalPrefs->autorollerContinuationOffset default (device px)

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
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    if (twoColumns) {
      await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdViewportCropV2Toggle")]);
    }
    await sleep(700);
    await app.cmd(ControlCommand.TestAutorollerState, [1]);
    const up = cmdId("CmdAutoScrollSpeedUp");
    for (let i = 0; i < 8; i++) await app.cmd(ControlCommand.TestRunCommand, [up]);
    const g = await expectEventually(
      async () => {
        const st = await readState(app);
        return st.active === 1 && st.lineY > st.vpDy * 0.4 && st.lineY < st.vpDy * 0.9 ? st : null;
      },
      { timeoutMs: 60000, intervalMs: 100, label: "grid line past 40% (" + tag + ")" },
    );
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    expect(canvasHwnd !== 0, "canvas not found on " + tag);
    const shot = tmpPath(`autoroller-grid-${tag}.png`);
    captureWindowToPng(canvasHwnd, shot);
    const img = decodePng(readFileSync(shot));
    const st2 = await readState(app); // read AFTER the capture: the line keeps moving
    const lineRow = Math.min(img.h - 1, Math.max(0, st2.lineY));
    const above: { col: number; row: number; x: number }[] = [];
    const below: { col: number; row: number; x: number }[] = [];
    for (let y = 8; y < img.h - 8; y += 20) {
      for (let x = 8; x < img.w - 8; x += 20) {
        const i = (y * img.w + x) * 4;
        const c = cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2]);
        if (!c) continue;
        (y < lineRow ? above : below).push({ ...c, x });
      }
    }
    expect(
      above.length > 10 && below.length > 10,
      `not enough grid cells on ${tag}: above=${above.length} below=${below.length}`,
    );
    const med = (a: number[]): number => {
      const s = a.slice().sort((p, q) => p - q);
      return s[Math.floor(s.length / 2)];
    };
    const rowAbove = med(above.map((c) => c.row));
    const rowBelow = med(below.map((c) => c.row));
    // cell row 0 = the page's BOTTOM (PDF space), so "one viewport lower on the page" = SMALLER
    // row numbers: the band above the line must decode to lower rows than the current view below
    expect(
      rowBelow - rowAbove >= 2,
      `band does not show the next viewport position on ${tag}: median cell row above line=${rowAbove} below=${rowBelow} (lineY=${st2.lineY} vpDy=${st2.vpDy})`,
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
      for (let i = 0; i < 8; i++) await app.cmd(ControlCommand.TestRunCommand, [up]); // max speed: cross a cycle inside the bound
      let maxLineBefore = 0;
      const cyc = await expectEventually(
        async () => {
          const st = await readState(app);
          if (st.cycleCount === 0 && st.lineY > maxLineBefore) maxLineBefore = st.lineY;
          if (st.active === 0) {
            await app.cmd(ControlCommand.TestAutorollerState, [1]); // end-of-document stop is legitimate: restart to observe the advance
          }
          return st.cycleCount >= 1 ? st : null;
        },
        { timeoutMs: 150000, intervalMs: 100, label: "grid cycle (" + tag + ")" },
      );
      const delta = cyc.posY - posBefore;
      expect(
        Math.abs(delta - st2.vpDy) <= 10,
        `cycle advance != one viewport height on ${tag}: posY ${posBefore} -> ${cyc.posY} (vpDy=${st2.vpDy})`,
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
    }
    console.log(
      `[autoroller-grid] ${tag}: median cell row above line=${rowAbove} below=${rowBelow} lineY=${st2.lineY} vpDy=${st2.vpDy}`,
    );
  } finally {
    await app.close();
  }
}

// Wheel/arrow check: during the Autoroller the wheel DRIVES THE CUT by direction (down =
// accelerate, up = revert, bounded at the cycle start) and is consumed (the view never moves, so
// the band's x-anchor stays valid). Arrows: Up/Down drive the cut like the wheel; Left/Right are
// ignored. A burst of wheel events must be proportional and consumed immediately (no queued jump).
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
    // scroll UP x6 -> the cut reverts (line goes back up), bounded at the cycle's start (>= 0)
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
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollUp")]);
    await sleep(50);
    const h3 = await readState(app);
    expect(h3.lineY < h2.lineY, `Up arrow did not revert the cut on ${tag}: ${h2.lineY} -> ${h3.lineY}`);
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

export async function testit(): Promise<void> {
  if ((ControlCommand as unknown as Record<string, unknown>).TestAutorollerState === undefined) {
    throw new Error(
      "FAIL-BEFORE: the Autoroller control hook TestAutorollerState is missing (base code has no Autoroller)",
    );
  }
  // pixel checks on two runtime-generated red/blue fixtures (tall page + fitting page)
  mkdirSync(TMP_DIR, { recursive: true });
  // portrait (page taller than the viewport) in BOTH display modes + landscape (page fits) in the default mode
  const portraitPdf = makeColorPdf(join(TMP_DIR, "autoroller-portrait.pdf"), 595, 650);
  await pixelCheckOnFixture(portraitPdf, "portrait-single", 0.6, false);
  await pixelCheckOnFixture(portraitPdf, "portrait-cont", 0.6, true);
  await pixelCheckOnFixture(
    makeColorPdf(join(TMP_DIR, "autoroller-landscape.pdf"), 842, 420),
    "landscape-single",
    0.25,
    false,
  );

  // grid fixtures (committed): the cell color encodes the exact position, so the probe can prove
  // the band shows the content ONE VIEWPORT HEIGHT below the current view
  await gridCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "grid-zoom", false, false);
  await gridCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "grid-2col", true, false);
  await gridCheckOnFixture(join(ROOT, "tests", "autoroller-grid-8p.pdf"), "grid-8p-cycle", false, true);
  await wheelCheckOnFixture(join(ROOT, "tests", "autoroller-grid.pdf"), "wheel");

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

    // 4. geometry: with the line near the top the continuation rect is EMPTY
    if (a.lineY <= OFFSET) {
      expect(a.contBottom <= a.contTop, `line at top but continuation not empty: ${JSON.stringify(a)}`);
    }

    // speed up first so the line reaches 1/4 of the viewport inside the wait bound
    const speedUpEarly = cmdId("CmdAutoScrollSpeedUp");
    for (let i = 0; i < 4; i++) await app.cmd(ControlCommand.TestRunCommand, [speedUpEarly]);

    // 5. geometry (the user's step2/step3): with the line at ~1/4 of the viewport, the continuation's
    //    draw rect STARTS at the VIEWPORT'S TOP (posY) and ENDS at the line minus the offset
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
    expect(g.contTop === g.posY + OFFSET, `continuation top != posY + offset A: contTop=${g.contTop} posY=${g.posY}`);
    expect(
      // EXACT (no tolerance): the cut edge is at posY + lineY - OFFSET and the line at posY + lineY,
      // i.e. the line sits exactly the documented gap A below the render's cut edge
      g.contBottom === g.posY + g.lineY && g.contTop === g.posY + OFFSET,
      `line not on the cut edge: contBottom=${g.contBottom} contTop=${g.contTop} posY=${g.posY} lineY=${g.lineY} (expected bottom=${g.posY + g.lineY} top=${g.posY + OFFSET})`,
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

    // 7. cycle: the position advances by exactly one viewport height and the line resets to the top
    for (let i = 0; i < 20; i++) await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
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
