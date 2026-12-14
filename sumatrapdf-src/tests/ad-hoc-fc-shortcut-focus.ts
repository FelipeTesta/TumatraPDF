// Ad-hoc: '5' key and numpad 5 trigger the Flashcard Focus command (recenter active card).
// Verifies:
// 1. With study session active and card MASKED: scroll page far away -> POST '5' -> card vertically recentered
// 2. Same with numpad 5 (VK_NUMPAD5 = 0x65)
// 3. Outside study session: '5' is a safe no-op (handler returns true, no crash)
import { ControlClient, ControlCommand, withControlledSumatra } from "../cmd/control";
import { EXE, runStandalone, cmdId, tmpPath } from "./util";
import * as fs from "node:fs";
import * as path from "node:path";
import { postMessage } from "./winapi";

const VK_NUMPAD5 = 0x65;

const FIXTURE_SRC = path.join(import.meta.dir, "..", "ext", "a-zlib", "zlib.3.pdf");

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function parseKV(s: string): Record<string, number> {
  const out: Record<string, number> = {};
  for (const part of s.trim().split(/\s+/)) {
    const eq = part.indexOf("=");
    if (eq > 0) {
      out[part.slice(0, eq)] = parseInt(part.slice(eq + 1), 10);
    }
  }
  return out;
}

async function runCmd(client: ControlClient, cmdId: number): Promise<void> {
  const res = await client.request(ControlCommand.TestRunCommand, [cmdId]);
  if (res[0] !== 1) {
    throw new Error(`TestRunCommand(${cmdId}) failed: ${JSON.stringify(res)}`);
  }
}

async function getActiveCardRect(client: ControlClient): Promise<{ cardRect: number[]; vpRect: number[] }> {
  const res = await client.request(ControlCommand.TestFlashcardActiveCardRect, []);
  if (res[0] !== 1) {
    throw new Error(`TestFlashcardActiveCardRect failed: ${JSON.stringify(res)}`);
  }
  const cardRect = [res[1] as number, res[2] as number, res[3] as number, res[4] as number];
  const vpRect = [res[5] as number, res[6] as number, res[7] as number, res[8] as number];
  return { cardRect, vpRect };
}

async function scrollPage(client: ControlClient, dx: number, dy: number): Promise<number> {
  const res = await client.request(ControlCommand.TestScrollPage, [dx, dy]);
  if (res[0] !== 1) {
    throw new Error(`TestScrollPage failed: ${JSON.stringify(res)}`);
  }
  return res[1] as number;
}

async function waitForDoc(client: ControlClient): Promise<void> {
  for (let i = 0; i < 40; i++) {
    const res = await client.request(ControlCommand.TestGetCanvasInfo, []);
    if (res[0] === 1 && (res[5] as number) > 0) {
      return;
    }
    await sleep(300);
  }
  throw new Error("document did not load in time");
}

function assert(cond: boolean, msg: string): void {
  if (!cond) {
    throw new Error(`ASSERT: ${msg}`);
  }
}

function cardCenterY(cardRect: number[]): number {
  return (cardRect[1] + cardRect[3]) / 2;
}

function vpCenterY(vpRect: number[]): number {
  return (vpRect[1] + vpRect[3]) / 2;
}

function distToCenter(cardRect: number[], vpRect: number[]): number {
  return Math.abs(cardCenterY(cardRect) - vpCenterY(vpRect));
}

async function pollUntilCentered(
  client: ControlClient,
  maxDist: number,
  timeoutMs = 5000,
): Promise<{ cardRect: number[]; vpRect: number[] }> {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const rects = await getActiveCardRect(client);
    if (distToCenter(rects.cardRect, rects.vpRect) <= maxDist) {
      return rects;
    }
    await sleep(100);
  }
  const final = await getActiveCardRect(client);
  throw new Error(
    `Card did not recenter within ${timeoutMs}ms; dist=${distToCenter(final.cardRect, final.vpRect)} > ${maxDist}`,
  );
}

async function setupStudyWithCard(client: ControlClient): Promise<void> {
  const fcToggleId = cmdId("CmdFlashcardToggle");
  const fcStudyId = cmdId("CmdFlashcardStudy");

  await runCmd(client, fcToggleId);
  await sleep(500);
  await client.request(ControlCommand.TestCreateFlashcard, [1]);
  await sleep(500);
  await runCmd(client, fcStudyId);
  await sleep(1000);
}

export async function testit(): Promise<void> {
  const pdf = tmpPath("fc-shortcut-focus.pdf");
  fs.copyFileSync(FIXTURE_SRC, pdf);

  await withControlledSumatra(
    EXE,
    async (client: ControlClient, proc: Bun.Subprocess) => {
      await waitForDoc(client);

      // Get the app PID from the spawned process and find the main frame window
      const pid = proc.pid;
      const { findTopWindow } = await import("./winapi.ts");
      const frameHwnd = findTopWindow(pid, "SUMATRA_PDF_FRAME");
      if (!frameHwnd) {
        throw new Error("Could not find main frame window for posting key messages");
      }
      console.log(`[setup] Found frame HWND: ${frameHwnd} (pid=${pid})`);

      await setupStudyWithCard(client);

      // -----------------------------------------------------------------------
      // TEST 1: '5' key (VK '5' = 0x35) recenters a masked card
      // -----------------------------------------------------------------------
      let rects = await getActiveCardRect(client);
      console.log(`[TEST1] Initial card rect: ${JSON.stringify(rects.cardRect)}, vp: ${JSON.stringify(rects.vpRect)}`);
      const initialDist = distToCenter(rects.cardRect, rects.vpRect);
      console.log(`[TEST1] Initial distance to center: ${initialDist.toFixed(1)}`);

      // Scroll far down to move card off-center
      await scrollPage(client, 0, 2000);
      await sleep(200);
      rects = await getActiveCardRect(client);
      console.log(`[TEST1] After scroll: card=${JSON.stringify(rects.cardRect)}, vp=${JSON.stringify(rects.vpRect)}`);
      const distBefore = distToCenter(rects.cardRect, rects.vpRect);
      assert(distBefore > 50, `Card should be far off-center after scrolling, dist=${distBefore}`);

      // POST '5' key (VK '5' = 0x35)
      console.log("[TEST1] Posting '5' key (VK 0x35)...");
      const WM_KEYDOWN = 0x0100;
      postMessage(frameHwnd, WM_KEYDOWN, 0x35, 0);
      await sleep(300);

      // Poll until card recentered (distance shrinks significantly)
      rects = await pollUntilCentered(client, distBefore * 0.3);
      console.log(`[TEST1] After '5' key: card=${JSON.stringify(rects.cardRect)}, vp=${JSON.stringify(rects.vpRect)}`);
      const distAfter = distToCenter(rects.cardRect, rects.vpRect);
      console.log(`[TEST1] Distance before: ${distBefore.toFixed(1)}, after: ${distAfter.toFixed(1)}`);
      assert(
        distAfter < distBefore * 0.5,
        `'5' key did not recenter card enough: distBefore=${distBefore.toFixed(1)}, distAfter=${distAfter.toFixed(1)}`,
      );
      console.log("[TEST1] PASS: '5' key recentered masked card");

      // -----------------------------------------------------------------------
      // TEST 2: Numpad 5 (VK_NUMPAD5 = 0x65) recenters a masked card
      // -----------------------------------------------------------------------
      // Scroll far down again
      await scrollPage(client, 0, 2000);
      await sleep(200);
      rects = await getActiveCardRect(client);
      console.log(`[TEST2] After scroll: card=${JSON.stringify(rects.cardRect)}, vp=${JSON.stringify(rects.vpRect)}`);
      const distBefore2 = distToCenter(rects.cardRect, rects.vpRect);
      assert(distBefore2 > 50, `Card should be far off-center after scrolling, dist=${distBefore2}`);

      // POST numpad 5 key (VK_NUMPAD5 = 0x65)
      console.log("[TEST2] Posting numpad 5 key (VK 0x65)...");
      postMessage(frameHwnd, WM_KEYDOWN, VK_NUMPAD5, 0);
      await sleep(300);

      rects = await pollUntilCentered(client, distBefore2 * 0.3);
      console.log(`[TEST2] After numpad 5: card=${JSON.stringify(rects.cardRect)}, vp=${JSON.stringify(rects.vpRect)}`);
      const distAfter2 = distToCenter(rects.cardRect, rects.vpRect);
      console.log(`[TEST2] Distance before: ${distBefore2.toFixed(1)}, after: ${distAfter2.toFixed(1)}`);
      assert(
        distAfter2 < distBefore2 * 0.5,
        `Numpad 5 did not recenter card enough: distBefore=${distBefore2.toFixed(1)}, distAfter=${distAfter2.toFixed(1)}`,
      );
      console.log("[TEST2] PASS: Numpad 5 recentered masked card");

      // -----------------------------------------------------------------------
      // TEST 3: Outside study session - '5' key is safe no-op
      // -----------------------------------------------------------------------
      const fcStudyId = cmdId("CmdFlashcardStudy");
      await runCmd(client, fcStudyId);
      await sleep(500);

      // Post '5' key outside study - should be handled (no-op) without crash
      console.log("[TEST3] Posting '5' key outside study session...");
      postMessage(frameHwnd, WM_KEYDOWN, 0x35, 0);
      await sleep(300);

      // Verify app still responsive by toggling flashcard toolbar
      const fcToggleId = cmdId("CmdFlashcardToggle");
      await runCmd(client, fcToggleId);
      await sleep(300);

      console.log("[TEST3] PASS: '5' key is safe no-op outside study session");

      // Also verify numpad 5 outside study
      console.log("[TEST3b] Posting numpad 5 key outside study session...");
      postMessage(frameHwnd, WM_KEYDOWN, VK_NUMPAD5, 0);
      await sleep(300);

      await runCmd(client, fcToggleId);
      await sleep(300);

      console.log("[TEST3b] PASS: Numpad 5 key is safe no-op outside study session");

      console.log("\n=== ALL TESTS PASSED ===");
    },
    [pdf],
    { allowedExitCodes: [5] },
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}