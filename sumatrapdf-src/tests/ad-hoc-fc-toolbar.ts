// Ad-hoc: flashcard toolbar vs autoscroll button (B1) + flashcard rebar band
// height on wrap (B2). Functional/numeric only — no screenshots.
//
// B1: with the flashcard toolbar OPEN and study OFF, the autoscroll toolbar
//     button must be ENABLED; with study ON it must be DISABLED; study OFF
//     again -> ENABLED.
// B2: narrow the frame until the flashcard toolbar wraps to >= 2 rows; the
//     rebar band cyChild must grow with the rows and neither the rebar window
//     nor the toolbar window may clip the band.
import { ControlClient, ControlCommand, withControlledSumatra } from "../cmd/control";
import { EXE, runStandalone, cmdId, tmpPath } from "./util";
import * as fs from "node:fs";
import * as path from "node:path";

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

async function btnEnabled(client: ControlClient, cmdId: number): Promise<Record<string, number>> {
  const res = await client.request(ControlCommand.TestToolbarButtonEnabled, [cmdId]);
  if (res[0] !== 0) {
    throw new Error(`TestToolbarButtonEnabled failed: ${JSON.stringify(res)}`);
  }
  return parseKV(res[1] as string);
}

async function fcInfo(client: ControlClient): Promise<Record<string, number>> {
  const res = await client.request(ControlCommand.TestFlashcardRebarInfo, []);
  if (res[0] !== 0) {
    throw new Error(`TestFlashcardRebarInfo failed: ${JSON.stringify(res)}`);
  }
  return parseKV(res[1] as string);
}

async function runCmd(client: ControlClient, cmdId: number): Promise<void> {
  const res = await client.request(ControlCommand.TestRunCommand, [cmdId]);
  if (res[0] !== 1) {
    throw new Error(`TestRunCommand(${cmdId}) failed: ${JSON.stringify(res)}`);
  }
}

function assert(cond: boolean, msg: string): void {
  if (!cond) {
    throw new Error(`ASSERT: ${msg}`);
  }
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

export async function testit(): Promise<void> {
  const pdf = tmpPath("fc-toolbar.pdf");
  fs.copyFileSync(FIXTURE_SRC, pdf);

  await withControlledSumatra(
    EXE,
    async (client: ControlClient) => {
      await waitForDoc(client);
      const asId = cmdId("CmdAutoScrollToggle");
      const fcToggleId = cmdId("CmdFlashcardToggle");
      const fcStudyId = cmdId("CmdFlashcardStudy");

      // ---------- B1: autoscroll button vs flashcard toolbar / study mode ----------
      let b = await btnEnabled(client, asId);
      console.log(`[B1] baseline (flashcard off): ${JSON.stringify(b)}`);
      assert(b.present === 1, `autoscroll button present in main toolbar: ${JSON.stringify(b)}`);
      assert(b.enabled === 1, `B1 baseline: autoscroll ENABLED with flashcard off, got ${JSON.stringify(b)}`);

      // open the flashcard toolbar, study OFF -> autoscroll must stay ENABLED
      await runCmd(client, fcToggleId);
      await sleep(800);
      b = await btnEnabled(client, asId);
      console.log(`[B1] flashcard toolbar ON, study OFF: ${JSON.stringify(b)}`);
      assert(
        b.enabled === 1,
        `B1: flashcard toolbar open (study OFF) must keep autoscroll ENABLED, got ${JSON.stringify(b)}`,
      );

      // study ON -> autoscroll DISABLED
      await runCmd(client, fcStudyId);
      await sleep(800);
      b = await btnEnabled(client, asId);
      console.log(`[B1] study ON: ${JSON.stringify(b)}`);
      assert(b.enabled === 0, `B1: study ON must DISABLE autoscroll, got ${JSON.stringify(b)}`);

      // study OFF again -> ENABLED again
      await runCmd(client, fcStudyId);
      await sleep(800);
      b = await btnEnabled(client, asId);
      console.log(`[B1] study OFF again: ${JSON.stringify(b)}`);
      assert(b.enabled === 1, `B1: study OFF must re-ENABLE autoscroll, got ${JSON.stringify(b)}`);

      // ---------- B2: flashcard rebar band height tracks wrapped rows ----------
      // wide frame first: single row
      await client.request(ControlCommand.TestResizeFrame, [1400, 800]);
      await sleep(1000);
      let wide = await fcInfo(client);
      console.log(`[B2] wide: ${JSON.stringify(wide)}`);
      assert(wide.ok === 1 && wide.fcOn === 1, `B2: flashcard rebar must exist and be on: ${JSON.stringify(wide)}`);
      for (let i = 0; i < 10 && wide.rows > 1; i++) {
        await client.request(ControlCommand.TestResizeFrame, [1600, 800]);
        await sleep(600);
        wide = await fcInfo(client);
      }
      console.log(`[B2] wide (1 row expected): ${JSON.stringify(wide)}`);
      assert(wide.rows === 1, `B2 setup: toolbar should be single-row at wide width, got rows=${wide.rows}`);
      // measured height of ONE row at wide (rebar client = visible band) — the
      // per-row unit for the wrap asserts
      const perRow = wide.rebarClientDy;
      const bandCyWide = wide.bandCy;

      // narrow the frame until the toolbar wraps
      await client.request(ControlCommand.TestResizeFrame, [380, 800]);
      let narrow = wide;
      for (let i = 0; i < 20; i++) {
        await sleep(300);
        narrow = await fcInfo(client);
        if (narrow.rows >= 2) {
          break;
        }
      }
      console.log(`[B2] narrow: ${JSON.stringify(narrow)}`);
      assert(narrow.rows >= 2, `B2 setup: toolbar should wrap to >=2 rows at 380px, got rows=${narrow.rows}`);
      // let any scheduled relayout settle
      await sleep(800);
      narrow = await fcInfo(client);
      console.log(`[B2] narrow (settled): ${JSON.stringify(narrow)}`);

      const needH = narrow.rows * perRow;
      assert(
        narrow.bandCy >= needH - 8,
        `B2: band cyChild must track wrapped rows: bandCy=${narrow.bandCy} rows=${narrow.rows} perRow=${perRow} ` +
          `(need >= ${needH - 8}; wide bandCy was ${bandCyWide})`,
      );
      assert(
        narrow.rebarClientDy >= needH - 8,
        `B2: rebar client height must grow with the wrapped rows (band visible, not clipped): ` +
          `rebarClientDy=${narrow.rebarClientDy} rows=${narrow.rows} perRow=${perRow} (need >= ${needH - 8})`,
      );
      assert(
        narrow.rebarWinDy >= narrow.rebarClientDy - 1,
        `B2: rebar window must not be smaller than its client area: rebarWinDy=${narrow.rebarWinDy} rebarClientDy=${narrow.rebarClientDy}`,
      );
      assert(
        narrow.tbWinDy >= narrow.bandCy - 1,
        `B2: toolbar window must not be clipped below the band: tbWinDy=${narrow.tbWinDy} bandCy=${narrow.bandCy}`,
      );

      // back to wide: band shrinks again (no stuck tall band)
      await client.request(ControlCommand.TestResizeFrame, [1400, 800]);
      await sleep(1000);
      const backWide = await fcInfo(client);
      console.log(`[B2] back to wide: ${JSON.stringify(backWide)}`);
      assert(backWide.rows === 1, `B2: toolbar back to 1 row at wide width, got rows=${backWide.rows}`);
      assert(
        Math.abs(backWide.rebarClientDy - perRow) <= 4,
        `B2: rebar back to single-row height at wide width: ${backWide.rebarClientDy} vs ${perRow}`,
      );

      // leave study/flashcard off again -> autoscroll enabled
      await runCmd(client, fcToggleId);
      await sleep(800);
      b = await btnEnabled(client, asId);
      console.log(`[B1] flashcard OFF: ${JSON.stringify(b)}`);
      assert(b.enabled === 1, `B1: flashcard OFF -> autoscroll ENABLED, got ${JSON.stringify(b)}`);

      console.log("✅ ad-hoc-fc-toolbar: B1 + B2 pass");
    },
    [pdf],
    { allowedExitCodes: [5] },
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}
