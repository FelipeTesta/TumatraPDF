// Autoroller probe (fail-before / pass-after) — viewport-anchored continuation + position model.
// Drives the test-only control hook TestAutorollerState = 121:
//   no arg / 0 -> read state+geometry; 1 -> switch to Autoroller mode AND start; 2 -> stop.
// Geometry asserted numerically (no screenshots): the continuation's draw rect is anchored at the
// viewport's top (posY) and clipped above the line minus the offset; after a cycle the position
// advanced by one viewport height and the line is back at the top.
// NOT registered in tests/manifest.ts — runs only via `bun tests/ad-hoc-autoroller.ts`.
import { join } from "node:path";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp, type LaunchedApp } from "./harness/app.ts";
import { expect, expectEventually } from "./harness/expect.ts";
import { ROOT, cmdId, runStandalone } from "./util.ts";

// local sleep (NOT exported from tests/util.ts — it lives in tests/winapi.ts)
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

const PDF = join(ROOT, "ext", "a-zlib", "zlib.3.pdf"); // multi-page PDF, continuous layout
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

export async function testit(): Promise<void> {
  if ((ControlCommand as unknown as Record<string, unknown>).TestAutorollerState === undefined) {
    throw new Error(
      "FAIL-BEFORE: the Autoroller control hook TestAutorollerState is missing (base code has no Autoroller)",
    );
  }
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
    const restart = parseState(await app.cmd(ControlCommand.TestAutorollerState, [1]));
    expect(
      !!restart && restart.mode === 1 && restart.active === 1 && restart.label === "Autoroller",
      "restart after switch-back: " + JSON.stringify(restart),
    );

    // 1c. TIMER SLOT: the timer controls live in their own slot, NOT over the Autoscroll button
    const t = await readState(app);
    expect(t.slotRect.dx > 0 && t.asRect.dx > 0, "toolbar rects missing: " + JSON.stringify(t));
    expect(
      !intersects(t.slotRect, t.asRect),
      `timer slot overlaps the Autoscroll button: slot=${JSON.stringify(t.slotRect)} as=${JSON.stringify(t.asRect)}`,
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
        return st.lineY > vpDy / 4 && st.lineY < vpDy / 2 ? st : null;
      },
      { timeoutMs: 30000, intervalMs: 100, label: "line at 1/4 viewport" },
    );
    expect(g.contTop === g.posY, `continuation not anchored at viewport top: contTop=${g.contTop} posY=${g.posY}`);
    expect(
      Math.abs(g.contBottom - (g.posY + g.lineY - OFFSET)) <= 1,
      `continuation bottom != line - offset: contBottom=${g.contBottom} posY=${g.posY} lineY=${g.lineY}`,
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
        if (st.active === 0) throw new Error("roller stopped before cycling: " + JSON.stringify(st));
        return null;
      },
      { timeoutMs: 60000, intervalMs: 250, label: "autoroller cycle" },
    );
    expect(
      cyc.posY - posBefore >= vpDy - 2,
      `position did not advance one viewport: posY ${posBefore} -> ${cyc.posY} (vpDy=${vpDy})`,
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
