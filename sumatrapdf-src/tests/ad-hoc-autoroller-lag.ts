// Autoroller item 4 — blue lag line O probe (fail-before / pass-after).
// RED before the fix: the TestAutorollerState response carries NO trailing lag field, and no
// drag branch exists (no drag branch, no lag advance, no lag output).
// LEGS:
//  1. hook exposes the trailing lag int (appended AFTER direction — positional parsers).
//  2. fresh isolate -> default O=0; O=0 geometry identical to today (advance == vpDy,
//     contBottom == lineY).
//  3. drag the blue line up -> O>0; advance == vpDy-O; hook lag == O; blue pixels at row
//     vpDy-O in a canvas screenshot.
//  3b. second drag up increases O (>=80 px, DPI +/-25% tolerant).
//  4. clamps: drag to top -> O == vpDy-1; drag past bottom -> O == 0.
//  5. reverse (wheel-up at cycle start) reverts -(vpDy-O) with O>0 (default speed — px-delta
//     leg per amendment (d)).
//  6. wheel + drag concurrency: wheel events after drags leave the app healthy.
// Posted mouse coords may arrive DPI-virtualized x1.25 (repo learning 2026-10-16): every drag
// tries raw + /1.25 start rows, and assertions use hook invariants (lag values, clamps), not
// assumed pixels.
import { readFileSync, writeFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp, type LaunchedApp } from "./harness/app.ts";
import { expect, expectEventually } from "./harness/expect.ts";
import { cmdId, runStandalone, tmpPath } from "./util.ts";
import { findCanvas, waitForFrame } from "./win-automation.ts";
import {
  captureWindowToPng,
  enumChildWindows,
  enumWindows,
  getClassName,
  getClientRect,
  getWindowText,
  postMessage,
} from "./winapi.ts";

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

const WM_MOUSEMOVE = 0x0200;
const WM_LBUTTONDOWN = 0x0201;
const WM_LBUTTONUP = 0x0202;
const WM_MOUSEWHEEL = 0x020a;
const MK_LBUTTON = 0x0001;

// 2-page tall colour fixture generated at RUNTIME (page 1 = full-page RED, page 2 = full-page
// BLUE, 612x6000pt each -> ~14 viewports of document at the default window): no tracked binary.
function makeLagFixture(path: string): string {
  const pageW = 612;
  const pageH = 6000;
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

// pid-based lookup (win-automation waitForFrame/findCanvas) — title-based enum was unreliable
// across the isolate harness (frame title timing); the pid is always known from the spawn.
async function findCanvasFor(app: LaunchedApp): Promise<number> {
  const frame = await waitForFrame(app.proc.pid, 15000);
  return frame ? findCanvas(frame) : 0;
}

interface St {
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
  nParts: number;
  dir: number;
  lag?: number; // trailing field appended by item 4 (undefined on pre-item-4 builds)
}

// Positional decode of the TestAutorollerState response. Layout (see SumatraControl.cpp):
// 0..10 fixed scalars, 11..26 toolbar rects, 27 label, 28..31 diagnostics, 32.. parts (n*9),
// then 4 dropdown fields, then direction, then (item 4) lag LAST.
function parseSt(res: unknown): St | null {
  if (!Array.isArray(res) || res.length < 32) return null;
  const nParts = Math.min(Number(res[31] ?? 0), 6);
  const dirIdx = 32 + nParts * 9 + 4;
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
    nParts: Number(res[31] ?? 0),
    dir: Number(res[dirIdx] ?? NaN),
    lag: res.length > dirIdx + 1 ? Number(res[dirIdx + 1]) : undefined,
  };
}

async function readState(app: LaunchedApp): Promise<St> {
  const st = parseSt(await app.cmd(ControlCommand.TestAutorollerState, []));
  if (!st) throw new Error("TestAutorollerState bad response");
  return st;
}

// Amendment (d): lag legs press SpeedUp to the ceiling ONCE (asserted) and keep max for waits.
async function speedToCeiling(app: LaunchedApp, tag: string): Promise<number> {
  const speedUp = cmdId("CmdAutoScrollSpeedUp");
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
    await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
    await sleep(200);
    const again = (await readState(app)).lineSpeed;
    if (again > cur) {
      cur = again;
      continue;
    }
    break;
  }
  expect(presses < 80 && cur > from, `${tag}: speed-up never reached the ceiling (${from} -> ${cur})`);
  console.log(`[lag] ${tag}: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
  return cur;
}

// The reverse leg is a px-delta leg (amendment d): default speed keeps the wheel-scrub timing
// deterministic at the cycle start.
async function slowDown(app: LaunchedApp, max: number): Promise<number> {
  const speedDown = cmdId("CmdAutoScrollSpeedDown");
  let cur = (await readState(app)).lineSpeed;
  for (let i = 0; i < 150 && cur > max; i++) {
    await app.cmd(ControlCommand.TestRunCommand, [speedDown]);
    await sleep(50);
    cur = (await readState(app)).lineSpeed;
  }
  expect(cur <= max, `speed-down never reached <= ${max} (got ${cur})`);
  return cur;
}

async function waitCycle(app: LaunchedApp, cycles: number, label: string): Promise<St> {
  return expectEventually(
    async () => {
      const st = await readState(app);
      if (st.active === 0) {
        await app.cmd(ControlCommand.TestAutorollerState, [1]); // end-of-doc stop is legitimate: restart
        return null;
      }
      return st.cycleCount > cycles ? st : null;
    },
    { timeoutMs: 90000, intervalMs: 100, label },
  );
}

function lparam(x: number, y: number): number {
  return (((y & 0xffff) << 16) | (x & 0xffff)) >>> 0;
}

async function dragTo(
  app: LaunchedApp,
  canvas: number,
  x: number,
  fromRow: number,
  toRow: number,
  scale: number,
): Promise<void> {
  const fy = Math.round(fromRow * scale);
  const ty = Math.round(toRow * scale);
  postMessage(canvas, WM_LBUTTONDOWN, MK_LBUTTON, lparam(x, fy));
  await sleep(120);
  postMessage(canvas, WM_MOUSEMOVE, MK_LBUTTON, lparam(x, ty));
  await sleep(120);
  postMessage(canvas, WM_LBUTTONUP, 0, lparam(x, ty));
  await sleep(150);
}

// Drag the blue line: the START row must land within the hit tolerance AND the MOVE target
// must land where the app computes O from. Posted coords may arrive DPI-virtualized x1.25
// (repo learning 2026-10-16; VERIFIED in sumlog: posted 637 -> received 797, posted 796 ->
// received 995) — the whole (start, move) pair is scaled together per attempt: raw pair,
// then /1.25 pair. The first attempt that changes the lag wins; unchanged = both missed ->
// caller assertion fails loudly.
async function dragBlueRow(
  app: LaunchedApp,
  canvas: number,
  x: number,
  startRow: number,
  toRow: number,
  before: number,
): Promise<number> {
  for (const scale of [1, 1 / 1.25]) {
    await dragTo(app, canvas, x, startRow, toRow, scale);
    const st = await readState(app);
    if (st.lag !== undefined && st.lag !== before) {
      return st.lag;
    }
  }
  return before;
}

async function wheel(app: LaunchedApp, canvas: number, notches: number): Promise<void> {
  const delta = notches * 120;
  postMessage(canvas, WM_MOUSEWHEEL, (delta << 16) >>> 0, 0);
  await sleep(130);
}

// ---- followup 134 item 4: dialog open/save helpers ----

// Find the Trim Config dialog HWND by title (reverse-test pattern).
function findTrimDialog(): number {
  let dlg = 0;
  enumWindows((h) => {
    const t = getWindowText(h);
    if (t && t.includes("Trim Config")) {
      dlg = h;
      return false;
    }
    return true;
  });
  return dlg;
}

// Open Trim Config via the command seam. The dialog PAUSES the autoroller (active=0) and the
// blue-lag drag gate now requires trim open (followup 134: paint + drag are trim-time only).
async function openTrimConfig(app: LaunchedApp): Promise<number> {
  await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdTrimConfig")]);
  await sleep(350);
  const dlg = findTrimDialog();
  expect(dlg !== 0, "Trim Config dialog window not found after CmdTrimConfig");
  return dlg;
}

// Close via SAVE (the check-mark button = the FIRST Button child; it is the default button, so
// Enter runs it too). OnSave KEEPS the dragged O and resumes the autoroller; OnCancel/WM_CLOSE
// would RESTORE the pre-dialog O — drag legs must not use them.
async function closeTrimViaSave(app: LaunchedApp, dlg: number): Promise<void> {
  let btnSave = 0;
  enumChildWindows(dlg, (h) => {
    if (getClassName(h) === "Button") {
      btnSave = h;
      return false;
    }
    return true;
  });
  expect(btnSave !== 0, "no Button child found in Trim Config dialog (Save not reachable)");
  postMessage(btnSave, 0x00f5 /* BM_CLICK */, 0, 0);
  await sleep(400);
  let st = await readState(app);
  if (st.active === 0 && st.mode === 1) {
    // BM_CLICK did not take (message-loop routing): fall back to the default-button Enter
    postMessage(dlg, 0x0100 /* WM_KEYDOWN */, 0x0d, 1);
    postMessage(dlg, 0x0102 /* WM_CHAR */, 0x0d, 1);
    postMessage(dlg, 0x0101 /* WM_KEYUP */, 0x0d, 0x00010001);
    await sleep(400);
    st = await readState(app);
  }
  expect(
    !(st.active === 0 && st.mode === 1),
    `Save did not close the Trim Config dialog (still open: active=${st.active} mode=${st.mode})`,
  );
}

// Peru row detector (RGB 205,133,63) — capture-sanity check for the trim-OFF leg.
function rowPeruFraction(img: { w: number; h: number; bpp: number; data: Buffer }, y: number): number {
  let hits = 0;
  let total = 0;
  for (let x = 0; x < img.w; x += 8) {
    const i = y * img.w * img.bpp + x * img.bpp;
    const r = img.data[i];
    const g = img.data[i + 1];
    const b = img.data[i + 2];
    total++;
    if (r > 150 && b < 110 && g > 90 && g < 190) hits++;
  }
  return total ? hits / total : 0;
}

// --- minimal PNG decode (8-bit RGB/RGBA, zlib IDAT) for the blue-line pixel check ---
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
    } else if (type === "IEND") break;
    pos += 12 + len;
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
      const c = x >= bpp && y > 0 ? prev[x] : 0;
      let v = line[x];
      if (filter === 1) v += a;
      else if (filter === 2) v += b;
      else if (filter === 3) v += (a + b) >> 1;
      else if (filter === 4) {
        const p = a + b - c;
        const pa = Math.abs(p - a);
        const pb = Math.abs(p - b);
        const pc = Math.abs(p - c);
        v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      }
      cur[x] = v & 0xff;
    }
    prev = Buffer.from(cur);
  }
  return { w, h, bpp, data: out };
}

function rowBlueFraction(img: PngImg, y: number): number {
  let hits = 0;
  let total = 0;
  for (let x = 0; x < img.w; x += 8) {
    const i = y * img.w * img.bpp + x * img.bpp;
    const r = img.data[i];
    const g = img.data[i + 1];
    const b = img.data[i + 2];
    total++;
    if (b > 150 && r < 100 && g < 130) hits++;
  }
  return total ? hits / total : 0;
}

export async function testit(): Promise<void> {
  const pdf = makeLagFixture(tmpPath("autoroller-lag-fixture.pdf"));
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(700);
    const started = parseSt(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(!!started && started.active === 1, "autoroller did not start");
    const canvas = await findCanvasFor(app);
    expect(canvas !== 0, "canvas not found");
    // getClientRect returns {left,top,right,bottom} — NOT dx/dy (2026-10-16 trap)
    const cr = getClientRect(canvas);
    const cx = Math.floor((cr.right - cr.left) / 2);

    // LEG 1 (fail-before discriminator): the hook must expose the trailing lag field.
    let st = await readState(app);
    expect(
      st.lag !== undefined,
      "FAIL-BEFORE: TestAutorollerState exposes no trailing lag field (item 4 not landed: " +
        "no drag branch, no lag advance, no lag output)",
    );
    console.log(`[lag] LEG1 hook lag field present (dir=${st.dir} lag=${st.lag})`);

    // Amendment (d): speed at ceiling, asserted ONCE; all waits below keep max. (Default
    // speed is too slow for a bounded full-cycle wait — the existing probe speeds up first.)
    await speedToCeiling(app, "lag-probe");

    // LEG 2: fresh isolate -> new default O=0; O=0 geometry identical to today.
    expect(st.lag === 0, `fresh isolate must report lag 0 (got ${st.lag})`);
    const y0 = st.posY;
    const c0 = st.cycleCount;
    const vpDy = st.vpDy;
    // band invariant (contBottom == lineY) only meaningful once the line left the top
    // (avail <= 0 -> geom reports contTop/contBottom = -1 by design)
    expect(
      st.contBottom === -1 || (st.contBottom === st.lineY && st.contTop === 0),
      `O=0 band invariant broken: contBottom=${st.contBottom} lineY=${st.lineY} contTop=${st.contTop}`,
    );
    st = await waitCycle(app, c0, "O=0 first cycle");
    expect(st.posY - y0 === vpDy, `O=0 advance must be exactly vpDy: got ${st.posY - y0}, vpDy=${vpDy}`);
    console.log(`[lag] LEG2 O=0: advance == vpDy (${vpDy}) OK`);
    captureWindowToPng(canvas, tmpPath("autoroller-lag-O0.png"));

    // ---- followup 134 item 4: the blue lag line is the TRIM-TIME handle for O ----
    // LEG 0a (trim OFF): no blue line may paint while the Trim Config dialog is CLOSED.
    // Pre-fix the paint was unconditional -> RED. O is re-armed by a trim-closed drag
    // (pre-fix that drag works and puts the blue row INSIDE the capture; post-fix the drag
    // is gated -> O stays 0, the row falls outside the truncated capture, and the WHOLE
    // capture must be blue-free). The peru row must exist (capture sanity — checked AFTER
    // the blue scan so a pre-fix pass fails on the discriminator, not the sanity).
    {
      const stA = await readState(app);
      const rowA = stA.vpDy - stA.lag! - 2;
      await dragBlueRow(app, canvas, cx, rowA, rowA - 200, stA.lag!);
      const shotA = tmpPath("autoroller-lag-trimoff.png");
      captureWindowToPng(canvas, shotA);
      const stA2 = await readState(app); // read AFTER the capture: the line keeps moving
      const imgA = decodePng(readFileSync(shotA));
      let blueRows = 0;
      for (let r = 0; r < imgA.h; r++) if (rowBlueFraction(imgA, r) > 0.5) blueRows++;
      expect(
        blueRows === 0,
        `trim-OFF leg: ${blueRows} blue rows while the Trim Config dialog is CLOSED (shot ${shotA}, lag=${stA2.lag}) — the blue lag line must paint ONLY while trim config is open`,
      );
      let peruFound = false;
      // the line DESCENDS (direction +1) and keeps moving between the capture and the state
      // read (ceiling 80px/s; capture+RPC+decode ~0.1-0.4s) — the captured peru row sits at or
      // ABOVE the read-time row: window [-48, +4] covers it (a tight ±8 missed at lineY=193,
      // VERIFIED gate run 2026-12-16)
      const peruRow = Math.round(stA2.lineY);
      for (let r = Math.max(0, peruRow - 48); r <= Math.min(imgA.h - 1, peruRow + 4); r++) {
        if (rowPeruFraction(imgA, r) > 0.5) {
          peruFound = true;
          break;
        }
      }
      expect(peruFound, `trim-off capture sanity: no peru row at lineY=${stA2.lineY} in ${shotA}`);
      console.log(
        `[lag] LEG0a trim-OFF: no blue rows in capture (lag after trim-closed drag=${stA2.lag}, shot ${shotA}) OK`,
      );
    }

    // LEG 0b (trim ON): the blue lag line paints ONLY while the dialog is open, and the drag
    // WORKS with the dialog open (amendment (d) discriminator: a drag AT lagRow must change O;
    // if a red trim line within tolerance steals the click, this expect fails -> BLOCKED item).
    {
      const dlg = await openTrimConfig(app);
      const stP = await readState(app);
      expect(
        stP.active === 0 && stP.mode === 1,
        `dialog did not pause the autoroller (active=${stP.active} mode=${stP.mode})`,
      );
      const lag0 = stP.lag!;
      const row0 = stP.vpDy - lag0;
      const lag1 = await dragBlueRow(app, canvas, cx, row0 - 2, row0 - 2 - 250, lag0);
      expect(
        lag1 > lag0,
        `trim-ON leg: drag at lagRow with the dialog open must change O (stuck at ${lag0} — a red trim line may be stealing the click within tolerance)`,
      );
      const stP2 = await readState(app);
      const shotB = tmpPath("autoroller-lag-trimon.png");
      captureWindowToPng(canvas, shotB);
      const imgB = decodePng(readFileSync(shotB));
      const blueRowB = stP2.vpDy - stP2.lag!;
      let blueFound = false;
      for (let r = Math.max(0, blueRowB - 2); r <= Math.min(imgB.h - 1, blueRowB + 2); r++) {
        if (rowBlueFraction(imgB, r) > 0.5) {
          blueFound = true;
          break;
        }
      }
      expect(
        blueFound,
        `no blue lag line at row vpDy-O=${blueRowB} (+/-2) WHILE the dialog is open in ${shotB}`,
      );
      await closeTrimViaSave(app, dlg);
      const stP3 = await readState(app);
      expect(stP3.lag === stP2.lag, `Save must keep the dragged O (was ${stP2.lag}, now ${stP3.lag})`);
      expect(stP3.active === 1, `Save must resume the autoroller (active=${stP3.active})`);
      console.log(
        `[lag] LEG0b trim-ON: drag changed O ${lag0} -> ${lag1}, blue visible at row ${blueRowB}, Save kept O + resumed OK (shot ${shotB})`,
      );
    }

    // LEG 3: drag the blue line UP -> O>0; advance == vpDy-O; hook lag == O.
    // Drag distance 250 (not 120): on this 125%-DPI machine the PrintWindow capture is
    // truncated to ~0.8x the app's logical canvas height (VERIFIED: vpDy=798 -> capture
    // 638px, 1:1 row mapping proven via the peru line), so the blue row (vpDy-O) lands
    // INSIDE the capture only when O > ~0.25*vpDy.
    // followup 134: the drag gate requires trim OPEN — open the dialog first, drag, close via
    // SAVE (OnSave keeps O; OnCancel/WM_CLOSE would restore it). Blue-pixel evidence moved to
    // LEG 0b (paints only while open now).
    {
      const dlg = await openTrimConfig(app);
      st = await readState(app);
      const blueRow0 = st.vpDy - st.lag!;
      const lagA = await dragBlueRow(app, canvas, cx, blueRow0 - 2, blueRow0 - 2 - 250, st.lag!);
      expect(lagA > st.lag!, `drag up must increase O (before=${st.lag!}, after=${lagA})`);
      await closeTrimViaSave(app, dlg);
    }
    st = await readState(app);
    const lagNow = st.lag!;
    const cA = st.cycleCount;
    const yA = st.posY;
    st = await waitCycle(app, cA, "O>0 cycle");
    expect(
      st.posY - yA === st.vpDy - lagNow,
      `advance must be vpDy-O: got ${st.posY - yA}, expected ${st.vpDy - lagNow} (O=${lagNow})`,
    );
    console.log(`[lag] LEG3 O=${lagNow}: advance == vpDy-O OK`);

    // LEG 3c: a second drag up increases O further (>=80 px, DPI +/-25% tolerant).
    {
      const dlg = await openTrimConfig(app);
      st = await readState(app);
      const blueRow2 = st.vpDy - st.lag!;
      const lagB = await dragBlueRow(app, canvas, cx, blueRow2 - 2, blueRow2 - 2 - 100, st.lag!);
      expect(lagB - st.lag! >= 80, `second drag up must increase O by >=80 (got ${st.lag!} -> ${lagB})`);
      console.log(`[lag] LEG3c drag up again: O ${st.lag!} -> ${lagB} OK`);
      await closeTrimViaSave(app, dlg);
    }

    // LEG 4: clamps. Drag to the top -> O == vpDy-1; drag past the bottom -> O == 0.
    {
      const dlg = await openTrimConfig(app);
      st = await readState(app);
      const lagTop = await dragBlueRow(app, canvas, cx, st.vpDy - st.lag! - 2, 0, st.lag!);
      expect(lagTop === st.vpDy - 1, `drag to top must clamp O to vpDy-1 (got ${lagTop}, vpDy-1=${st.vpDy - 1})`);
      console.log(`[lag] LEG4a clamp top: O == vpDy-1 (${st.vpDy - 1}) OK`);
      await closeTrimViaSave(app, dlg);
    }
    {
      const dlg = await openTrimConfig(app);
      st = await readState(app);
      const lagBot = await dragBlueRow(app, canvas, cx, st.vpDy - st.lag! - 2, st.vpDy + 40, st.lag!);
      expect(lagBot === 0, `drag past bottom must clamp O to 0 (got ${lagBot})`);
      console.log("[lag] LEG4b clamp bottom: O == 0 OK");
      await closeTrimViaSave(app, dlg);
    }

    // LEG 5: reverse with O>0 reverts -(vpDy-O). Default speed (px-delta leg, amendment d):
    // wheel-scrub timing at the cycle start must be deterministic.
    // Post-fix the scrub-result WRAP trigger (1c) fires event-side (no prev==0 timing window);
    // still slow to the default floor for deterministic px timing (px-delta leg stays at
    // default speed per amendment (b) — VERIFIED: the proven reverse probe runs at default
    // speed for the same reason).
    await slowDown(app, 10);
    {
      const dlg = await openTrimConfig(app);
      st = await readState(app);
      const lagR = await dragBlueRow(app, canvas, cx, st.vpDy - 2, st.vpDy - 2 - 100, st.lag!);
      expect(lagR > 0, `re-arm O>0 for the reverse leg (got ${lagR})`);
      await closeTrimViaSave(app, dlg);
    }
    // Catch the reverse the SAME WAY as the proven reverse probe (ad-hoc-autoroller-reverse.ts
    // leg setup): keep wheeling up (one notch per iteration, read in between); the scrub
    // clamps the line near 0 and the next wheel-up with prev==0 fires the fast path — the
    // line JUMPS to the bottom and cycleCount drops by exactly 1. Never aim for an exact
    // lineY==0: the tick re-adds a few px between reads (raced into a loop, VERIFIED).
    let pre = await readState(app);
    let reverted: { s: St; pre: St } | null = null;
    for (let i = 0; i < 120 && reverted === null; i++) {
      if (pre.active === 0) {
        await app.cmd(ControlCommand.TestAutorollerState, [1]);
        await sleep(200);
        pre = await readState(app);
        continue;
      }
      // post + read immediately (NO sleep): the scrub->reverse window is ~167ms at default
      // speed; the wheel()+RPC round trip alone fits inside it
      postMessage(canvas, WM_MOUSEWHEEL, (120 << 16) >>> 0, 0);
      const s = await readState(app);
      // the jump + cycleCount-1 can only come from the reverse fast path (a forward cycle
      // would RAISE cycleCount and reset the line to 0, never jump it to the bottom)
      if (s.lineY > s.vpDy * 0.5 && s.cycleCount === pre.cycleCount - 1) {
        reverted = { s, pre };
        break;
      }
      pre = s;
    }
    expect(reverted !== null, "wheel-up at lineY==0 never fired the reverse (no bottom jump in 120 attempts)");
    await sleep(300);
    st = await readState(app);
    const rv = reverted!;
    expect(
      st.cycleCount === rv.pre.cycleCount - 1,
      `reverse must decrement cycleCount (got ${st.cycleCount}, expected ${rv.pre.cycleCount - 1})`,
    );
    expect(
      rv.s.posY - rv.pre.posY === -(rv.s.vpDy - rv.s.lag!),
      `reverse must step -(vpDy-O): got ${rv.s.posY - rv.pre.posY}, expected ${-(rv.s.vpDy - rv.s.lag!)} (O=${rv.s.lag})`,
    );
    console.log(`[lag] LEG5 reverse reverts -(vpDy-O) with O=${rv.s.lag} OK`);

    // LEG 6: wheel/speed concurrency — wheel events after drags leave the app healthy.
    for (let i = 0; i < 3; i++) await wheel(app, canvas, -1);
    const alive = await readState(app);
    expect(alive.ok === 1, "app unhealthy after wheel/drag concurrency");
    console.log("[lag] LEG6 wheel+drag concurrency OK");

    captureWindowToPng(canvas, tmpPath("autoroller-lag-final.png"));
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
