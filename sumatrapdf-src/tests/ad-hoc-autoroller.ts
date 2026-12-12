// Autoroller probe (fail-before / pass-after).
// Drives the test-only control hook TestAutorollerState = 121:
//   no arg / 0 -> read state; 1 -> switch to Autoroller mode AND start; 2 -> stop.
// NOT registered in tests/manifest.ts — runs only via `bun tests/ad-hoc-autoroller.ts`.
import { join } from "node:path";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp, type LaunchedApp } from "./harness/app.ts";
import { expect, expectEventually } from "./harness/expect.ts";
import { ROOT, cmdId, runStandalone } from "./util.ts";

// local sleep (NOT exported from tests/util.ts — it lives in tests/winapi.ts)
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

const PDF = join(ROOT, "ext", "a-zlib", "zlib.3.pdf"); // multi-page PDF

interface AutorollerState {
  ok: number;
  mode: number;
  active: number;
  lineY: number;
  lineSpeed: number;
  cycleCount: number;
  contPage: number;
  eta: number;
}

function parseState(res: unknown): AutorollerState | null {
  if (!Array.isArray(res) || res.length < 7) return null;
  return {
    ok: Number(res[0]),
    mode: Number(res[1]),
    active: Number(res[2]),
    lineY: Number(res[3]),
    lineSpeed: Number(res[4]),
    cycleCount: Number(res[5]),
    contPage: Number(res[6]),
    eta: res.length > 7 ? Number(res[7]) : 0,
  };
}

async function readState(app: LaunchedApp): Promise<AutorollerState> {
  const st = parseState(await app.cmd(ControlCommand.TestAutorollerState, []));
  if (!st)
    throw new Error(
      "TestAutorollerState bad response: " + JSON.stringify(await app.cmd(ControlCommand.TestAutorollerState, [])),
    );
  return st;
}

// recursively collect readSec (field 1) from session-stat rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
function collectReadSecs(node: unknown, out: number[]): void {
  if (Array.isArray(node)) {
    if (node.length === 6 && typeof node[1] === "number") out.push(node[1]);
    for (const v of node) collectReadSecs(v, out);
  }
}

export async function testit(): Promise<void> {
  if ((ControlCommand as unknown as Record<string, unknown>).TestAutorollerState === undefined) {
    throw new Error(
      "FAIL-BEFORE: the Autoroller control hook TestAutorollerState is missing (base code has no Autoroller)",
    );
  }
  const app = await launchApp({ args: [PDF], isolate: true });
  try {
    await app.cmd(ControlCommand.SetWindowSize, [1200, 900]); // big viewport keeps the ETA > 1 min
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

    // 2. line Y advances between two reads with a real time delta; ETA plausible
    const a = await readState(app);
    await sleep(700);
    const b = await readState(app);
    expect(b.active === 1 && b.lineY > a.lineY, `line did not advance (${a.lineY} -> ${b.lineY}, active=${b.active})`);
    expect(b.contPage >= 1, "continuation page not set: " + b.contPage);
    const etaA = a.eta;
    const etaB = b.eta;
    expect(etaA >= 1 && etaB >= 1, `ETA implausible: ${etaA}, ${etaB}`);
    expect(!(etaA === 1 && etaB === 1), `ETA stuck at 1 min (${etaA}, ${etaB})`);
    expect(etaB <= etaA, `ETA increased (${etaA} -> ${etaB})`);

    // 3. F8 (CmdAutoScrollSpeedUp via cmdId, dispatched through TestRunCommand) must make the
    // line advance FASTER — assert the BEHAVIOR (lineY delta over equal windows), not a reported field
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

    // 4. more speed so a full cycle is reachable inside the bound, then wait for cycleCount >= 1
    for (let i = 0; i < 20; i++) await app.cmd(ControlCommand.TestRunCommand, [speedUp]);
    const cyc = await expectEventually(
      async () => {
        const st = await readState(app);
        if (st.active === 0) throw new Error("roller stopped before cycling: " + JSON.stringify(st));
        return st.cycleCount >= 1 ? st : null;
      },
      { timeoutMs: 60000, intervalMs: 250, label: "autoroller cycle" },
    );
    expect(cyc.contPage >= 2, "continuation page did not advance after cycle: " + cyc.contPage);

    // 4. stop via the hook (action 2) -> active=0, mode=0
    const stopped = parseState(await app.cmd(ControlCommand.TestAutorollerState, [2]));
    expect(
      !!stopped && stopped.active === 0 && stopped.mode === 0,
      "autoroller did not stop: " + JSON.stringify(stopped),
    );

    // 5. reading time credited to the profile (readSec >= 1 after flush-on-stop)
    const stats = await app.cmd(ControlCommand.TestSessionStatsDump, []);
    const secs: number[] = [];
    collectReadSecs(stats, secs);
    expect(
      secs.some((s) => s >= 1),
      "no reading time credited in session stats: " + JSON.stringify(stats),
    );

    console.log(
      `[autoroller-probe] line ${a.lineY} -> ${b.lineY}, speed ${b.lineSpeed} -> ${speedAfter}, cycle=${cyc.cycleCount}, contPage=${cyc.contPage}, eta ${etaA} -> ${etaB}, readSec=${JSON.stringify(secs)}`,
    );
  } finally {
    await app.close();
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
