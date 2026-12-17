// The reading-mode semantics: the BUTTON starts/stops the CURRENT mode; only the
// right-click menu switches the mode.
//
// Regression guard (2026-07): the click was wired to the mode switcher, so in the
// Auto-scroll mode it FLIPPED to the Autoroller instead of starting the Auto-scroll
// (the Auto-scroll could not be started at all) and the second click in the Autoroller
// mode flipped back to the Auto-scroll instead of stopping the Autoroller. The popup's
// check mark then followed the wrong mode. The mode and the running state are two
// separate things - this probe pins that split.
//
// 2026-12-16 SPLIT (test-only, gate cap): §§4-§10 (the slow pixel/mid-doc/resize
// legs) moved to ad-hoc-autoscroll-mode-semantics-geometry.ts — the single file ran
// 6m44s standalone vs the verify-batch 300s/test cap (scripts/verify-batch.ts:496,
// AGENTS §6c). This file keeps §§1-3 + §§11-§12. EVERY assert verbatim; section
// numbers unchanged (cross-refs to §10/§12 point at the geometry file's sections).
import { readFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp } from "./harness/app.ts";
import { expectEventually } from "./harness/expect.ts";
import { ROOT, cmdId, runStandalone, tmpPath } from "./util.ts";
import { CANVAS_CLASS, FRAME_CLASS } from "./win-automation.ts";
import {
  captureWindowToPng,
  enumChildWindows,
  enumWindows,
  getClassName,
  getWindowText,
  postMessage,
} from "./winapi.ts";
import { join } from "node:path";

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

type St = {
  mode: number;
  active: number;
  label: string;
  vpDy: number;
  posY: number;
  lineY: number;
  cycleCount: number;
  contTop: number;
  contBottom: number;
  curPage: number;
  partsPageNos: number[];
};

// find the canvas child window (SUMATRA_PDF_CANVAS) under the frame (precedent: ad-hoc-autoroller.ts)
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

// --- minimal PNG decoder (8-bit RGB/RGBA, zlib IDAT) for the pixel checks (precedent: ad-hoc-autoroller.ts) ---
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

function assert(cond: boolean, msg: string): void {
  if (!cond) {
    throw new Error(`ASSERT: ${msg}`);
  }
}

async function readState(client: { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> }): Promise<St> {
  const res = (await client.cmd(ControlCommand.TestAutorollerState, [])) as unknown[];
  const nParts = Math.min(Number(res[31] ?? 0), 6);
  const partsPageNos: number[] = [];
  for (let i = 0; i < nParts; i++) partsPageNos.push(Number(res[32 + i * 9]));
  return {
    mode: Number(res[1]),
    active: Number(res[2]),
    lineY: Number(res[3]),
    cycleCount: Number(res[5]),
    posY: Number(res[7]),
    vpDy: Number(res[8]),
    contTop: Number(res[9]),
    contBottom: Number(res[10]),
    curPage: Number(res[29] ?? -1),
    partsPageNos,
    label: String(res[27] ?? "").trim(),
  };
}

// §11's log-delta reader (was defined inside testit next to §7; §7 moved to the
// geometry probe — the helper travels with its only remaining user, §11).
const readLogText = (p: string): string => {
  try {
    return readFileSync(p, "utf8");
  } catch {
    return "";
  }
};

export async function testit(): Promise<void> {
  // a real document: the Auto-scroll refuses to start without one.
  // Fixture: pre-existing tracked 8-page grid (clean at G0); provenance/regeneration (NOT run casually):
  // bun tests/gen-autoroller-grid.ts --pages 8
  const pdf = join(ROOT, "tests", "autoroller-grid-8p.pdf");
  const app = await launchApp({ args: [pdf], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]);
    await sleep(600);
    // Force fit-width continuous (precedent: ad-hoc-autoroller.ts) so page 1 top is not at document end.
    await app.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
    await sleep(700);
    const client = app as unknown as { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
    const toggle = cmdId("CmdAutoScrollToggle");
    const click = async (): Promise<St> => {
      await client.cmd(ControlCommand.TestRunCommand, [toggle]);
      await sleep(400);
      return readState(client);
    };

    // --- 1. the Auto-scroll mode: the click starts/stops the AUTO-SCROLL ---
    let st = await readState(client);
    assert(st.mode === 0, `the initial mode must be the Auto-scroll, got mode=${st.mode}`);
    assert(st.active === 0, `nothing must run initially, got active=${st.active}`);
    assert(st.vpDy > 100, `document must be loaded (viewport height implausible), got vpDy=${st.vpDy}`);

    st = await click();
    assert(st.active === 1, `the click must START the Auto-scroll, got active=${st.active}`);
    assert(st.mode === 0, `the click must NOT switch the mode, got mode=${st.mode}`);
    assert(st.label.toLowerCase().includes("autoscroll"), `the label must stay "Autoscroll", got "${st.label}"`);

    st = await click();
    assert(st.active === 0, `the second click must STOP the Auto-scroll, got active=${st.active}`);
    assert(st.mode === 0, `the mode must still be the Auto-scroll, got mode=${st.mode}`);

    // --- 2. the Autoroller mode: the click starts/stops the AUTOROLLER IN PLACE ---
    // the test hook enters the Autoroller mode and starts it (action 1 = the hook start;
    // the MENU no longer starts anything - it only switches the mode, see section 3)
    await client.cmd(ControlCommand.TestAutorollerState, [1]);
    await sleep(400);
    st = await readState(client);
    assert(st.mode === 1, `the mode must be the Autoroller, got mode=${st.mode}`);
    assert(st.active === 1, `the Autoroller must be running, got active=${st.active}`);
    assert(st.label.toLowerCase().includes("autoroller"), `the label must be "Autoroller", got "${st.label}"`);

    st = await click();
    assert(st.active === 0, `the click must STOP the Autoroller, got active=${st.active}`);
    assert(st.mode === 1, `the click must NOT switch the mode to the Auto-scroll, got mode=${st.mode}`);
    assert(
      st.label.toLowerCase().includes("autoroller"),
      `the label must stay "Autoroller" after stopping, got "${st.label}"`,
    );

    st = await click();
    assert(st.active === 1, `the click must START the Autoroller again, got active=${st.active}`);
    assert(st.mode === 1, `the mode must still be the Autoroller, got mode=${st.mode}`);

    // --- 3. the popup switches the mode ONLY (never starts the reading) ---
    // the test hook's action 3 = switch back to the Auto-scroll mode (the menu path):
    // stop any running reading + switch mode + label; the user then clicks to start
    await client.cmd(ControlCommand.TestAutorollerState, [3]);
    await sleep(400);
    st = await readState(client);
    assert(st.mode === 0, `the mode switch must land on the Auto-scroll, got mode=${st.mode}`);
    assert(st.active === 0, `the menu pick must NOT start the Auto-scroll, got active=${st.active}`);
    assert(st.label.toLowerCase().includes("autoscroll"), `the label must follow the mode, got "${st.label}"`);

    // the click now STARTS the Auto-scroll (the pick only switched the mode)
    st = await click();
    assert(st.active === 1, `the click must START the Auto-scroll, got active=${st.active}`);
    assert(st.mode === 0, `the click must NOT switch the mode, got mode=${st.mode}`);

    // the second click STOPS it again (click = start/stop the CURRENT mode in place)
    st = await click();
    assert(st.active === 0, `the second click must STOP the Auto-scroll, got active=${st.active}`);
    assert(st.mode === 0, `the mode must still be the Auto-scroll, got mode=${st.mode}`);

    // §§4-§10 moved to ad-hoc-autoscroll-mode-semantics-geometry.ts (split for the
    // verify-batch 300s/test cap). Close the fixture app HERE — the original closed
    // it mid-§4 (before §11/§12 ran) — so §12's canvas lookup stays unambiguous;
    // the close in the finally below is idempotent (harness/app.ts).
    await app.close(); // idempotent (harness/app.ts)

    // --- 11. item 1: REVERSE CYCLE — wheel-up at the line's TOP reverts the last cycle advance ---
    // Fail-before: old code clamps y<0 -> 0 at lineY==0 (silent no-op) — no revert log,
    // cycleCount/posY never go back, the scrub loop never catches a bottom jump. Pass-after:
    // wheel-up (CmdScrollUp) while lineY==0 && cycleCount>0 moves the reading position back
    // one viewport (MoveDocBy(0,-vpDy)), cycleCount--, lineY jumps to the BOTTOM (vp.dy).
    // Leg B pins the document-top guard: fresh start (cycleCount==0, view at the top) ->
    // wheel-up is a no-op (no revert attempted). WM_TIMER only fires on an idle message
    // queue, so the state read right after the reverting command catches the post-revert
    // state; the "[autoroller] revert" log line is the deterministic evidence (the
    // subject-exercised proof pattern of §9).
    {
      const app11 = await launchApp({ args: [pdf], isolate: true });
      try {
        await app11.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        await app11.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
        await sleep(700);
        const client11 = app11 as unknown as { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
        const logBase11 = readLogText(app11.logPath);
        await client11.cmd(ControlCommand.TestAutorollerState, [1]);
        await sleep(400);
        const st0 = await readState(client11);
        assert(
          st0.mode === 1 && st0.active === 1,
          `§11: autoroller must run, got mode=${st0.mode} active=${st0.active}`,
        );
        assert(st0.cycleCount === 0, `§11: a fresh start must reset cycleCount, got ${st0.cycleCount}`);
        assert(st0.vpDy > 100, `§11: document must be loaded (viewport height implausible), got vpDy=${st0.vpDy}`);
        // leg B: document top, cycleCount==0 — wheel-up must NOT revert (the guard pins the no-op)
        const scrollUp11 = cmdId("CmdScrollUp");
        await client11.cmd(ControlCommand.TestRunCommand, [scrollUp11]);
        await sleep(150);
        await client11.cmd(ControlCommand.TestRunCommand, [scrollUp11]);
        await sleep(150);
        const stB = await readState(client11);
        assert(
          stB.cycleCount === 0,
          `§11 top-guard: wheel-up at cycleCount==0 must not create cycle state, got ${stB.cycleCount}`,
        );
        assert(
          stB.posY === st0.posY,
          `§11 top-guard: wheel-up must not move the view at cycleCount==0 (${st0.posY} -> ${stB.posY})`,
        );
        const logMid11 = readLogText(app11.logPath);
        const logDeltaMid11 = logMid11.startsWith(logBase11) ? logMid11.slice(logBase11.length) : logMid11;
        assert(!logDeltaMid11.includes("[autoroller] revert"), "§11 top-guard: revert ran with cycleCount==0 (guard broken)");
        // leg A: let the FIRST natural cycle happen (posY advances one viewport), then scrub
        // up until the revert fires. Each CmdScrollUp lowers the line 48px (ticks add a few),
        // so the line stays near 0 until a revert jumps it to the BOTTOM — that jump is the
        // detection; a natural cycle in between would RAISE cycleCount and is excluded.
        // Speed up to the CEILING (replaces the fixed x2, precedent §10/§12): press
        // CmdAutoScrollSpeedUp until the hook's lineSpeed STOPS increasing (the product's
        // kMaxSpeedMultiplier = 0.4f ceiling) — the default speed is too slow for a test cycle.
        // The ceiling assert proves the speed-control subject (a fresh app starts at default).
        {
          const up11 = cmdId("CmdAutoScrollSpeedUp");
          const rd11 = async (): Promise<number> =>
            Number((await client11.cmd(ControlCommand.TestAutorollerState, []))[4] ?? 0);
          const from = await rd11();
          let cur = from;
          let presses = 0;
          for (; presses < 80; presses++) {
            await client11.cmd(ControlCommand.TestRunCommand, [up11]);
            await sleep(80); // let the hook publish the new speed before the next read
            const next = await rd11();
            if (next > cur) {
              cur = next;
              continue;
            }
            await client11.cmd(ControlCommand.TestRunCommand, [up11]); // confirm: the hook may publish a tick late
            await sleep(200);
            const again = await rd11();
            if (again > cur) {
              cur = again;
              continue;
            }
            break; // two consecutive no-increase reads -> at the ceiling
          }
          assert(
            presses < 80 && cur > from,
            `§11: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`,
          );
          console.log(`§11: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
        }
        const cyc = await expectEventually(
          async () => {
            const s = await readState(client11);
            if (s.active === 0) {
              await client11.cmd(ControlCommand.TestAutorollerState, [1]); // end-of-doc/focus-flake self-heal
              return null;
            }
            return s.cycleCount >= 1 && s.posY > 0 ? s : null;
          },
          { timeoutMs: 90000, intervalMs: 150, label: "§11 first cycle" },
        );
        let reverted: St | null = null;
        let pre = cyc;
        for (let i = 0; i < 80 && reverted === null; i++) {
          await client11.cmd(ControlCommand.TestRunCommand, [scrollUp11]);
          const s = await readState(client11);
          if (s.lineY > s.vpDy * 0.5 && s.cycleCount <= pre.cycleCount) {
            reverted = s;
            assert(
              s.cycleCount === pre.cycleCount - 1,
              `§11: revert must decrement cycleCount (${pre.cycleCount} -> ${s.cycleCount})`,
            );
            assert(
              Math.abs(s.posY - (pre.posY - s.vpDy)) <= 4,
              `§11: revert must move the view back one viewport (${pre.posY} -> ${s.posY}, expected ~${pre.posY - s.vpDy})`,
            );
          }
          pre = s;
        }
        assert(reverted !== null, "§11: wheel-up at lineY==0 never reverted (no bottom jump caught in 80 attempts)");
        const logNew11 = readLogText(app11.logPath);
        const logDelta11 = logNew11.startsWith(logBase11) ? logNew11.slice(logBase11.length) : logNew11;
        const mRev = logDelta11.match(/\[autoroller\] revert cycle=(\d+) posY=(-?\d+) lineY=(\d+)/);
        assert(mRev !== null, "§11: no '[autoroller] revert' log — the revert branch never ran (subject not exercised)");
        assert(
          Number(mRev[3]) === reverted.vpDy,
          `§11: revert lineY=${mRev[3]} must equal vpDy=${reverted.vpDy}`,
        );
        console.log(
          `§11 PASS: top-guard no-op pinned; revert caught: cycle=${reverted.cycleCount} posY=${reverted.posY} lineY=${reverted.lineY}/${reverted.vpDy}`,
        );
      } finally {
        await app11.close();
      }
    }

    // --- 12. item 3 G2: the trim-config pause keeps the peru line + band visible; resume preserves lineY ---
    // Fail-before: the paint gates require `active` -> while the dialog is open (paused) the
    // peru line is NOT drawn (the autoroller "vanishes"). Pass-after: the gates allow
    // autorollerMode && (active || autoPausedByTrimConfig) -> the line stays visible IN PLACE,
    // frozen, and save/cancel resume keeps lineY exactly (AutoScrollResumeFromTrimConfig never
    // touches lineY — pinned here). G1 (create-failure resume) is code-proven, not automatable.
    {
      const app12 = await launchApp({ args: [pdf], isolate: true });
      try {
        await app12.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        await app12.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
        await sleep(700);
        const client12 = app12 as unknown as { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
        // pre-scroll into the document (precedent §10): the band window then opens WITHOUT
        // waiting for a full natural cycle first (the slow default x2 speed would eat the budget)
        let stPre12 = await readState(client12);
        for (let i = 0; i < 6 && stPre12.posY <= stPre12.vpDy; i++) {
          await client12.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollDownPage")]);
          await sleep(300);
          stPre12 = await readState(client12);
        }
        assert(stPre12.posY > 0, `§12 precondition unreachable: posY=${stPre12.posY} vpDy=${stPre12.vpDy}`);
        await client12.cmd(ControlCommand.TestAutorollerState, [1]);
        // Speed x2 (NOT the ceiling): the resume-preservation assert below tolerates ±80px of
        // lineY drift between the frozen and resumed reads — that budget is tuned to the tick
        // motion at x2. At the 80 px/s ceiling the legitimate drift during the 500ms resume
        // settle reached 120px under gate load (observed 2026-12-16: 203 -> 323) -> flaky
        // failure. Kept at the original x2 to preserve the assert's semantics; the §11 leg
        // above still proves the speed-up ceiling path in this file.
        for (let i = 0; i < 2; i++) await client12.cmd(ControlCommand.TestRunCommand, [cmdId("CmdAutoScrollSpeedUp")]);
        // mid-band with posY>0 (precedent §10)
        const band = await expectEventually(
          async () => {
            const s = await readState(client12);
            if (s.active === 0) {
              await client12.cmd(ControlCommand.TestAutorollerState, [1]); // headless focus-flake self-heal
              return null;
            }
            return s.posY > 0 && s.lineY > s.vpDy * 0.25 && s.lineY < s.vpDy * 0.55 ? s : null;
          },
          { timeoutMs: 90000, intervalMs: 100, label: "§12 band" },
        );
        // open the trim config dialog: pauses the autoroller with the line in place
        await client12.cmd(ControlCommand.TestRunCommand, [cmdId("CmdTrimConfig")]);
        await sleep(500);
        const sPaused = await readState(client12);
        assert(sPaused.active === 0, `§12: the open dialog must pause the autoroller, got active=${sPaused.active}`);
        assert(sPaused.mode === 1, `§12: the pause must keep the Autoroller mode, got mode=${sPaused.mode}`);
        assert(
          Math.abs(sPaused.lineY - band.lineY) <= 80,
          `§12: the pause must preserve lineY (${band.lineY} -> ${sPaused.lineY})`,
        );
        // frozen: two reads spaced -> identical (the timer is killed while paused)
        await sleep(400);
        const sFrozen = await readState(client12);
        assert(
          sFrozen.lineY === sPaused.lineY,
          `§12: the paused line must be frozen (${sPaused.lineY} -> ${sFrozen.lineY})`,
        );
        // G2 visual: the peru line must be VISIBLE while paused (fail-before: gate requires active)
        const hwnd12 = findCanvasHwnd("autoroller-grid-8p.pdf");
        assert(hwnd12 !== 0, "§12: canvas not found");
        const shot12 = tmpPath("autoroller-trim-pause-12.png");
        captureWindowToPng(hwnd12, shot12);
        const img12 = decodePng(readFileSync(shot12));
        let peru12 = -1;
        let best12 = 0;
        for (let y = 0; y < img12.h; y++) {
          let n = 0;
          for (let x = 0; x < img12.w; x++) {
            const i = (y * img12.w + x) * img12.bpp;
            if (
              Math.abs(img12.data[i] - 205) <= 8 &&
              Math.abs(img12.data[i + 1] - 133) <= 8 &&
              Math.abs(img12.data[i + 2] - 63) <= 8
            ) {
              n++;
            }
          }
          if (n > best12) {
            best12 = n;
            peru12 = y;
          }
        }
        assert(
          best12 > img12.w / 2,
          `§12: no full-width peru row while paused (best=${best12}/${img12.w}) — the line vanished (G2)`,
        );
        assert(Math.abs(peru12 - sFrozen.lineY) <= 6, `§12: peru row ${peru12} != lineY ${sFrozen.lineY}`);
        // close the dialog (WM_CLOSE -> OnClose -> OnCancel -> AutoScrollResumeFromTrimConfig)
        let dlg = 0;
        enumWindows((h) => {
          const t = getWindowText(h);
          if (t && t.includes("Trim Config")) {
            dlg = h;
            return false;
          }
          return true;
        });
        assert(dlg !== 0, "§12: Trim Config dialog window not found");
        postMessage(dlg, 0x0010 /* WM_CLOSE */, 0, 0);
        await sleep(500);
        const sResumed = await readState(client12);
        assert(sResumed.active === 1, `§12: closing the dialog must resume, got active=${sResumed.active}`);
        assert(
          Math.abs(sResumed.lineY - sFrozen.lineY) <= 80,
          `§12: the resume must preserve lineY (${sFrozen.lineY} -> ${sResumed.lineY})`,
        );
        // the line advances again (two spaced reads; a cycle in between shows as a posY change)
        await sleep(600);
        const sAdv = await readState(client12);
        assert(
          sAdv.lineY > sResumed.lineY || sAdv.posY !== sResumed.posY,
          `§12: the line must advance again after resume (${sResumed.lineY} -> ${sAdv.lineY}, posY ${sResumed.posY} -> ${sAdv.posY})`,
        );
        console.log(
          `§12 PASS: pause froze the line at ${sFrozen.lineY} (peru=${peru12} visible), resume kept it (${sResumed.lineY}), then advanced (${sAdv.lineY})`,
        );
      } finally {
        await app12.close();
      }
    }

    console.log("PASS: the click starts/stops the current mode; only the popup switches it");
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}