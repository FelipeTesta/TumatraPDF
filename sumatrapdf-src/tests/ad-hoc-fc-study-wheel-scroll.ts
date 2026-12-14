// Ad-hoc: flashcard study mode - wheel scroll should not jump
// Reproduces: during study mode, manual wheel scroll jumps to another location
// FAIL-BEFORE: wheel scroll causes jump (view moves to unexpected position)
// PASS-AFTER: wheel scroll moves view by wheel amount, no jump

import { ControlClient, ControlCommand, withControlledSumatra } from "../cmd/control.ts";
import { EXE, runStandalone, cmdId, tmpPath } from "./util.ts";
import { postMessage } from "./winapi.ts";
import * as fs from "node:fs";
import * as path from "node:path";

const WM_MOUSEWHEEL = 0x020A;
const WHEEL_DELTA = 120;

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function assert(cond: boolean, msg: string): void {
  if (!cond) throw new Error(`ASSERT: ${msg}`);
}

async function getCanvasInfo(client: ControlClient): Promise<{ canvas: number[]; pages: number[][] }> {
  const res = await client.request(ControlCommand.TestGetCanvasInfo, []);
  if (res[0] !== 1) throw new Error(`TestGetCanvasInfo failed: ${JSON.stringify(res)}`);
  const canvas = [res[1] as number, res[2] as number, res[3] as number, res[4] as number];
  const pageCount = res[5] as number;
  const pages: number[][] = [];
  for (let i = 0; i < pageCount; i++) {
    const idx = 6 + i * 5;
    pages.push([res[idx] as number, res[idx+1] as number, res[idx+2] as number, res[idx+3] as number, res[idx+4] as number]);
  }
  return { canvas, pages };
}

async function getPageNo(client: ControlClient): Promise<number> {
  const res = await client.request(ControlCommand.TestGetPageNo, []);
  if (res[0] !== 1) throw new Error(`TestGetPageNo failed: ${JSON.stringify(res)}`);
  return res[1] as number;
}

async function getActiveCardRect(client: ControlClient): Promise<{ cardRect: number[]; vpRect: number[] }> {
  const res = await client.request(ControlCommand.TestFlashcardActiveCardRect, []);
  if (res[0] !== 1) throw new Error(`TestFlashcardActiveCardRect failed: ${JSON.stringify(res)}`);
  return {
    cardRect: [res[1] as number, res[2] as number, res[3] as number, res[4] as number],
    vpRect: [res[5] as number, res[6] as number, res[7] as number, res[7] as number]
  };
}

export async function testit(): Promise<void> {
  const FIXTURE_SRC = path.join(import.meta.dir, "..", "ext", "a-zlib", "zlib.3.pdf");
  const pdf = tmpPath("fc-study-wheel-scroll.pdf");
  fs.copyFileSync(FIXTURE_SRC, pdf);

  await withControlledSumatra(
    EXE,
    async (client: ControlClient, proc: Bun.Subprocess) => {
      // Wait for document to load
      for (let i = 0; i < 40; i++) {
        const res = await client.request(ControlCommand.TestGetCanvasInfo, []);
        if (res[0] === 1 && (res[5] as number) > 0) break;
        await sleep(300);
      }

      // Enable flashcard mode and study
      const fcToggleId = cmdId("CmdFlashcardToggle");
      const fcStudyId = cmdId("CmdFlashcardStudy");
      await client.request(ControlCommand.TestRunCommand, [fcToggleId]);
      await sleep(500);
      await client.request(ControlCommand.TestCreateFlashcard, [1]);
      await sleep(500);
      await client.request(ControlCommand.TestRunCommand, [fcStudyId]);
      await sleep(1000);

      // Get initial state after study auto-scroll to card
      const initialPage = await getPageNo(client);
      const initialCanvas = await getCanvasInfo(client);
      const initialCardRect = await getActiveCardRect(client);
      console.log(`[INIT] page=${initialPage}, canvas=${JSON.stringify(initialCanvas.canvas)}, cardRect=${JSON.stringify(initialCardRect.cardRect)}`);

      // Wait a bit for any animations to settle
      await sleep(500);

      const pageBeforeWheel = await getPageNo(client);
      const canvasBeforeWheel = await getCanvasInfo(client);
      console.log(`[BEFORE WHEEL] page=${pageBeforeWheel}, canvas.y=${canvasBeforeWheel.canvas[1]}`);

      // Post a wheel UP event (scroll up to see text above flashcard)
      // Negative delta = scroll up
      // Need to post to the CANVAS window, not the frame
      const { findTopWindow, findChildWindow, postMessage } = await import("./winapi.ts");
      const frameHwnd = findTopWindow(proc.pid, "SUMATRA_PDF_FRAME");
      if (!frameHwnd) throw new Error("Could not find frame window");
      
      // Find the canvas window (child of frame with class "SUMATRA_PDF_CANVAS")
      const canvasHwnd = findChildWindow(frameHwnd, "SUMATRA_PDF_CANVAS");
      if (!canvasHwnd) throw new Error("Could not find canvas window");
      console.log(`[DEBUG] Posting wheel to canvas HWND: ${canvasHwnd}`);
      
      // Post wheel up (delta = -120) to canvas
      postMessage(canvasHwnd, WM_MOUSEWHEEL, ((-WHEEL_DELTA & 0xffff) << 16) >>> 0, 0);
      await sleep(300);

      const pageAfterWheel1 = await getPageNo(client);
      const canvasAfterWheel1 = await getCanvasInfo(client);
      console.log(`[AFTER WHEEL 1] page=${pageAfterWheel1}, canvas.y=${canvasAfterWheel1.canvas[1]}`);

      // Check if page jumped unexpectedly
      const pageJump1 = pageAfterWheel1 !== pageBeforeWheel;
      const canvasJump1 = Math.abs(canvasAfterWheel1.canvas[1] - canvasBeforeWheel.canvas[1]) > 50; // more than normal scroll
      
      console.log(`[CHECK 1] pageJump=${pageJump1}, canvasJump=${canvasJump1}`);
      
      if (pageJump1 || canvasJump1) {
        console.log(`[FAIL-BEFORE] Wheel scroll caused unexpected jump!`);
        console.log(`  page: ${pageBeforeWheel} -> ${pageAfterWheel1}`);
        console.log(`  canvas.y: ${canvasBeforeWheel.canvas[1]} -> ${canvasAfterWheel1.canvas[1]}`);
        throw new Error("FAIL-BEFORE: Wheel scroll caused unexpected jump (the bug)");
      }

      // Post a second wheel event
      postMessage(canvasHwnd, WM_MOUSEWHEEL, ((-WHEEL_DELTA & 0xffff) << 16) >>> 0, 0);
      await sleep(300);

      const pageAfterWheel2 = await getPageNo(client);
      const canvasAfterWheel2 = await getCanvasInfo(client);
      console.log(`[AFTER WHEEL 2] page=${pageAfterWheel2}, canvas.y=${canvasAfterWheel2.canvas[1]}`);

      // Check if view jumped back to card position (deferred task)
      const canvasJump2 = Math.abs(canvasAfterWheel2.canvas[1] - canvasAfterWheel1.canvas[1]) > 50;
      console.log(`[CHECK 2] canvasJump2=${canvasJump2}`);
      
      if (canvasJump2) {
        console.log(`[FAIL] View jumped back after second wheel (deferred task)`);
        throw new Error("FAIL: View jumped back after second wheel");
      }

      // Wait for potential idle/restore timer
      await sleep(2000);

      const pageAfterIdle = await getPageNo(client);
      const canvasAfterIdle = await getCanvasInfo(client);
      console.log(`[AFTER IDLE] page=${pageAfterIdle}, canvas.y=${canvasAfterIdle.canvas[1]}`);

      const canvasJumpIdle = Math.abs(canvasAfterIdle.canvas[1] - canvasAfterWheel2.canvas[1]) > 50;
      console.log(`[CHECK IDLE] canvasJumpIdle=${canvasJumpIdle}`);
      
      if (canvasJumpIdle) {
        console.log(`[FAIL] View jumped back after idle (restore task)`);
        throw new Error("FAIL: View jumped back after idle");
      }

      console.log("=== ALL CHECKS PASSED ===");
    },
    [pdf],
    { allowedExitCodes: [5] },
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}