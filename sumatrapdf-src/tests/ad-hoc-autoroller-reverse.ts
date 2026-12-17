// Autoroller STABLE REVERSE SEQUENCE probe (item 1b — direction mode).
// fail-before: legs c/d/e/trim/f/g FAIL on the transient item-1 revert (wheel-up at lineY==0
// jumps back one viewport, but the next tick re-cycles forward — flicker, user REJECTED);
// leg h (speed path) passes on both. Legs COLLECT failures and throw at the end (no
// silent skip): the fail-before run shows every broken leg at once.
// PROBE-FIX note (2026-12-17): the RED run's leg d + leg h FAILURES were probe-design
// defects, not product regressions — leg d expected the probe-START vpDy (828) but the
// wrap ran at a LATER vpDy (798; window/layout changed between samples); leg h measured
// rate0 while the line was PARKED at the doc top (0px by design). Both anchors fixed:
// leg d anchors the step to the pre-wrap sample's vpDy (+ one bounded re-run on drift),
// leg h measures AFTER leg g while running forward mid-document.
// Pass-after: wheel-up/arrow-up = reverse (the line ASCENDS bottom->top; the band ALWAYS
// shows the FORWARD-neighbor viewport — posY + cycle step — shrinking bottom->top, the
// phase2 unified anchor: direction changes ONLY the line motion + boundary actions); the
// reverse boundary decrements posY by one step + cycleCount and wraps the line to the
// bottom with the band FULL (= the viewport just left, stable); at the doc top it PARKS
// (lineY=0, active stays 1, no spin, no stop); wheel-down resumes forward descent (no
// jump); direction persists across a mid-reverse trim-config pause/resume. Speed path
// untouched (leg h).
// Leg order: setup(cycles) -> scrub-to-top + trigger -> trim(mid-reverse) -> c(+e
// inline, the sampling window) -> d -> f(park) -> g(resume) -> h(speed, AFTER g: the
// baseline needs a RUNNING-FORWARD mid-document line). The band anchor (e) is
// captured INSIDE the c window on the first in-range descending sample (+ the FULL-band
// wrap sample at the first wrap) — by the time the window ends the reverse may already be
// parked, and a parked line has no band.
// The direction int is appended LAST in the TestAutorollerState response (item-1b hook
// seam — item 4 appends its lag after it); index = 32 + min(nParts,6)*9 + 4. On the old
// (pre-1b) response that index is past the end -> dir=null (the old-code run never needs
// the field: legs c/d/e/trim/f/g fail on BEHAVIOR, not on a missing field).
// Fixture: the tracked 8-page grid (same cell scheme as autoroller-grid.pdf; 8 viewports
// of headroom so the end-stop cannot land mid-sequence).
import { join } from "node:path";
import { readFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp, type LaunchedApp } from "./harness/app.ts";
import { ROOT, cmdId, runStandalone, tmpPath } from "./util.ts";
import { cellFromColor } from "./gen-autoroller-grid.ts";
import { CANVAS_CLASS, FRAME_CLASS } from "./win-automation.ts";
import { captureWindowToPng, enumChildWindows, enumWindows, getClassName, getWindowText, postMessage } from "./winapi.ts";

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
const WM_MOUSEWHEEL = 0x020a;
const WM_CLOSE = 0x0010;

// find the canvas child window (SUMATRA_PDF_CANVAS) under the frame titled with the fixture
function findCanvasHwnd(pdfName: string): number {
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

// --- minimal PNG decoder (8-bit RGB/RGBA, zlib IDAT) for the band-mirror leg ---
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
      const c = prev[x - bpp];
      let v = line[x];
      if (filter === 1) v = (v + a) & 0xff;
      else if (filter === 2) v = (v + b) & 0xff;
      else if (filter === 3) v = (v + ((a + b) >> 1)) & 0xff;
      else if (filter === 4) {
        const p = a + b - c;
        const pa = Math.abs(p - a);
        const pb = Math.abs(p - b);
        const pc = Math.abs(p - c);
        let pr: number;
        if (pa <= pb && pa <= pc) pr = a;
        else if (pb <= pc) pr = b;
        else pr = c;
        v = (v + pr) & 0xff;
      }
      cur[x] = v;
    }
    prev = Buffer.from(cur);
  }
  return { w, h, bpp, data: out };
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
  dir: number | null; // +1 forward / -1 reverse; null = the field is absent (pre-1b response)
  nParts: number;
}

function parseSt(r: unknown[]): St {
  const nParts = Number(r[31] ?? 0);
  const di = 32 + Math.min(nParts, 6) * 9 + 4; // direction appended LAST (item-1b hook seam)
  const dv = r[di];
  return {
    ok: Number(r[0]),
    mode: Number(r[1]),
    active: Number(r[2]),
    lineY: Number(r[3]),
    lineSpeed: Number(r[4]),
    cycleCount: Number(r[5]),
    eta: Number(r[6]),
    posY: Number(r[7]),
    vpDy: Number(r[8]),
    contTop: Number(r[9]),
    contBottom: Number(r[10]),
    dir: typeof dv === "number" && (dv === 1 || dv === -1) ? dv : null,
    nParts,
  };
}

async function readState(app: LaunchedApp): Promise<St> {
  const res = (await app.cmd(ControlCommand.TestAutorollerState, [])) as unknown[];
  if (!Array.isArray(res) || res.length < 11) throw new Error("TestAutorollerState bad response");
  return parseSt(res);
}

const med = (a: number[]): number => {
  const s = a.slice().sort((p, q) => p - q);
  return s[Math.floor(s.length / 2)];
};

export async function testit(): Promise<void> {
  if ((ControlCommand as unknown as Record<string, unknown>).TestAutorollerState === undefined) {
    throw new Error("FAIL-BEFORE: the Autoroller control hook TestAutorollerState is missing");
  }
  const pdf = join(ROOT, "tests", "autoroller-grid-8p.pdf");
  const app = await launchApp({ args: [pdf], isolate: true });
  const failures: string[] = [];
  const fail = (msg: string): void => {
    failures.push(msg);
    console.log(`[reverse] FAIL: ${msg}`);
  };
  const pass = (leg: string, msg: string): void => console.log(`[reverse] PASS ${leg}: ${msg}`);
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(500);
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(700);
    const st0pre = await readState(app);
    await app.cmd(ControlCommand.TestAutorollerState, [1]); // switch to Autoroller mode AND start
    await sleep(300);
    const st0 = await readState(app);
    if (!(st0.ok === 1 && st0.mode === 1 && st0.active === 1)) {
      throw new Error("autoroller did not start: " + JSON.stringify(st0));
    }
    void st0pre;
    const vpDy = st0.vpDy;
    if (vpDy <= 100) throw new Error("viewport height implausible: " + vpDy);
    const canvasHwnd = findCanvasHwnd(pdf.split("\\").pop()!.split("/").pop()!);
    if (canvasHwnd === 0) throw new Error("canvas not found");
    const wheel = (delta: number): void => {
      postMessage(canvasHwnd, WM_MOUSEWHEEL, ((delta & 0xffff) << 16) >>> 0, 0);
    };
    const restart = async (): Promise<void> => {
      await app.cmd(ControlCommand.TestAutorollerState, [1]);
    };

    // Leg h (SPEED path) MOVED to the END (after leg g): its baseline must be measured while
    // the roller is RUNNING FORWARD mid-document — here, at probe start, the line can be
    // PARKED at the doc top (lineY=0, movement 0 by design) and the rate0 baseline is
    // meaningless (the RED run measured rate0=0 there). `up` stays here: the speed-max
    // retrofit below still presses to the ceiling BEFORE setup so every later leg runs fast.
    const up = cmdId("CmdAutoScrollSpeedUp");
    // Press to the MAXIMUM speed until the hook's lineSpeed STOPS increasing (the product's
    // kMaxSpeedMultiplier = 0.4f ceiling) — replaces the old fixed 31-press count. The speed
    // control is asserted to reach the ceiling ONCE per probe run here (the subject stays
    // proven); every later leg inherits the max (the multiplier persists until changed).
    {
      const from = (await readState(app)).lineSpeed;
      let cur = from;
      let presses = 0;
      for (; presses < 80; presses++) {
        await app.cmd(ControlCommand.TestRunCommand, [up]);
        await sleep(80); // let the hook publish the new speed before the next read
        const next = (await readState(app)).lineSpeed;
        if (next > cur) {
          cur = next;
          continue;
        }
        // no increase: confirm with one more press (the hook may publish a tick late)
        await app.cmd(ControlCommand.TestRunCommand, [up]);
        await sleep(200);
        const again = (await readState(app)).lineSpeed;
        if (again > cur) {
          cur = again;
          continue;
        }
        break; // two consecutive no-increase reads -> at the ceiling
      }
      if (presses >= 80 || cur <= from) {
        fail(`speed retrofit: lineSpeed never reached the ceiling (${from} -> ${cur}, presses=${presses})`);
        throw new Error("reverse probe: " + failures.join(" | "));
      }
      pass("speed-max", `lineSpeed at the ceiling after ${presses} presses (${from} -> ${cur})`);
    }

    // ---- setup: reach at least TWO forward cycles (posY > 0, cycles on the books).
    // End-of-document stop is legitimate on a short run: self-heal restart and keep going.
    let nBase = 0;
    {
      const deadline = Date.now() + 150000;
      let lastLog = 0;
      while (Date.now() < deadline && nBase === 0) {
        const st = await readState(app);
        if (st.active === 0) {
          await restart();
          await sleep(200);
          continue;
        }
        if (Date.now() - lastLog > 10000) {
          lastLog = Date.now();
          console.log(`[reverse] setup: cycleCount=${st.cycleCount} posY=${st.posY} lineY=${st.lineY} vpDy=${st.vpDy}`);
        }
        if (st.cycleCount >= 2) nBase = st.cycleCount;
        else await sleep(100);
      }
    }
    if (nBase === 0) {
      fail("leg setup: no 2 forward cycles reached within 150s (cannot test the reverse)");
      throw new Error("reverse probe: " + failures.join(" | "));
    }

    // ---- drive the line UP to the cycle start and CATCH THE REVERT (same proven pattern as
    // mode-semantics §11 Leg A): each wheel-up lowers the line 48px (ticks add a few), so the
    // line stays near 0 until the revert jumps it to the BOTTOM — that jump is the detection.
    // In the new code the revert engages the stable reverse (direction=-1) and it must hold
    // by itself; in the old code it is the transient revert (the next tick re-cycles forward).
    let reverted: St | null = null;
    {
      let pre = await readState(app);
      for (let i = 0; i < 120 && reverted === null; i++) {
        if (pre.active === 0) {
          await restart();
          await sleep(200);
          pre = await readState(app);
          continue;
        }
        wheel(120); // up = revert scrub (-48px per notch)
        const s = await readState(app);
        if (s.lineY > s.vpDy * 0.5 && s.cycleCount <= pre.cycleCount) {
          reverted = s;
        }
        pre = s;
      }
    }
    if (!reverted) {
      fail("leg setup: wheel-up at lineY==0 never reverted (no bottom jump caught in 120 attempts)");
      throw new Error("reverse probe: " + failures.join(" | "));
    }
    await sleep(400); // settle: new code = stable reverse; old code = transient revert + forward re-cycle (net zero)
    const B0 = await readState(app);

    // ---- persistence: trim-config pause/resume MID-REVERSE (same pattern as mode-semantics
    // §12, placed here so the pause happens while the line is still descending). The pause
    // writes NO direction field -> it must persist; the line must freeze exactly.
    {
      let opened = false;
      try {
        await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdTrimConfig")]);
        opened = true;
        await sleep(350);
        const sPaused = await readState(app);
        if (!(sPaused.active === 0 && sPaused.mode === 1)) {
          fail(`leg trim: the dialog did not pause the autoroller (active=${sPaused.active} mode=${sPaused.mode})`);
        } else if (sPaused.dir !== -1) {
          fail(`leg trim: direction did not persist into the pause (dir=${sPaused.dir}, expected -1)`);
        } else {
          await sleep(450);
          const sFrozen = await readState(app);
          if (sFrozen.lineY !== sPaused.lineY) {
            fail(`leg trim: paused line not frozen (${sPaused.lineY} -> ${sFrozen.lineY})`);
          } else {
            let dlg = 0;
            enumWindows((h) => {
              const t = getWindowText(h);
              if (t && t.includes("Trim Config")) {
                dlg = h;
                return false;
              }
              return true;
            });
            if (dlg === 0) {
              fail("leg trim: Trim Config dialog window not found");
            } else {
              postMessage(dlg, WM_CLOSE, 0, 0);
              await sleep(450);
              const sResumed = await readState(app);
              if (!(sResumed.active === 1 && sResumed.dir === -1)) {
                fail(`leg trim: resume lost the reverse mode (active=${sResumed.active} dir=${sResumed.dir})`);
              } else {
                pass(
                  "trim",
                  `direction persisted across mid-reverse trim pause/resume (lineY frozen at ${sPaused.lineY}, dir=-1 resumed)`,
                );
              }
            }
          }
        }
      } finally {
        // best-effort: make sure the dialog is closed so the following legs can run
        if (opened) {
          let dlg2 = 0;
          enumWindows((h) => {
            const t = getWindowText(h);
            if (t && t.includes("Trim Config")) {
              dlg2 = h;
              return false;
            }
            return true;
          });
          if (dlg2 !== 0) postMessage(dlg2, WM_CLOSE, 0, 0);
          await sleep(300);
        }
      }
    }

    // ---- leg c (+ leg e inline): STABLE REVERSE sampling window. The line must ASCEND
    // (lineY decreases) with reverse-boundary wraps; posY must NEVER advance forward again
    // and cycleCount must never grow. Old code: the next tick re-cycles forward -> RED.
    // Leg e (band anchor: FORWARD-neighbor mid-ascent + FULL band at the wrap) is captured
    // inside this window (a parked line has no band; the window is the only guaranteed
    // descending time).
    let eResult: "pending" | "pass" | "fail" = "pending";
    let eDetail = "";
    let eWrapResult: "pending" | "pass" | "fail" = "pending";
    let eWrapDetail = "";
    const samples: St[] = [B0];
    {
      // Adaptive window: a full cycle is vpDy/rate (~16-23s at max speed), so sample every
      // 200ms and stop a few samples AFTER the first reverse wrap (enough for leg c's
      // stability + leg d's boundary math); hard cap 40s (the old-code run never wraps ->
      // the cap expires and leg c fails on the forward re-advance).
      const deadline = Date.now() + 40000;
      let wrapAt = -1;
      while (Date.now() < deadline) {
        await sleep(200);
        const st = await readState(app);
        samples.push(st);
        const i = samples.length - 1;
        // leg e: capture the band anchor while the line descends through the band-visible range.
        // Unified anchor: the band shows the FORWARD neighbor (posY + step) = content ONE STEP
        // DOWN the document; the grid's row 0 is the PDF page BOTTOM, so the band's cell rows
        // are SMALLER than the current viewport's below the line (rowAbove < rowBelow).
        if (eResult === "pending" && st.active === 1 && st.dir === -1 && st.lineY > vpDy * 0.3 && st.lineY < vpDy * 0.85) {
          for (let att = 0; att < 4; att++) {
            const shot = tmpPath("autoroller-reverse-band.png");
            captureWindowToPng(canvasHwnd, shot);
            const st2 = await readState(app);
            const img = decodePng(readFileSync(shot));
            const lineRow = Math.min(img.h - 1, Math.max(0, st2.lineY));
            const above: number[] = [];
            const below: number[] = [];
            for (let y = 8; y < img.h - 8; y += 12) {
              for (let x = 8; x < img.w - 8; x += 24) {
                const ii = (y * img.w + x) * img.bpp;
                const cell = cellFromColor(img.data[ii], img.data[ii + 1], img.data[ii + 2]);
                if (!cell) continue;
                if (y < lineRow - 10) above.push(cell.row);
                else if (y > lineRow + 10) below.push(cell.row);
              }
            }
            if (above.length <= 10 || below.length <= 10) {
              eDetail = `not enough cells (above=${above.length} below=${below.length})`;
              await sleep(300); // tiles still landing — retry
              continue;
            }
            const rowAbove = med(above);
            const rowBelow = med(below);
            if (rowBelow - rowAbove < 2) {
              // a wrong band is a real failure (ONE BACK / stale frame), not a retry case
              eResult = "fail";
              eDetail = `band is not the forward neighbor (ONE AHEAD): median row above=${rowAbove} below=${rowBelow} (lineY=${st2.lineY})`;
              break;
            }
            eResult = "pass";
            pass("e", `band shows the forward neighbor (ONE AHEAD) while reversing: median cell row above=${rowAbove} below=${rowBelow} (lineY=${st2.lineY})`);
            break;
          }
        }
        if (st.cycleCount < samples[i - 1].cycleCount) {
          // leg e wrap-moment (C2): the FIRST wrap sample — the band must be FULL (lineY≈vpDy,
          // real content from row 0) = the viewport just left (posY_new + step == posY_old, the
          // forward neighbor of the new position). A stale/flat frame fails (spread check).
          if (wrapAt < 0 && eWrapResult === "pending" && st.active === 1 && st.dir === -1) {
            // the wrap invalidate repaints ASYNC (ScheduleRepaint) — let the fresh band land
            // before capturing (the RED run caught a blank band racing the repaint: above=0)
            await sleep(350);
            const shotW = tmpPath("autoroller-reverse-wrap.png");
            captureWindowToPng(canvasHwnd, shotW);
            const stW = await readState(app);
            const imgW = decodePng(readFileSync(shotW));
            const lineRowW = Math.min(imgW.h - 1, Math.max(0, stW.lineY));
            const aboveW: number[] = [];
            let topCellsW = 0;
            for (let y = 8; y < imgW.h - 8; y += 12) {
              for (let x = 8; x < imgW.w - 8; x += 24) {
                const ii = (y * imgW.w + x) * imgW.bpp;
                const cell = cellFromColor(imgW.data[ii], imgW.data[ii + 1], imgW.data[ii + 2]);
                if (!cell) continue;
                if (y < lineRowW - 10) {
                  aboveW.push(cell.row);
                  if (y < imgW.h * 0.25) topCellsW++;
                }
              }
            }
            const spreadW = aboveW.length > 0 ? Math.max(...aboveW) - Math.min(...aboveW) : 0;
            if (stW.lineY <= vpDy * 0.75 || aboveW.length <= 10 || topCellsW < 5 || spreadW < 2) {
              eWrapResult = "fail";
              eWrapDetail = `wrap band not FULL: lineY=${stW.lineY}/${vpDy} above=${aboveW.length} topCells=${topCellsW} spread=${spreadW}`;
            } else {
              eWrapResult = "pass";
              eWrapDetail = `wrap band FULL: lineY=${stW.lineY}/${vpDy}, ${aboveW.length} cells from row 0 (${topCellsW} in top 25%, spread ${spreadW})`;
              pass("e-wrap", eWrapDetail);
            }
          }
          if (wrapAt < 0) wrapAt = i;
          else if (i - wrapAt >= 5) break;
        }
      }
    }
    if (eResult !== "pass") {
      fail(`leg e: band anchor — ${eDetail || "no in-range descending sample during the c window"}`);
    }
    if (eWrapResult !== "pass") {
      fail(`leg e wrap: band not FULL at the wrap — ${eWrapDetail || "no wrap sample captured during the c window"}`);
    }
    {
      const posMax = Math.max(...samples.map((s) => s.posY));
      const cycMax = Math.max(...samples.map((s) => s.cycleCount));
      const stopped = samples.find((s) => s.active !== 1);
      const dirBad = samples.filter((s) => s.dir !== -1);
      // monotone ascent between wraps (a wrap = cycleCount dropped between samples)
      let monotone = true;
      for (let i = 1; i < samples.length; i++) {
        if (samples[i].cycleCount < samples[i - 1].cycleCount) continue; // wrapped: lineY jumps to vpDy
        if (samples[i].lineY > samples[i - 1].lineY + 2) {
          monotone = false;
          break;
        }
      }
      const wrapObserved = samples.some((s, i) => i > 0 && s.cycleCount < samples[i - 1].cycleCount);
      const parkObserved = samples.some((s) => s.lineY === 0);
      if (stopped) {
        fail(`leg c: autoroller stopped during the reverse window (active=${stopped.active})`);
      }
      if (dirBad.length > 0) {
        fail(
          `leg c: direction field absent/inconsistent during reverse (${dirBad.length}/${samples.length} samples lack dir=-1; ` +
            `first=${JSON.stringify(dirBad[0] && { lineY: dirBad[0].lineY, posY: dirBad[0].posY, dir: dirBad[0].dir })})`,
        );
      }
      if (posMax > B0.posY) {
        fail(
          `leg c: reverse not stable — posY advanced forward again during the window ` +
            `(${B0.posY} -> max ${posMax}, cycleCount ${B0.cycleCount} -> max ${cycMax}; transient revert re-cycled)`,
        );
      }
      if (!monotone) {
        fail(`leg c: line does not ascend during reverse (lineY grew between samples; not reverse mode)`);
      }
      if (!wrapObserved && !parkObserved && samples[samples.length - 1].lineY >= B0.lineY) {
        fail(`leg c: no reverse wrap, no park, and no net ascent observed in the window`);
      }
      if (failures.every((f) => !f.startsWith("leg c"))) {
        pass(
          "c",
          `stable reverse: posY max ${posMax} (base ${B0.posY}), cycles max ${cycMax} (base ${B0.cycleCount}), ` +
            `lineY ${B0.lineY} -> ${samples[samples.length - 1].lineY}, wrap=${wrapObserved} park=${parkObserved}`,
        );
      }
    }

    // ---- leg d: REVERSE BOUNDARY math — at a wrap (cycleCount dropped between samples) the
    // position must decrease by exactly one step and the line must jump to the bottom.
    // PROBE-FIX: the expected step must be the vpDy AT THE WRAP INSTANT, not the probe-start
    // vpDy — the window/layout can change between samples (the RED run wrapped at vpDy=798
    // while the probe expected the start-time 828: dPosY=-798, expected -828 -> false FAIL).
    // Every poll returns vpDy+posY in ONE atomic response, so the step is anchored to the
    // sample RIGHT BEFORE the decrement. If vpDy moved >2px across the wrap window the pair
    // is untrustworthy -> ONE bounded re-run: keep polling for the next reverse-boundary
    // decrement whose vpDy window is stable (disclosed), never a widened tolerance.
    {
      const checkD = (pre: St, wr: St): string | null => {
        const dPos = wr.posY - pre.posY;
        const dCyc = pre.cycleCount - wr.cycleCount;
        const lineAtWrap = wr.lineY;
        if (Math.abs(dPos + pre.vpDy) > 10) {
          return `wrap did not move the position back by one step: dPosY=${dPos} (expected ${-pre.vpDy} = vpDy of the sample before the wrap)`;
        }
        if (dCyc !== 1) {
          return `wrap did not decrement cycleCount by exactly 1: d=${dCyc}`;
        }
        if (lineAtWrap < wr.vpDy * 0.5 || lineAtWrap > wr.vpDy + 2) {
          return `line did not jump to the bottom at the wrap: lineY=${lineAtWrap} (vpDy=${wr.vpDy})`;
        }
        return null;
      };
      let w = -1;
      for (let i = 1; i < samples.length; i++) {
        if (samples[i].cycleCount < samples[i - 1].cycleCount) {
          w = i;
          break;
        }
      }
      if (w < 0) {
        fail(`leg d: no reverse boundary (wrap) observed in the window — old code re-cycles forward instead`);
      } else {
        let pre = samples[w - 1];
        let wr = samples[w];
        let retryNote = "";
        const drift = Math.abs(wr.vpDy - pre.vpDy);
        let okToCheck = true;
        if (drift > 2) {
          // vpDy changed DURING the wrap window: the pair cannot anchor the step. ONE
          // bounded re-run — poll for the next reverse decrement with a stable vpDy window.
          console.log(`[reverse] leg d: vpDy drifted ${drift}px across the wrap window (${pre.vpDy} -> ${wr.vpDy}) — bounded re-run ONCE`);
          let got = false;
          const deadline = Date.now() + 60000;
          let prev = await readState(app);
          while (Date.now() < deadline && !got) {
            await sleep(200);
            const st = await readState(app);
            if (st.active === 0) {
              await restart();
              wheel(120); // re-assert the reverse intent after a restart
              await sleep(200);
              prev = st;
              continue;
            }
            if (st.cycleCount < prev.cycleCount && st.posY < prev.posY && Math.abs(st.vpDy - prev.vpDy) <= 2) {
              pre = prev;
              wr = st;
              retryNote = " [re-run: next stable reverse boundary]";
              got = true;
            }
            prev = st;
          }
          if (!got) {
            fail(
              `leg d: vpDy drifted ${drift}px across the wrap window (${pre.vpDy} -> ${wr.vpDy}) and the bounded re-run saw no stable reverse boundary within 60s`,
            );
            okToCheck = false;
          }
        }
        if (okToCheck) {
          const err = checkD(pre, wr);
          if (err !== null) {
            fail(`leg d: ${err}${retryNote}`);
          } else {
            pass(
              "d",
              `reverse boundary: posY ${pre.posY} -> ${wr.posY} (step ${-pre.vpDy} anchored to the pre-wrap sample's vpDy), ` +
                `cycle ${pre.cycleCount} -> ${wr.cycleCount}, lineY -> ${wr.lineY}${retryNote}`,
            );
          }
        }
      }
    }

    // ---- leg f: DOC-TOP PARK — with no cycles left on the books the reverse must PARK:
    // lineY stays 0, active stays 1, cycleCount unchanged, no forward re-advance. Old code:
    // no park concept — it spins (or the transient revert re-cycles) -> RED.
    {
      let parked: St | null = null;
      const deadline = Date.now() + 75000;
      while (Date.now() < deadline && !parked) {
        const st = await readState(app);
        if (st.active === 0) {
          await restart();
          wheel(120); // re-assert the reverse intent after a restart
          await sleep(200);
          continue;
        }
        if (st.lineY === 0 && st.cycleCount === 0) parked = st;
        else await sleep(100);
      }
      if (!parked) {
        const last = await readState(app);
        fail(
          `leg f: no park within 75s — old code has no park concept (last: active=${last.active} lineY=${last.lineY} ` +
            `cycleCount=${last.cycleCount} posY=${last.posY})`,
        );
      } else {
        await sleep(2500);
        const p1 = await readState(app);
        if (p1.active !== 1 || p1.lineY !== 0 || p1.cycleCount !== 0 || p1.posY !== parked.posY || p1.dir !== -1) {
          fail(
            `leg f: park not held after 2.5s (active=${p1.active} lineY=${p1.lineY} cycle=${p1.cycleCount} ` +
              `posY ${parked.posY} -> ${p1.posY} dir=${p1.dir})`,
          );
        } else {
          pass("f", `doc-top park held: active=1 lineY=0 cycleCount=0 posY frozen at ${parked.posY}, dir=-1`);
        }
      }
    }

    // ---- leg g: WHEEL-DOWN RESUME — after the park, wheel-down flips to forward and the
    // line descends again from its current value (scrub, no jump); the next boundary advances
    // the position forward again.
    {
      const g0 = await readState(app);
      wheel(-120);
      wheel(-120);
      wheel(-120);
      await sleep(60);
      const g1 = await readState(app);
      if (g1.dir !== 1) {
        fail(`leg g: wheel-down did not set direction=+1 (dir=${g1.dir})`);
      } else if (g1.lineY <= g0.lineY + 90) {
        fail(`leg g: wheel-down scrub missing (lineY ${g0.lineY} -> ${g1.lineY}; expected +~144)`);
      } else {
        let resumed: St | null = null;
        const deadline = Date.now() + 60000;
        while (Date.now() < deadline && !resumed) {
          const st = await readState(app);
          if (st.active === 0) {
            await restart();
            await sleep(200);
            continue;
          }
          if (st.cycleCount > g1.cycleCount || st.posY > g1.posY) resumed = st;
          else await sleep(100);
        }
        if (!resumed) {
          fail(`leg g: forward advance did not resume after wheel-down within 60s`);
        } else {
          pass(
            "g",
            `wheel-down resumed forward: dir=+1, lineY ${g0.lineY} -> ${g1.lineY}, then posY -> ${resumed.posY} cycle -> ${resumed.cycleCount}`,
          );
        }
      }
    }

    // ---- leg h: SPEED path regression — measured while the roller is RUNNING FORWARD
    // MID-DOCUMENT (after leg g resumed it): the RED run measured rate0 while the line was
    // PARKED at the doc top (lineY=0, dir=-1, movement 0 by design) -> meaningless 0px
    // baseline. Wait for active==1 && dir===+1 && lineY in (0.2..0.8)*vpDy (THROW if it
    // cannot be reached — loud fail, never skip), drop to the speed FLOOR (the pre-setup
    // speed-max left the multiplier AT the ceiling: no headroom to accelerate into),
    // measure rate0 at the floor, press SpeedUp to the ceiling asserting lineSpeed
    // increases, then rate1 over an equal window must exceed rate0*1.15.
    {
      const inMidRange = (st: St): boolean => st.active === 1 && st.dir === 1 && st.lineY > st.vpDy * 0.2 && st.lineY < st.vpDy * 0.8;
      const waitMid = async (ms: number): Promise<St | null> => {
        const deadline = Date.now() + ms;
        while (Date.now() < deadline) {
          const st = await readState(app);
          if (st.active === 0) {
            await restart();
            await sleep(200);
            continue;
          }
          if (inMidRange(st)) return st;
          await sleep(100);
        }
        return null;
      };
      if (!(await waitMid(60000))) {
        const last = await readState(app);
        throw new Error(
          "leg h: cannot measure the speed path — no running-forward mid-document state " +
            `(active=1, dir=+1, lineY in (0.2..0.8)*vpDy) within 60s after leg g; last: ${JSON.stringify({
              active: last.active,
              dir: last.dir,
              lineY: last.lineY,
              vpDy: last.vpDy,
              cycleCount: last.cycleCount,
            })}`,
        );
      }
      // drop to the speed floor (kMinSpeedMultiplier): the ceiling presses pre-setup guarantee
      // NO headroom at the ceiling, so "speed-up accelerates" is only provable from below.
      const down = cmdId("CmdAutoScrollSpeedDown");
      const fromFloor = (await readState(app)).lineSpeed;
      let floor = fromFloor;
      let floorPresses = 0;
      for (; floorPresses < 80; floorPresses++) {
        await app.cmd(ControlCommand.TestRunCommand, [down]);
        await sleep(80); // let the hook publish the new speed before the next read
        const next = (await readState(app)).lineSpeed;
        if (next < floor) {
          floor = next;
          continue;
        }
        // no decrease: confirm with one more press (the hook may publish a tick late)
        await app.cmd(ControlCommand.TestRunCommand, [down]);
        await sleep(200);
        const again = (await readState(app)).lineSpeed;
        if (again < floor) {
          floor = again;
          continue;
        }
        break; // two consecutive no-decrease reads -> at the floor
      }
      if (floorPresses >= 80 || floor >= fromFloor) {
        fail(`leg h: speed-down never lowered lineSpeed (${fromFloor} -> ${floor}, presses=${floorPresses}) — no baseline possible`);
        throw new Error("reverse probe: " + failures.join(" | "));
      }
      // rate0 at the floor, forward, mid-document — a real baseline (the RED run's
      // parked-top baseline was 0 by design)
      const a = await readState(app);
      await sleep(800);
      const b = await readState(app);
      const rate0 = b.lineY - a.lineY;
      // press SpeedUp back to the ceiling, asserting lineSpeed increases (bounded, same
      // pattern as the pre-setup speed-max block)
      const fromUp = floor;
      let cur = floor;
      let presses = 0;
      for (; presses < 80; presses++) {
        await app.cmd(ControlCommand.TestRunCommand, [up]);
        await sleep(80);
        const next = (await readState(app)).lineSpeed;
        if (next > cur) {
          cur = next;
          continue;
        }
        await app.cmd(ControlCommand.TestRunCommand, [up]);
        await sleep(200);
        const again = (await readState(app)).lineSpeed;
        if (again > cur) {
          cur = again;
          continue;
        }
        break; // two consecutive no-increase reads -> at the ceiling
      }
      if (presses >= 80 || cur <= fromUp) {
        fail(`leg h: speed-up never reached the ceiling (${fromUp} -> ${cur}, presses=${presses})`);
        throw new Error("reverse probe: " + failures.join(" | "));
      }
      // the press loops take seconds — re-verify the mid-document forward state before the
      // rate1 window (the line may have crossed a boundary and jumped)
      if (!(await waitMid(30000))) {
        fail("leg h: no running-forward mid-document state before the rate1 window within 30s");
        throw new Error("reverse probe: " + failures.join(" | "));
      }
      const c1 = await readState(app);
      await sleep(800);
      const c2 = await readState(app);
      const rate1 = c2.lineY - c1.lineY;
      if (rate0 <= 0 || rate1 <= rate0 * 1.15) {
        fail(`leg h: speed-up did not accelerate the line (rate0=${rate0}px rate1=${rate1}px over equal windows)`);
      } else {
        pass(
          "h",
          `speed path intact: rate ${rate0} -> ${rate1} px/s over equal windows (lineSpeed ${fromFloor} -> floor ${floor} -> ceiling ${cur}, ${floorPresses}+${presses} down/up presses)`,
        );
      }
    }

    await app.cmd(ControlCommand.TestAutorollerState, [2]); // stop
    if (failures.length > 0) {
      throw new Error("reverse probe: " + failures.join(" | "));
    }
    console.log("[reverse] ALL LEGS PASS (c/d/e/trim/f/g/h)");
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}