// Geometry legs of the reading-mode semantics probe — the SLOW pixel/mid-doc/resize
// sections, split out of ad-hoc-autoscroll-mode-semantics.ts on 2026-12-16 so each
// file stays under the verify-batch 300s/test cap (scripts/verify-batch.ts:496;
// AGENTS §6c). The pre-split file ran 6m44s standalone (LOG s101: §§1-10 = 4m9s,
// §11+§12 ≈ 155s).
//
// This file holds §§4-§10: mid-document start (M1/M2 pixel), line/cut alignment,
// resize, hold refusal (F3), speculative prewarm (F2), end-stop restore (A5/A7),
// seam overlap (A2). §§1-3 + §§11-§12 (the fast legs) stayed in the original file.
//
// EVERY assert is VERBATIM from the pre-split probe — no weakening, no skips.
// Section comments travel with their legs; section numbers are unchanged so the
// cross-references (§10/§12 precedent etc.) stay valid. The helper block (sleep /
// St / findCanvasHwnd / decodePng / assert / readState) is DUPLICATED from the
// original file — both probes stay self-contained (ad-hoc test precedent).
//
// The reading-mode semantics: the BUTTON starts/stops the CURRENT mode; only the
// right-click menu switches the mode. (Regression guard 2026-07 — full context in
// the original file's header.)
import { readFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp } from "./harness/app.ts";
import { expectEventually } from "./harness/expect.ts";
import { ROOT, cmdId, runStandalone, tmpPath } from "./util.ts";
import { CANVAS_CLASS, FRAME_CLASS } from "./win-automation.ts";
import { cellFromColor } from "./gen-autoroller-grid.ts";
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

    // --- 4. mid-document start: the line must be VISIBLE at posY > 0 (fail-before probe) ---
    // Root cause (research.md B): line + tick invalidate used canvas-scroll row (posY + lineY)
    // in screen-client space; coincidentally correct at posY=0, off-client mid-document.
    // Geometry (posY canvas, cont client post-fix); the peru-pixel assert is the
    // discriminator for line visibility (fails pre-fix at posY > vpDy).
    {
      const downPage = cmdId("CmdScrollDownPage");
      const speedUp = cmdId("CmdAutoScrollSpeedUp");
      type Client = { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
      const checkMidDocPaint = async (tag: string, c: Client, expectedPosY: number | null): Promise<St> => {
        await c.cmd(ControlCommand.TestAutorollerState, [1]);
        {
          // press to the CEILING (replaces the fixed x3): press CmdAutoScrollSpeedUp until the
          // hook's lineSpeed STOPS increasing (the product's kMaxSpeedMultiplier = 0.4f ceiling).
          // The ceiling assert proves the speed-control subject (each app here is fresh). Max
          // speed is what the tolerances below already assume (contBottom/lineY sampled a tick
          // apart); the 100ms poll still catches the [0.4,0.9] band window many times over.
          const rd4 = async (): Promise<number> =>
            Number((await c.cmd(ControlCommand.TestAutorollerState, []))[4] ?? 0);
          const from = await rd4();
          let cur = from;
          let presses = 0;
          for (; presses < 80; presses++) {
            await c.cmd(ControlCommand.TestRunCommand, [speedUp]);
            await sleep(80); // let the hook publish the new speed before the next read
            const next = await rd4();
            if (next > cur) {
              cur = next;
              continue;
            }
            await c.cmd(ControlCommand.TestRunCommand, [speedUp]); // confirm: the hook may publish a tick late
            await sleep(200);
            const again = await rd4();
            if (again > cur) {
              cur = again;
              continue;
            }
            break; // two consecutive no-increase reads -> at the ceiling
          }
          assert(
            presses < 80 && cur > from,
            `§4 ${tag}: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`,
          );
          console.log(`§4 ${tag}: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
        }
        const band = await expectEventually(
          async () => {
            const s = await readState(c);
            if (s.active === 0) {
              await c.cmd(ControlCommand.TestAutorollerState, [1]); // end-of-doc stop at max speed: restart to catch the band
            }
            return s.active === 1 && s.lineY > s.vpDy * 0.4 && s.lineY < s.vpDy * 0.9 ? s : null;
          },
          { timeoutMs: 60000, intervalMs: 100, label: "mid-doc line band " + tag },
        );
        // geometry surface (client-space: contBottom == lineY is the cut edge). Tolerance 40px:
        // lineY and the clip are sampled in two reads a tick apart at max speed.
        assert(
          band.contTop >= 0 && band.contBottom >= 0,
          `${tag}: empty continuation at band (contTop=${band.contTop} contBottom=${band.contBottom})`,
        );
        assert(
          Math.abs(band.contBottom - band.lineY) <= 40,
          `${tag}: contBottom != lineY (contBottom=${band.contBottom} posY=${band.posY} lineY=${band.lineY})`,
        );
        assert(
          band.contTop >= 0 && band.contTop < band.lineY,
          `${tag}: contTop out of band (contTop=${band.contTop} lineY=${band.lineY})`,
        );
        assert(
          band.partsPageNos.every((p) => p >= band.curPage),
          `${tag}: part page before current page (curPage=${band.curPage} parts=${band.partsPageNos.join(",")})`,
        );
        if (expectedPosY !== null) {
          assert(
            Math.abs(band.posY - expectedPosY) <= 2,
            `${tag}: posY moved on start (before=${expectedPosY} after=${band.posY})`,
          );
        }
        const hwnd = findCanvasHwnd("autoroller-grid-8p.pdf");
        assert(hwnd !== 0, `canvas not found on ${tag}`);
        const shot = tmpPath(`autoroller-middoc-${tag}.png`);
        captureWindowToPng(hwnd, shot);
        const img = decodePng(readFileSync(shot));
        const after = await readState(c);
        // The 2px line spans the full viewport width: require a row that is >50% peru.
        // (Any-pixel matching false-positives on grid cell bands: diag showed max 186/958 px
        // per row pre-fix from cell colors, vs ~958 for a real full-width line.)
        let maxPeruPerRow = 0;
        for (let y = 0; y < img.h; y++) {
          let n = 0;
          for (let x = 0; x < img.w; x++) {
            const i = y * img.w * img.bpp + x * img.bpp;
            if (
              Math.abs(img.data[i] - 205) <= 8 &&
              Math.abs(img.data[i + 1] - 133) <= 8 &&
              Math.abs(img.data[i + 2] - 63) <= 8
            ) {
              n++;
            }
          }
          if (n > maxPeruPerRow) maxPeruPerRow = n;
        }
        assert(
          maxPeruPerRow > img.w / 2,
          `mid-doc ${tag}: no full-width peru line row in canvas capture (maxPeruPerRow=${maxPeruPerRow} imgW=${img.w} posY=${after.posY} lineY=${after.lineY} vpDy=${after.vpDy} imgH=${img.h}) - line drawn off-client`,
        );
        return band;
      };

      // M1: already continuous; scroll mid-document (posY > vpDy), then start.
      let pre = await readState(client);
      for (let i = 0; i < 6 && pre.posY <= pre.vpDy; i++) {
        await client.cmd(ControlCommand.TestRunCommand, [downPage]);
        await sleep(300);
        pre = await readState(client);
      }
      assert(pre.posY > pre.vpDy, `M1 precondition unreachable: posY=${pre.posY} vpDy=${pre.vpDy}`);
      const m1Band = await checkMidDocPaint("m1", client, pre.posY);
      // cycle: reading position advances by exactly one viewport height, line restarts at top
      const posBeforeCycle = m1Band.posY;
      for (let i = 0; i < 8; i++) await client.cmd(ControlCommand.TestRunCommand, [speedUp]);
      const cyc = await expectEventually(
        async () => {
          const s = await readState(client);
          if (s.active === 0) {
            await client.cmd(ControlCommand.TestAutorollerState, [1]); // end-of-document stop: restart to observe advance
          }
          return s.cycleCount >= 1 ? s : null;
        },
        { timeoutMs: 150000, intervalMs: 100, label: "mid-doc cycle m1" },
      );
      assert(
        Math.abs(cyc.posY - posBeforeCycle - cyc.vpDy) <= 10,
        `m1 cycle advance != one viewport height: posY ${posBeforeCycle} -> ${cyc.posY} (vpDy=${cyc.vpDy})`,
      );
      assert(
        cyc.lineY < cyc.vpDy * 0.25,
        `m1 line did not restart at top after cycle: lineY=${cyc.lineY} vpDy=${cyc.vpDy}`,
      );
      await client.cmd(ControlCommand.TestAutorollerState, [2]);
      await sleep(300);
      await app.close(); // idempotent (harness/app.ts); closes app1 so M2's canvas lookup is unambiguous

      // M2: fresh app WITHOUT force-continuous; scroll to page >= 2, then start (Toggle switches
      // to continuous). Page must be preserved across the switch (research A2: DisplayModel.cpp:2252
      // snaps to current page top; single-mode posY is not comparable, so no posY-equality assert here).
      const app2 = await launchApp({ args: [pdf], isolate: true });
      try {
        await app2.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        const client2 = app2 as unknown as Client;
        let pre2 = await readState(client2);
        for (let i = 0; i < 6 && pre2.curPage < 2; i++) {
          await client2.cmd(ControlCommand.TestRunCommand, [downPage]);
          await sleep(300);
          pre2 = await readState(client2);
        }
        assert(pre2.curPage >= 2, `M2 precondition unreachable: curPage=${pre2.curPage}`);
        const m2Band = await checkMidDocPaint("m2", client2, null);
        assert(
          m2Band.curPage === pre2.curPage,
          `m2 page not preserved across start: ${pre2.curPage} -> ${m2Band.curPage}`,
        );
        assert(m2Band.posY > 0, `m2 posY not > 0 after start: posY=${m2Band.posY}`);
        await client2.cmd(ControlCommand.TestAutorollerState, [2]);
        console.log(
          `PASS: mid-document autoroller start visible at posY>0 (m1 posY=${pre.posY}, m2 page=${m2Band.curPage} posY=${m2Band.posY})`,
        );
      } finally {
        await app2.close();
      }
    }

    // --- 5. line/cut alignment: peru row == band bottom (client) at any posY ---
    // Fail-before (autoroller-line-align): the band clip was canvas-space
    // (Canvas.cpp:5086, AutoScroll.cpp:1060) so the cut sat at posY+lineY while the
    // line sat at lineY. The geometry identity contBottom==lineY is the exact
    // discriminator (pre-fix displacement == posY); the pixel detector (peru row vs
    // preview->real cell-row jump down a column, median over columns) proves the
    // user-visible cut. Manual scroll while ON preserves lineY (architect decision).
    {
      type Client5 = { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
      const findPeruRow = (img: PngImg): number => {
        let bestRow = -1;
        let bestN = 0;
        for (let y = 0; y < img.h; y++) {
          let n = 0;
          for (let x = 0; x < img.w; x++) {
            const i = (y * img.w + x) * img.bpp;
            if (
              Math.abs(img.data[i] - 205) <= 8 &&
              Math.abs(img.data[i + 1] - 133) <= 8 &&
              Math.abs(img.data[i + 2] - 63) <= 8
            )
              n++;
          }
          if (n > bestN) {
            bestN = n;
            bestRow = y;
          }
        }
        return bestN > img.w / 2 ? bestRow : -1;
      };
      const findCutRow = (img: PngImg): number => {
        // Two-regime detector: at the cut the decoded cell row jumps by +Δ (preview
        // shows content one viewport lower = smaller rows). Coarse: maximize the
        // median-row difference between ±(6..70)px windows. Refine: midpoint between
        // the last before-regime sample and the first after-regime sample. Median
        // windows make label glyphs (null samples) harmless at any zoom.
        const medOf = (a: number[]): number => {
          const s = [...a].sort((p, q) => p - q);
          return s[Math.floor(s.length / 2)];
        };
        const cuts: number[] = [];
        for (const frac of [0.3, 0.5, 0.7]) {
          const x = Math.round(img.w * frac);
          const rowAt: number[] = [];
          for (let y = 0; y < img.h; y++) {
            const i = (y * img.w + x) * img.bpp;
            const c = cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2]);
            rowAt.push(c ? c.row : -1);
          }
          const winMed = (from: number, to: number): number => {
            const vals: number[] = [];
            for (let y = Math.max(0, from); y <= Math.min(img.h - 1, to); y++) if (rowAt[y] >= 0) vals.push(rowAt[y]);
            return vals.length >= 20 ? medOf(vals) : -1;
          };
          let bestDiff = 1;
          let bestY = -1;
          let beforeMed = -1;
          let afterMed = -1;
          for (let y = 80; y < img.h - 80; y += 2) {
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
          for (let y = Math.max(0, bestY - 70); y <= Math.min(img.h - 1, bestY + 70); y++) {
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
        if (cuts.length < 2) return -1;
        cuts.sort((a, b) => a - b);
        return cuts[Math.floor(cuts.length / 2)];
      };
      const assertAligned = async (tag: string, c: Client5): Promise<St> => {
        const hwnd = findCanvasHwnd("autoroller-grid-8p.pdf");
        assert(hwnd !== 0, `§5 ${tag}: canvas not found`);
        const shot = tmpPath(`autoroller-align-${tag}.png`);
        // Bounded recapture: a single PrintWindow shot can race a repaint under load
        // (peru row missing despite lineY in band) — retry a few captures, judging
        // peru/cut from the same (latest) capture.
        let peruRow = -1;
        let cutRowEarly = -1;
        let after: St | null = null;
        for (let attempt = 0; attempt < 8; attempt++) {
          captureWindowToPng(hwnd, shot);
          const img = decodePng(readFileSync(shot));
          peruRow = findPeruRow(img);
          cutRowEarly = peruRow >= 0 ? findCutRow(img) : -1;
          after = await readState(c);
          if (peruRow >= 0 && cutRowEarly >= 0 && Math.abs(cutRowEarly - peruRow) <= 6) break;
          await sleep(400);
        }
        assert(after !== null, `§5 ${tag}: no state read`);
        const img = decodePng(readFileSync(shot));
        assert(
          peruRow >= 0,
          `§5 ${tag}: no full-width peru row (posY=${after.posY} lineY=${after.lineY} vpDy=${after.vpDy})`,
        );
        assert(
          Math.abs(after.contBottom - after.lineY) <= 40,
          `§5 ${tag}: contBottom != lineY (contBottom=${after.contBottom} lineY=${after.lineY} posY=${after.posY} displacement=${after.contBottom - after.lineY})`,
        );
        const cutRow = findCutRow(img);
        assert(
          cutRow >= 0,
          `§5 ${tag}: no preview cut found in capture (posY=${after.posY} lineY=${after.lineY} vpDy=${after.vpDy} peruRow=${peruRow})`,
        );
        assert(
          Math.abs(cutRow - peruRow) <= 6, // detector quantization: cell-border nulls (~4px) + pen (2px)
          `§5 ${tag}: cut != peru row (cut=${cutRow} peru=${peruRow} displacement=${cutRow - peruRow} posY=${after.posY} lineY=${after.lineY})`,
        );
        console.log(
          `PASS §5 ${tag}: cut=${cutRow} peru=${peruRow} contBottom=${after.contBottom} lineY=${after.lineY} posY=${after.posY} vpDy=${after.vpDy}`,
        );
        return after;
      };
      const waitBand5 = async (tag: string, c: Client5): Promise<St> =>
        expectEventually(
          async () => {
            const s = await readState(c);
            return s.active === 1 && s.lineY > s.vpDy * 0.3 && s.lineY < s.vpDy * 0.65 ? s : null;
          },
          { timeoutMs: 60000, intervalMs: 100, label: "align band " + tag },
        );

      const app3 = await launchApp({ args: [pdf], isolate: true });
      try {
        await app3.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        await app3.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
        await sleep(700);
        const client3 = app3 as unknown as Client5;
        const speedUp5 = cmdId("CmdAutoScrollSpeedUp");
        const downPage5 = cmdId("CmdScrollDownPage");

        // Each case is asserted independently and failures are collected, so a
        // fail-before run reports all three displacements in one pass; any
        // collected failure still fails the test at the end of the block.
        const failures5: string[] = [];
        const runCase5 = async (tag5: string, fn: () => Promise<void>): Promise<void> => {
          try {
            await fn();
          } catch (e) {
            const msg = e instanceof Error ? e.message : String(e);
            failures5.push(`${tag5}: ${msg}`);
            console.log(`FAIL §5 ${tag5}: ${msg}`);
          }
        };

        // (b) page-2 start: posY > 0 from the first tick.
        await runCase5("b-page2", async () => {
          let pre5 = await readState(client3);
          for (let i = 0; i < 16 && pre5.curPage < 2; i++) {
            await client3.cmd(ControlCommand.TestRunCommand, [downPage5]);
            await sleep(300);
            pre5 = await readState(client3);
          }
          assert(
            pre5.curPage >= 2 && pre5.posY > 0,
            `§5b precondition unreachable: curPage=${pre5.curPage} posY=${pre5.posY}`,
          );
          await client3.cmd(ControlCommand.TestAutorollerState, [1]);
          {
            // press to the ceiling (replaces the fixed x8): see the §4 note — fresh app3, so the
            // ceiling assert proves the speed-control subject; cases (a)/(c) inherit or re-press.
            const rd5 = async (): Promise<number> =>
              Number((await client3.cmd(ControlCommand.TestAutorollerState, []))[4] ?? 0);
            const from = await rd5();
            let cur = from;
            let presses = 0;
            for (; presses < 80; presses++) {
              await client3.cmd(ControlCommand.TestRunCommand, [speedUp5]);
              await sleep(80);
              const next = await rd5();
              if (next > cur) {
                cur = next;
                continue;
              }
              await client3.cmd(ControlCommand.TestRunCommand, [speedUp5]); // confirm: the hook may publish a tick late
              await sleep(200);
              const again = await rd5();
              if (again > cur) {
                cur = again;
                continue;
              }
              break;
            }
            assert(
              presses < 80 && cur > from,
              `§5b: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`,
            );
            console.log(`§5b: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
          }
          await waitBand5("b-page2", client3);
          await assertAligned("b-page2", client3);
        });

        // (a) zoom mid-run while ON (posY rescales; lineY has no zoom writer).
        await runCase5("a-zoom", async () => {
          await client3.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoom200")]);
          await sleep(900);
          await waitBand5("a-zoom", client3);
          await assertAligned("a-zoom", client3);
        });

        // (c) manual scroll while ON: WM_VSCROLL SB_LINEDOWN moves the view
        // (Canvas.cpp OnVScroll -> ScrollYTo); lineY must be preserved, not restarted.
        await runCase5("c-manualscroll", async () => {
          await client3.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
          await sleep(700);
          await client3.cmd(ControlCommand.TestAutorollerState, [2]);
          await sleep(300);
          const upPage5 = cmdId("CmdScrollUpPage");
          let top5 = await readState(client3);
          for (let i = 0; i < 8 && top5.posY > top5.vpDy * 0.1; i++) {
            await client3.cmd(ControlCommand.TestRunCommand, [upPage5]);
            await sleep(300);
            top5 = await readState(client3);
          }
          await client3.cmd(ControlCommand.TestAutorollerState, [1]);
          for (let i = 0; i < 4; i++) await client3.cmd(ControlCommand.TestRunCommand, [speedUp5]);
          const preScroll = await waitBand5("c-prescroll", client3);
          const hwndC = findCanvasHwnd("autoroller-grid-8p.pdf");
          assert(hwndC !== 0, "§5c: canvas not found");
          const WM_VSCROLL = 0x0115;
          const SB_LINEDOWN = 1;
          for (let i = 0; i < 12; i++) {
            postMessage(hwndC, WM_VSCROLL, SB_LINEDOWN, 0);
            await sleep(30);
          }
          await sleep(300);
          const postScroll = await readState(client3);
          assert(
            postScroll.posY > preScroll.posY + 50,
            `§5c: manual scroll did not move the view (posY ${preScroll.posY} -> ${postScroll.posY})`,
          );
          assert(postScroll.lineY > 50, `§5c: lineY restarted on manual scroll (lineY=${postScroll.lineY})`);
          await assertAligned("c-manualscroll", client3);
        });
        assert(failures5.length === 0, `§5 alignment failures:\n${failures5.join("\n")}`);
        await client3.cmd(ControlCommand.TestAutorollerState, [2]);
        console.log("PASS §5: line/cut alignment at posY>0 (page2 start, zoom mid-run, manual scroll while ON)");
      } finally {
        await app3.close();
      }
    }

    // --- 6. resize: shrink steps must not masquerade as cycle bottoms (autoroller-resize-stuck F1) ---
    // Fail-before: the tick compared lineY against the CURRENT vpDy with no memory of the
    // previous one (AutoScroll.cpp:961-965), so any shrink step dropping vpDy below lineY
    // fired a spurious cycle (lineY=0, cycleCount++, posY+=vpDy). Post-fix: the tick
    // rescales lineY proportionally when vpDy changes, before the cycle check.
    {
      type Client6 = { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
      const findPeruRow6 = (img: PngImg): number => {
        let bestRow = -1;
        let bestN = 0;
        for (let y = 0; y < img.h; y++) {
          let n = 0;
          for (let x = 0; x < img.w; x++) {
            const i = (y * img.w + x) * img.bpp;
            if (
              Math.abs(img.data[i] - 205) <= 8 &&
              Math.abs(img.data[i + 1] - 133) <= 8 &&
              Math.abs(img.data[i + 2] - 63) <= 8
            )
              n++;
          }
          if (n > bestN) {
            bestN = n;
            bestRow = y;
          }
        }
        return bestN > img.w / 2 ? bestRow : -1;
      };
      const findCutRow6 = (img: PngImg): number => {
        const medOf = (a: number[]): number => {
          const s = [...a].sort((p, q) => p - q);
          return s[Math.floor(s.length / 2)];
        };
        const cuts: number[] = [];
        for (const frac of [0.3, 0.5, 0.7]) {
          const x = Math.round(img.w * frac);
          const rowAt: number[] = [];
          for (let y = 0; y < img.h; y++) {
            const i = (y * img.w + x) * img.bpp;
            const c = cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2]);
            rowAt.push(c ? c.row : -1);
          }
          const winMed = (from: number, to: number): number => {
            const vals: number[] = [];
            for (let y = Math.max(0, from); y <= Math.min(img.h - 1, to); y++) if (rowAt[y] >= 0) vals.push(rowAt[y]);
            return vals.length >= 20 ? medOf(vals) : -1;
          };
          let bestDiff = 1;
          let bestY = -1;
          let beforeMed = -1;
          let afterMed = -1;
          for (let y = 80; y < img.h - 80; y += 2) {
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
          for (let y = Math.max(0, bestY - 70); y <= Math.min(img.h - 1, bestY + 70); y++) {
            if (rowAt[y] === beforeMed) lastBefore = y;
            if (firstAfter < 0 && rowAt[y] === afterMed && lastBefore >= 0) firstAfter = y;
          }
          if (lastBefore >= 0 && firstAfter > lastBefore) {
            const gap = firstAfter - lastBefore;
            cuts.push(gap <= 7 ? Math.round((lastBefore + firstAfter) / 2) : lastBefore + 1);
          }
        }
        if (cuts.length < 2) return -1;
        cuts.sort((a, b) => a - b);
        return cuts[Math.floor(cuts.length / 2)];
      };
      const assertAligned6 = async (tag: string, c: Client6): Promise<St> => {
        const hwnd = findCanvasHwnd("autoroller-grid-8p.pdf");
        assert(hwnd !== 0, `§6 ${tag}: canvas not found`);
        const shot = tmpPath(`autoroller-resize-${tag}.png`);
        // Bounded recapture: preview tiles render async and the cut jump is only
        // ~2 cells at small heights (phase-sensitive) — retry a few captures and
        // judge peru/cut from the SAME (latest) capture.
        let peruRow = -1;
        let cutRow = -1;
        let after: St | null = null;
        for (let attempt = 0; attempt < 8; attempt++) {
          captureWindowToPng(hwnd, shot);
          const img = decodePng(readFileSync(shot));
          peruRow = findPeruRow6(img);
          cutRow = peruRow >= 0 ? findCutRow6(img) : -1;
          after = await readState(c);
          if (peruRow >= 0 && cutRow >= 0 && Math.abs(cutRow - peruRow) <= 6) break;
          await sleep(400);
        }
        assert(after !== null, `§6 ${tag}: no state read`);
        assert(
          peruRow >= 0,
          `§6 ${tag}: no full-width peru row (posY=${after!.posY} lineY=${after!.lineY} vpDy=${after!.vpDy})`,
        );
        assert(
          Math.abs(after!.contBottom - after!.lineY) <= 40,
          `§6 ${tag}: contBottom != lineY (contBottom=${after!.contBottom} lineY=${after!.lineY} posY=${after!.posY})`,
        );
        assert(
          cutRow >= 0,
          `§6 ${tag}: no preview cut found (posY=${after!.posY} lineY=${after!.lineY} peruRow=${peruRow})`,
        );
        assert(
          Math.abs(cutRow - peruRow) <= 6,
          `§6 ${tag}: cut != peru row (cut=${cutRow} peru=${peruRow} posY=${after!.posY} lineY=${after!.lineY})`,
        );
        console.log(
          `PASS §6 ${tag}: cut=${cutRow} peru=${peruRow} contBottom=${after!.contBottom} lineY=${after!.lineY} posY=${after!.posY} vpDy=${after!.vpDy}`,
        );
        return after!;
      };
      const waitBand6 = async (tag: string, c: Client6): Promise<St> =>
        expectEventually(
          async () => {
            const s = await readState(c);
            return s.active === 1 && s.vpDy > 0 && s.lineY > s.vpDy * 0.3 && s.lineY < s.vpDy * 0.65 ? s : null;
          },
          { timeoutMs: 60000, intervalMs: 100, label: "resize band " + tag },
        );

      const failures6: string[] = [];
      const runCase6 = async (tag6: string, fn: () => Promise<void>): Promise<void> => {
        try {
          await fn();
        } catch (e) {
          const msg = e instanceof Error ? e.message : String(e);
          failures6.push(`${tag6}: ${msg}`);
          console.log(`FAIL §6 ${tag6}: ${msg}`);
        }
      };

      const app4 = await launchApp({ args: [pdf], isolate: true });
      try {
        await app4.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        await app4.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
        await sleep(700);
        const client6 = app4 as unknown as Client6;
        const setSize6 = async (w: number, h: number): Promise<St> => {
          await client6.cmd(ControlCommand.SetWindowSize, [w, h]);
          await sleep(300);
          return readState(client6);
        };

        // Stepwise shrink (F1): frame 900 -> 700 -> 500 -> 300 while the line sits at
        // ~0.6 of the viewport. Pre-fix, the step where vpDy drops below lineY fires a
        // spurious cycle (lineY=0, cycleCount++, posY+=vpDy). Post-fix (proportional
        // rescale in the tick): fraction preserved, cycleCount/posY unchanged by shrinks.
        // Speed x2 only: keeps tick advance during settles far below the fraction tolerance.
        await runCase6("i-stepwise-shrink", async () => {
          await client6.cmd(ControlCommand.TestAutorollerState, [1]);
          for (let i = 0; i < 2; i++) await client6.cmd(ControlCommand.TestRunCommand, [cmdId("CmdAutoScrollSpeedUp")]);
          const pre = await waitBand6("i-pre", client6);
          const frac0 = pre.vpDy > 0 ? pre.lineY / pre.vpDy : 0;
          const steps: string[] = [];
          let maxFracDev = 0;
          for (const h of [700, 500, 300]) {
            const s = await setSize6(1200, h);
            const frac = s.vpDy > 0 ? s.lineY / s.vpDy : -1;
            maxFracDev = Math.max(maxFracDev, Math.abs(frac - frac0));
            steps.push(
              `h=${h} vpDy=${s.vpDy} lineY=${s.lineY} frac=${frac.toFixed(3)} cyc=${s.cycleCount} posY=${s.posY}`,
            );
            assert(
              s.cycleCount === pre.cycleCount,
              `§6i: shrink step h=${h} fired a cycle (cycleCount ${pre.cycleCount}->${s.cycleCount} lineY=${s.lineY} vpDy=${s.vpDy} posY ${pre.posY}->${s.posY}; steps: ${steps.join(" | ")})`,
            );
            assert(
              Math.abs(s.posY - pre.posY) <= 2,
              `§6i: posY jumped on shrink h=${h} (${pre.posY}->${s.posY}; steps: ${steps.join(" | ")})`,
            );
          }
          console.log(`§6i shrink steps: ${steps.join(" | ")} (frac0=${frac0.toFixed(3)})`);
          assert(
            maxFracDev <= 0.12,
            `§6i: line fraction not preserved across shrinks (frac0=${frac0.toFixed(3)} maxDev=${maxFracDev.toFixed(3)}; steps: ${steps.join(" | ")})`,
          );
          await setSize6(1200, 900);
          await sleep(400);
          await assertAligned6("i-restored", client6);
          // Natural cycle at stable dy still works: posY advances ~vpDy per cycle. Press to the
          // ceiling first (a cycle-wait leg): the x2 above is tolerance-tuned for the frac asserts
          // (already done here); from now on the wait runs at max speed (§6ii inherits the ceiling).
          {
            const up6 = cmdId("CmdAutoScrollSpeedUp");
            const rd6 = async (): Promise<number> =>
              Number((await client6.cmd(ControlCommand.TestAutorollerState, []))[4] ?? 0);
            const from = await rd6();
            let cur = from;
            let presses = 0;
            for (; presses < 80; presses++) {
              await client6.cmd(ControlCommand.TestRunCommand, [up6]);
              await sleep(80);
              const next = await rd6();
              if (next > cur) {
                cur = next;
                continue;
              }
              await client6.cmd(ControlCommand.TestRunCommand, [up6]); // confirm: the hook may publish a tick late
              await sleep(200);
              const again = await rd6();
              if (again > cur) {
                cur = again;
                continue;
              }
              break;
            }
            assert(
              presses < 80 && cur > from,
              `§6i: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`,
            );
            console.log(`§6i: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
          }
          const cycBase = await readState(client6);
          const cyc = await expectEventually(
            async () => {
              const s = await readState(client6);
              if (s.active === 0) await client6.cmd(ControlCommand.TestAutorollerState, [1]);
              return s.cycleCount > cycBase.cycleCount ? s : null;
            },
            { timeoutMs: 90000, intervalMs: 100, label: "§6i natural cycle" },
          );
          const dcyc = cyc.cycleCount - cycBase.cycleCount;
          assert(
            Math.abs(cyc.posY - cycBase.posY - dcyc * cyc.vpDy) <= 10 * dcyc,
            `§6i: natural cycle advance != vpDy per cycle (posY ${cycBase.posY}->${cyc.posY} cycles=${dcyc} vpDy=${cyc.vpDy})`,
          );
          await client6.cmd(ControlCommand.TestAutorollerState, [2]);
        });

        await runCase6("ii-start-small", async () => {
          await setSize6(1200, 500);
          await client6.cmd(ControlCommand.TestAutorollerState, [1]);
          for (let i = 0; i < 2; i++) await client6.cmd(ControlCommand.TestRunCommand, [cmdId("CmdAutoScrollSpeedUp")]);
          await waitBand6("ii-pre", client6);
          const a1 = await readState(client6);
          await sleep(1000);
          const a2 = await readState(client6);
          assert(
            a2.lineY > a1.lineY || a2.cycleCount > a1.cycleCount || a2.posY > a1.posY,
            `§6ii: line did not advance at small height (a1=${JSON.stringify(a1)} a2=${JSON.stringify(a2)})`,
          );
          await assertAligned6("ii-small", client6);
          await client6.cmd(ControlCommand.TestAutorollerState, [2]);
        });
        assert(failures6.length === 0, `§6 resize failures:\n${failures6.join("\n")}`);
        console.log("PASS §6: shrink steps preserve the line fraction without spurious cycles");
      } finally {
        await app4.close();
      }
    }

    // --- 7. F3 (autoroller-f2f3): a REFUSED start (Page Hold active) must leave NO pre-effects ---
    // Fail-before: AutorollerToggle applied the continuous display-mode switch
    // (AutoScroll.cpp:796) + autorollerPreviewActive=true (:802) BEFORE the Page-Hold refusal
    // (:816-819), which restored neither -> a refused start left the window Continuous
    // (isCont res[28] flips 0->1). Post-fix: the refusal restores the display mode (the
    // saved-mode bookkeeping, the stop path's mechanism :861-867) + clears previewActive.
    // previewActive has NO hook field (SumatraControl.cpp is out of the write set) -> verified
    // by code parity with the stop path; no unprovable assert here.
    // Hold lever: CmdPageHoldToggle (SumatraPDF.cpp:12170 -> AutoScrollSetHoldActive ->
    // autoPausedByHold=true). ControlCommand.TestPageHold is deliberately NOT used: the TS enum
    // (control.ts:73 TestPageHold=74) is OFF BY ONE vs C++ (SumatraControl.cpp:433 TestPageHold=73,
    // TestGetZoom=74) -> sending it would run TestGetZoom. Latent hook drift, out of this batch.
    const failures78: string[] = [];
    const runCase78 = async (tag: string, fn: () => Promise<void>): Promise<void> => {
      try {
        await fn();
      } catch (e) {
        const msg = e instanceof Error ? e.message : String(e);
        failures78.push(`${tag}: ${msg}`);
        console.log(`FAIL §7/8 ${tag}: ${msg}`);
      }
    };
    const readLogText = (p: string): string => {
      try {
        return readFileSync(p, "utf8");
      } catch {
        return "";
      }
    };
    await runCase78("7-hold-refusal", async () => {
      const app7 = await launchApp({ args: [pdf], isolate: true });
      let base7 = "";
      let st7: St | null = null;
      let isCont0 = -1;
      let isCont1 = -2;
      try {
        await app7.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        const client7 = app7 as unknown as { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
        // Force SINGLE (non-continuous) so a refused start's mode switch is observable.
        await client7.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitPageAndSinglePage")]);
        await sleep(700);
        const res0 = (await client7.cmd(ControlCommand.TestAutorollerState, [])) as unknown[];
        isCont0 = Number(res0[28] ?? -1);
        assert(isCont0 === 0, `§7 precondition: display mode must be NON-continuous (isCont=${isCont0})`);
        base7 = readLogText(app7.logPath);
        // Activate Page Hold (production command path; sets autoPausedByHold).
        await client7.cmd(ControlCommand.TestRunCommand, [cmdId("CmdPageHoldToggle")]);
        await sleep(300);
        // Attempt to start the Autoroller (menu path) while Hold is active -> must be refused.
        await client7.cmd(ControlCommand.TestAutorollerState, [1]);
        await sleep(400);
        st7 = await readState(client7);
        const res1 = (await client7.cmd(ControlCommand.TestAutorollerState, [])) as unknown[];
        isCont1 = Number(res1[28] ?? -2);
      } finally {
        await app7.close();
      }
      // Log evidence, read AFTER close (the process released sumlog.txt):
      const logNew7 = readLogText(app7.logPath);
      const logDelta7 = logNew7.startsWith(base7) ? logNew7.slice(base7.length) : logNew7;
      assert(
        logDelta7.includes("hold active, auto-scroll not running"),
        `§7: Page Hold never activated (no hold log in delta; tail: ...${logDelta7.slice(-200)})`,
      );
      assert(
        logDelta7.includes("start refused: Page Hold is active"),
        `§7: the Autoroller start was NOT refused (hold not active?) -> subject not exercised`,
      );
      assert(st7 !== null, `§7: no state read`);
      assert(st7!.active === 0, `§7: a refused start must not activate (active=${st7!.active})`);
      assert(isCont1 === isCont0, `§7: refused start changed display mode (isCont ${isCont0} -> ${isCont1})`);
      console.log(`PASS §7: refused start leaves display mode + mode flag unchanged (isCont=${isCont1})`);
    });

    // --- 8. F2 (autoroller-f2f3): the speculative prewarm warms the SEGMENT pages at any position ---
    // MEASURED fail-before (the audit's "dead at posY>0" reading was REFUTED by the first probe
    // run: counts posY=0 -> 38, posY>0 -> 35): the old comparison pageOnScreen.Bottom() (CLIENT)
    // > aheadY = vp.y + vp.dy (CANVAS) kept FIRING mid-document, but on the pages BELOW the
    // segment (a deep page's client Bottom() exceeds the canvas coord), wasting the speculative
    // cap (2) while the real segment pages stayed cold -> preview placeholder latency.
    // Discriminator: the prewarm log pages at posY>0 must INCLUDE the geometry's segment pages
    // (partsPageNos = what the preview actually draws, same client band [dy,2dy) as the fix).
    // Pre-fix: parts absent from the warmed set (deep pages warmed instead) -> FAIL. Post-fix:
    // the sets coincide -> PASS. Observable: the "[autoroller] prewarm page=N posY=P" LogInfo
    // lines (AutoScroll.cpp, added with this probe - rcLogf is compiled off: gLogRenderCache=
    // false, RenderCache.cpp:75) in <exeDir>/sumlog.txt, split by posY; delta read AFTER close.
    await runCase78("8-prewarm", async () => {
      const app8 = await launchApp({ args: [pdf], isolate: true });
      let base8 = "";
      let partsMid: number[] = [];
      let posYMid = -1;
      try {
        await app8.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        await app8.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
        await sleep(700);
        const client8 = app8 as unknown as { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
        base8 = readLogText(app8.logPath);
        // Phase 1: start at the top (posY=0).
        let st8 = await readState(client8);
        assert(st8.posY <= 2, `§8 phase1 precondition: posY must be ~0 at the top (posY=${st8.posY})`);
        await client8.cmd(ControlCommand.TestAutorollerState, [1]);
        await sleep(1500);
        await client8.cmd(ControlCommand.TestAutorollerState, [2]);
        await sleep(200);
        // Phase 2: mid-document (posY > vpDy). Sample the GEOMETRY parts WHILE RUNNING
        // (after stop lineY=0 -> Geom fails -> 0 parts).
        for (let i = 0; i < 8 && st8.posY <= st8.vpDy; i++) {
          await client8.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollDownPage")]);
          await sleep(300);
          st8 = await readState(client8);
        }
        assert(st8.posY > st8.vpDy, `§8 phase2 precondition unreachable: posY=${st8.posY} vpDy=${st8.vpDy}`);
        await client8.cmd(ControlCommand.TestAutorollerState, [1]);
        const band8 = await expectEventually(
          async () => {
            const s = await readState(client8);
            return s.active === 1 && s.contBottom >= 0 && s.lineY > 40 ? s : null;
          },
          { timeoutMs: 60000, intervalMs: 150, label: "§8 band" },
        );
        partsMid = band8.partsPageNos;
        posYMid = band8.posY;
        assert(
          partsMid.length >= 1,
          `§8 phase2: geometry produced 0 parts at posY=${posYMid} (subject not exercised)`,
        );
        assert(
          band8.posY > band8.vpDy,
          `§8 phase2: posY collapsed during run (posY=${band8.posY} vpDy=${band8.vpDy})`,
        );
        await sleep(800);
        await client8.cmd(ControlCommand.TestAutorollerState, [2]);
        await sleep(300);
      } finally {
        await app8.close();
      }
      const logNew8 = readLogText(app8.logPath);
      const delta8 = logNew8.startsWith(base8) ? logNew8.slice(base8.length) : logNew8;
      const lines8 = delta8.split("\n").filter((l) => l.includes("[autoroller] prewarm page="));
      const parse8 = (l: string): { page: number; posY: number } => {
        const m = l.match(/prewarm page=(-?\d+) posY=(-?\d+)/);
        return m ? { page: Number(m[1]), posY: Number(m[2]) } : { page: -1, posY: -99 };
      };
      const top8 = lines8.map(parse8).filter((x) => x.posY === 0);
      const mid8 = lines8.map(parse8).filter((x) => x.posY > 0);
      const topPages = [...new Set(top8.map((x) => x.page))].sort((a, b) => a - b);
      const midPages = [...new Set(mid8.map((x) => x.page))].sort((a, b) => a - b);
      console.log(
        `§8 prewarm: posY=0 pages=[${topPages.join(",")}] n=${top8.length}; ` +
          `posY>0 pages=[${midPages.join(",")}] n=${mid8.length}; geometry parts at posY=${posYMid}: [${partsMid.join(",")}]`,
      );
      assert(
        top8.length >= 1,
        `§8: no speculative prewarm at posY=0 (count=${top8.length}) -> subject not exercised`,
      );
      assert(mid8.length >= 1, `§8: no speculative prewarm at posY>0 (count=${mid8.length})`);
      // F2 DISCRIMINATOR (fail-before MEASURED on the old predicate: posY=0 warmed [1,3,4,5,6,7,8]
      // n=38; posY>0 warmed the FULL flood [1,2,3,4,5,6,7,8] n=205 - the canvas-mixed comparison
      // saturates the cap-2 speculative queue with below-segment pages). Fixture pages are
      // exactly vpDy tall (§6 cycle arithmetic: posY advances by vpDy crossing page boundaries;
      // m1 posY=1520 ~= 2*798) -> the client band [dy, 2*dy) intersects at most ~2 page rects
      // (+ pageSpacing) -> post-fix the warmed set stays small; the flood violates the bound.
      // Bound 5 = 2 band pages + spacing/boundary slack.
      assert(
        topPages.length <= 5,
        `§8: posY=0 prewarm is an indiscriminate flood (warmed=[${topPages.join(",")}] n=${topPages.length} > 5)`,
      );
      assert(
        midPages.length <= 5,
        `§8: prewarm at posY>0 is an indiscriminate flood (warmed=[${midPages.join(",")}] n=${midPages.length} > 5) ` +
          `- F2: old predicate warmed the pages below the segment instead of the band`,
      );
      const missing8 = partsMid.filter((p) => !midPages.includes(p));
      assert(
        missing8.length === 0,
        `§8: prewarm at posY>0 missed the geometry segment pages parts=[${partsMid.join(",")}] ` +
          `warmed=[${midPages.join(",")}] (F2: predicate warmed the wrong pages - CLIENT Bottom() vs CANVAS aheadY)`,
      );
    });

    assert(failures78.length === 0, `§7/§8 failures:\n${failures78.join("\n")}`);

    // --- 9. A5/A7 (release-audit): the END-STOP paths must restore what the start applied ---
    // Fail-before: the 3 tick end-stop sites (AutoScroll.cpp:937-948 pre-check / :950-968 timer /
    // :1002-1013 in-cycle) flip active/autorollerMode + KillTimer + toolbar, but do NOT restore the
    // display mode and do NOT clear autorollerPreviewActive -> after an end-of-document stop the
    // window stays Continuous (isCont res[28] stuck 1) and the button label stays "Autoroller"
    // (res[27]) while the mode is autoscroll. Lever: 2-page fixture + FitPageAndSingle (isCont0=0)
    // + max speed (kMaxSpeedMultiplier=0.4) -> document end in ~30s (pre-check/in-cycle sites).
    const failures910: string[] = [];
    const runCase910 = async (tag: string, fn: () => Promise<void>): Promise<void> => {
      try {
        await fn();
      } catch (e) {
        const msg = e instanceof Error ? e.message : String(e);
        failures910.push(`${tag}: ${msg}`);
        console.log(`FAIL §9/10 ${tag}: ${msg}`);
      }
    };
    await runCase910("9-endstop-restore", async () => {
      const pdf2 = join(ROOT, "tests", "autoroller-grid.pdf");
      const app9 = await launchApp({ args: [pdf2], isolate: true });
      try {
        await app9.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        const client9 = app9 as unknown as { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
        // wait for the document (vpDy>100 = loaded, §1 precedent) — without it the toggle
        // early-returns (no dm) and isCont0 would pass vacuously (no-doc -> dmH null -> 0)
        await expectEventually(
          async () => {
            const s = await readState(client9);
            return s.vpDy > 100 ? s : null;
          },
          { timeoutMs: 20000, intervalMs: 200, label: "§9 doc load" },
        );
        await client9.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitPageAndSinglePage")]);
        await sleep(700);
        const res0 = (await client9.cmd(ControlCommand.TestAutorollerState, [])) as unknown[];
        const isCont0 = Number(res0[28] ?? -1);
        assert(isCont0 === 0, `§9 precondition: must start NON-continuous (isCont=${isCont0})`);
        const logBase9 = readLogText(app9.logPath); // subject-exercised proof (start + end-stop logs)
        await client9.cmd(ControlCommand.TestAutorollerState, [1]); // menu path: mode -> Continuous
        await sleep(400);
        {
          // press to the CEILING (replaces the fixed x8 — the §9 header already documents "max
          // speed (kMaxSpeedMultiplier=0.4) -> document end in ~30s"; now it is actually true):
          // press until the hook's lineSpeed STOPS increasing; the assert proves the ceiling
          // (fresh app, default start). The end-stop wait below runs at max speed.
          const up9 = cmdId("CmdAutoScrollSpeedUp");
          const rd9 = async (): Promise<number> =>
            Number((await client9.cmd(ControlCommand.TestAutorollerState, []))[4] ?? 0);
          const from = await rd9();
          let cur = from;
          let presses = 0;
          for (; presses < 80; presses++) {
            await client9.cmd(ControlCommand.TestRunCommand, [up9]);
            await sleep(80); // let the hook publish the new speed before the next read
            const next = await rd9();
            if (next > cur) {
              cur = next;
              continue;
            }
            await client9.cmd(ControlCommand.TestRunCommand, [up9]); // confirm: the hook may publish a tick late
            await sleep(200);
            const again = await rd9();
            if (again > cur) {
              cur = again;
              continue;
            }
            break; // two consecutive no-increase reads -> at the ceiling
          }
          // Ceiling assert, GATED on the roller state: a small doc can legitimately END-STOP
          // almost immediately after the mode switch (this §9 header says so), and a headless
          // focus-flake pause can stop it too — a stopped roller ignores the speed commands, so
          // a frozen lineSpeed there is NOT a speed-control regression. The end-stop wait below
          // self-heals flakes and the log asserts prove the subject either way; the ceiling
          // subject itself is proven by §§4/5/6/10 in this run.
          const stEnd9 = await readState(client9);
          assert(
            presses < 80 && (cur > from || stEnd9.active === 0),
            `§9: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses}, active=${stEnd9.active})`,
          );
          console.log(
            `§9: speed at ceiling after ${presses} presses (${from} -> ${cur})` +
              (stEnd9.active === 0 ? " (already stopped: end-stop/focus-flake — ceiling proven by §§4/5/6/10)" : ""),
          );
        }
        // End-stop detection: the end-stop sites CLEAR autorollerMode; a headless focus-flake
        // pause (AutoScrollPauseForFocus — logged "[autoscroll] paused: frame deactivated") does
        // NOT -> self-heal it (autoroller-test :808-810 precedent) instead of mistaking it for
        // the end-stop.
        const ended = await expectEventually(
          async () => {
            const s = await readState(client9);
            if (s.active === 0 && s.mode === 1) {
              await client9.cmd(ControlCommand.TestAutorollerState, [1]); // focus-flake pause: resume
              return null;
            }
            return s.active === 0 && s.mode === 0 ? s : null;
          },
          { timeoutMs: 120000, intervalMs: 200, label: "§9 end-stop" },
        );
        // subject-exercised proof: the start AND the end-stop path really ran (log delta —
        // a small doc can end-stop almost immediately after the mode switch; the end-wait
        // catches the stopped state either way, and these logs prove the subject ran)
        const logNew9 = readLogText(app9.logPath);
        const logDelta9 = logNew9.startsWith(logBase9) ? logNew9.slice(logBase9.length) : logNew9;
        assert(
          logDelta9.includes("[autoroller] start speed="),
          "§9: no start log — the toggle never started (subject not exercised)",
        );
        assert(
          logDelta9.includes("reached end of document, stopping"),
          "§9: no end-stop log — the end-stop path never ran (subject not exercised)",
        );
        const resEnd = (await client9.cmd(ControlCommand.TestAutorollerState, [])) as unknown[];
        const isContEnd = Number(resEnd[28] ?? -2);
        const labelEnd = String(resEnd[27] ?? "").trim().toLowerCase();
        assert(
          isContEnd === isCont0,
          `§9: end-stop leaked the display mode (isCont ${isCont0} -> ${isContEnd}) — A5: the end-stop sites must restore the saved mode`,
        );
        assert(
          labelEnd.includes("autoscroll"),
          `§9: end-stop left a stale button label ("${labelEnd}") — A7: the label must follow the mode`,
        );
        console.log(`§9 end-stop: isCont ${isCont0} -> ${isContEnd}, label="${labelEnd}" — restored`);
      } finally {
        await app9.close();
      }
    });

    // --- 10. A2 (release-audit): overlap-by-A — NO seam jump at the old gap row ---
    // Fail-before: the band clip started at `offset` (Canvas.cpp:5087 band{0,offset,...}; Geom
    // clipRect{0,offset,...}) -> client rows [0,10) showed the CURRENT viewport content while
    // rows [10,lineY) showed the NEXT-viewport content: a cell-row JUMP at row 10 (the seam that
    // cuts text). Overlap: the band covers [0,lineY) -> rows 0..lineY are ALL next-viewport
    // content (no jump at 10); the only jump is at the line (cut == peru). Probe: decode grid cell
    // rows (cellFromColor) in 3 windows at mid-cycle, posY>0: medA=rows[2,8), medB=rows[12,lineY-5),
    // medC=rows[lineY+5,lineY+40). Fail-before: |medA-medB| > 2 (seam). Pass-after: |medA-medB| <= 2
    // + cut==peru sanity. Fixture pages ~5977 device px (30 rows x ~199px) -> one viewport ≈ 4 cell
    // rows; the pre-fix seam jump is ~4-5 rows.
    await runCase910("10-seam-overlap", async () => {
      const app10 = await launchApp({ args: [pdf], isolate: true });
      try {
        await app10.cmd(ControlCommand.SetWindowSize, [1200, 900]);
        await sleep(600);
        await app10.cmd(ControlCommand.TestRunCommand, [cmdId("CmdZoomFitWidthAndContinuous")]);
        await sleep(700);
        const client10 = app10 as unknown as { cmd: (c: unknown, a?: unknown[]) => Promise<unknown[]> };
        let st10 = await readState(client10);
        for (let i = 0; i < 6 && st10.posY <= st10.vpDy; i++) {
          await client10.cmd(ControlCommand.TestRunCommand, [cmdId("CmdScrollDownPage")]);
          await sleep(300);
          st10 = await readState(client10);
        }
        assert(st10.posY > st10.vpDy, `§10 precondition unreachable: posY=${st10.posY} vpDy=${st10.vpDy}`);
        await client10.cmd(ControlCommand.TestAutorollerState, [1]);
        {
          // press to the ceiling (replaces the fixed x2): see the §4 note — fresh app10, so the
          // ceiling assert proves the speed-control subject; the band wait below runs at max.
          const up10 = cmdId("CmdAutoScrollSpeedUp");
          const rd10 = async (): Promise<number> =>
            Number((await client10.cmd(ControlCommand.TestAutorollerState, []))[4] ?? 0);
          const from = await rd10();
          let cur = from;
          let presses = 0;
          for (; presses < 80; presses++) {
            await client10.cmd(ControlCommand.TestRunCommand, [up10]);
            await sleep(80);
            const next = await rd10();
            if (next > cur) {
              cur = next;
              continue;
            }
            await client10.cmd(ControlCommand.TestRunCommand, [up10]); // confirm: the hook may publish a tick late
            await sleep(200);
            const again = await rd10();
            if (again > cur) {
              cur = again;
              continue;
            }
            break;
          }
          assert(
            presses < 80 && cur > from,
            `§10: speed-up never reached the ceiling (lineSpeed ${from} -> ${cur}, presses=${presses})`,
          );
          console.log(`§10: speed at ceiling after ${presses} presses (${from} -> ${cur})`);
        }
        const band = await expectEventually(
          async () => {
            const s = await readState(client10);
            if (s.active === 0) {
              await client10.cmd(ControlCommand.TestAutorollerState, [1]); // headless focus-flake self-heal
              return null;
            }
            return s.active === 1 && s.lineY > s.vpDy * 0.35 && s.lineY < s.vpDy * 0.7 ? s : null;
          },
          { timeoutMs: 60000, intervalMs: 100, label: "§10 band" },
        );
        const hwnd = findCanvasHwnd("autoroller-grid-8p.pdf");
        assert(hwnd !== 0, "§10: canvas not found");
        const shot = tmpPath("autoroller-seam-10.png");
        captureWindowToPng(hwnd, shot);
        const img = decodePng(readFileSync(shot));
        const lineRow = Math.round(band.lineY);
        const medOf = (arr: number[]): number => (arr.length ? arr.sort((a, b) => a - b)[Math.floor(arr.length / 2)] : -1);
        const rowsIn = (from: number, to: number): number[] => {
          const out: number[] = [];
          for (let y = Math.max(0, from); y <= Math.min(img.h - 1, to); y += 1) {
            for (const frac of [0.3, 0.5, 0.7]) {
              const x = Math.round(img.w * frac);
              const i = (y * img.w + x) * img.bpp;
              const c = cellFromColor(img.data[i], img.data[i + 1], img.data[i + 2]);
              if (c) out.push(c.row);
            }
          }
          return out;
        };
        const medA = medOf(rowsIn(2, 8));
        const medB = medOf(rowsIn(12, lineRow - 5));
        const medC = medOf(rowsIn(lineRow + 5, lineRow + 40));
        let peruRow = -1;
        let best = 0;
        for (let y = 0; y < img.h; y++) {
          let n = 0;
          for (let x = 0; x < img.w; x++) {
            const i = (y * img.w + x) * img.bpp;
            if (
              Math.abs(img.data[i] - 205) <= 8 &&
              Math.abs(img.data[i + 1] - 133) <= 8 &&
              Math.abs(img.data[i + 2] - 63) <= 8
            ) {
              n++;
            }
          }
          if (n > best) {
            best = n;
            peruRow = y;
          }
        }
        console.log(
          `§10 medians: strip(2-8)=${medA} band(12..${lineRow - 5})=${medB} below(${lineRow + 5}..${lineRow + 40})=${medC} peru=${peruRow} lineY=${band.lineY} posY=${band.posY}`,
        );
        assert(medA >= 0 && medB >= 0 && medC >= 0, `§10: decode failed (medA=${medA} medB=${medB} medC=${medC})`);
        assert(peruRow >= 0, "§10: no peru line found");
        assert(
          medB !== medC,
          `§10: band and below-line decode to the SAME cell rows (${medB}) — cut not detected (sanity)`,
        );
        assert(
          Math.abs(medA - medB) <= 2,
          `§10: SEAM JUMP at the old gap row — strip=${medA} vs band=${medB} (|Δ|>2): rows [0,offset) still show current-viewport content (A2: the band must cover from row 0)`,
        );
        assert(Math.abs(peruRow - lineRow) <= 6, `§10: cut != peru (peru=${peruRow} lineY=${lineRow})`);
        console.log(`§10 PASS: no seam jump (strip=${medA} band=${medB}), cut==peru (${peruRow}~${lineRow})`);
      } finally {
        await app10.close();
      }
    });

    assert(failures910.length === 0, `§9/§10 failures:\n${failures910.join("\n")}`);

    console.log(
      "PASS: geometry legs §4-§10 (mid-doc paint, line/cut alignment, resize, hold refusal, prewarm, end-stop, seam overlap)",
    );
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}