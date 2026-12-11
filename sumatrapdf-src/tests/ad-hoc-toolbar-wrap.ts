// T1 probe: main-toolbar wrap/stack point for the Contrast button.
// Launches TumatraPDF, resizes the frame to several client widths, and reports
// which ROW each main-toolbar button lands in (derived from TB_GETITEMRECT top).
// The report groups buttons by row so we can see exactly where the break lands
// relative to the Autoscroll trio / Contrast / Invert visual group.
//
// Usage: bun tests/ad-hoc-toolbar-wrap.ts   (builds + runs)
// The probe THROWS when any group is split/orphaned (fail-before evidence).
//
// Buttons tracked:
//   CmdAutoScrollToggle (Autoscroll), CmdAutoScrollSpeedDown (-),
//   CmdAutoScrollSpeedUp (+), CmdContrastToggle (Contrast),
//   CmdContrastDecrease (-), CmdContrastIncrease (+), CmdInvertColors (Invert)
//
// DESIGN (the desired grouping, per the T1 report):
//   the Autoscroll speed trio + Contrast + Invert are ONE visual group, so the
//   wrap must happen at a GROUP boundary — never splitting the autoscroll trio
//   and never orphaning a single button.
//
// Dump format (see ToolbarButtonsResultTemp in src/Toolbar.cpp):
//   idx=%d cmd=%d ... rect=%d,%d,%d,%d ... text=%s   (rect = left,top,right,bottom)
import { ControlCommand, withControlledSumatra } from "../cmd/control";
import { join } from "node:path";
import { EXE, ROOT, cmdId, runStandalone } from "./util";
import { sleep } from "./winapi";

const WIDTHS = [1400, 900, 700, 500, 380];
const HEIGHT = 900;
const SETTINGS = `UiLanguage = en
CheckForUpdates = false
RestoreSession = false
RememberOpenedFiles = false
`;

type Button = { idx: number; cmd: number; top: number; left: number; right: number; bottom: number; text: string };

function parseButtonLine(line: string): Button | null {
  const ti = line.indexOf(" text=");
  const head = ti >= 0 ? line.slice(0, ti) : line;
  const text = ti >= 0 ? line.slice(ti + " text=".length) : "";
  const f = new Map<string, string>();
  for (const tok of head.split(" ")) {
    const i = tok.indexOf("=");
    if (i > 0) {
      f.set(tok.slice(0, i), tok.slice(i + 1));
    }
  }
  if (!f.has("idx") || !f.has("cmd") || !f.has("rect")) {
    return null;
  }
  const rect = (f.get("rect") ?? "").split(",").map(Number);
  if (rect.some((v) => !Number.isFinite(v))) {
    return null;
  }
  return {
    idx: +(f.get("idx") ?? 0),
    cmd: +(f.get("cmd") ?? 0),
    top: rect[1],
    left: rect[0],
    right: rect[2],
    bottom: rect[3],
    text,
  };
}

function parse(dump: string): Button[] {
  const buttons: Button[] = [];
  for (const line of dump.split("\n")) {
    if (line.startsWith("idx=")) {
      const b = parseButtonLine(line);
      if (b) {
        buttons.push(b);
      }
    }
  }
  return buttons;
}

// Assign row indices: cluster buttons (in idx order) by their rect `top`.
// comctl keeps every button on one row at the same top; separator buttons
// (cmd==0) report a bogus top=0 and are skipped so they don't break clustering.
function assignRows(buttons: Button[]): Map<number, number> {
  const rowOf = new Map<number, number>();
  let row = 0;
  let prevTop = -1;
  for (const b of buttons) {
    if (b.cmd === 0) {
      continue; // separator: bogus top=0, not part of any visual group
    }
    if (prevTop < 0 || Math.abs(b.top - prevTop) > 6) {
      row++;
      prevTop = b.top;
    }
    rowOf.set(b.idx, row);
  }
  return rowOf;
}

// Poll the dump until the row signature is stable. The debounced rewrap timer
// fires ~200 ms after a resize, so we wait past it before comparing two
// dumps spaced 200 ms apart.
async function dumpStable(client: { request: (cmd: number, args: unknown[]) => Promise<unknown[]> }): Promise<string> {
  const deadline = Date.now() + 10000;
  let prev = "";
  let dump = "";
  // initial settle past the 200 ms rewrap debounce timer
  await sleep(350);
  for (;;) {
    const res = await client.request(ControlCommand.TestToolbarButtons, []);
    dump = String(res[1] ?? "");
    const sig = dump
      .split("\n")
      .filter((l) => l.startsWith("idx="))
      .map((l) => {
        const m = /rect=(\d+),(\d+)/.exec(l);
        return m ? `${m[1]},${m[2]}` : "";
      })
      .join("|");
    if (sig === prev || Date.now() > deadline) {
      return dump;
    }
    prev = sig;
    await sleep(200);
  }
}

const NAMES: Record<number, string> = {
  [cmdId("CmdAutoScrollToggle")]: "Autoscroll",
  [cmdId("CmdAutoScrollSpeedDown")]: "Autoscroll-",
  [cmdId("CmdAutoScrollSpeedUp")]: "Autoscroll+",
  [cmdId("CmdContrastToggle")]: "Contrast",
  [cmdId("CmdContrastDecrease")]: "Contrast-",
  [cmdId("CmdContrastIncrease")]: "Contrast+",
  [cmdId("CmdInvertColors")]: "Invert",
  [cmdId("CmdViewportCropToggle")]: "Scan Mode",
  [cmdId("CmdViewportCropV2Toggle")]: "Two Columns",
  [cmdId("CmdMarginTrimToggle")]: "Trim",
  [cmdId("CmdTrimConfig")]: "Trim Config",
  [cmdId("CmdPageHoldToggle")]: "Hold",
  [cmdId("CmdFlashcardToggle")]: "Flashcard",
  [cmdId("CmdArchToolsToggle")]: "Arch Tools",
  [cmdId("CmdEditToolsToggle")]: "Edit",
};
const GROUP_CMDS = Object.keys(NAMES).map(Number);

export async function testit(): Promise<void> {
  const pdf = join(ROOT, "ext", "a-zlib", "zlib.3.pdf");
  const failures: string[] = [];
  const reportLines: string[] = [];
  // widths where the standalone Flashcard and Arch Tools share a row (check (f))
  const standaloneSameRow: number[] = [];

  const res = await withControlledSumatra(EXE, async (client) => {
    for (const w of WIDTHS) {
      await client.request(ControlCommand.SetWindowSize, [w, HEIGHT]);
      const dump = await dumpStable(client);
      const buttons = parse(dump);
      const rowOf = assignRows(buttons);
      const byCmd = new Map<number, Button>();
      for (const b of buttons) {
        byCmd.set(b.cmd, b);
      }

      reportLines.push(`\n=== width=${w} ===`);
      const rows: Map<number, string[]> = new Map();
      for (const b of buttons) {
        const r = rowOf.get(b.idx);
        const tag = b.cmd === 0 ? "sep" : `row${r ?? 0}`;
        const list = rows.get(tag) ?? [];
        list.push(`${b.text || b.cmd}(${b.idx})@t${b.top}`);
        rows.set(tag, list);
      }
      for (const [tag, list] of rows) {
        reportLines.push(`  ${tag}: ${list.join(" ")}`);
      }

      // the tracked buttons on this width
      const tracked: string[] = [];
      for (const cmd of GROUP_CMDS) {
        const b = byCmd.get(cmd);
        const name = NAMES[cmd] ?? String(cmd);
        tracked.push(`${name}=r${rowOf.get(b?.idx ?? -1)} t${b?.top ?? -1}`);
      }
      reportLines.push(`  tracked: ${tracked.join("  ")}`);

      // group-integrity checks
      // (a) Autoscroll button stays with its speed −/+ trio (rides inside the widened button)
      const asButtons = GROUP_CMDS.filter((c) => c === cmdId("CmdAutoScrollToggle") || c === cmdId("CmdAutoScrollSpeedDown") || c === cmdId("CmdAutoScrollSpeedUp"));
      const asRows = asButtons.map((c) => rowOf.get(byCmd.get(c)!.idx));
      if (new Set(asRows).size > 1) {
        failures.push(`width=${w}: Autoscroll trio SPLIT across rows ${JSON.stringify(asRows)}`);
      }
      // (b) Contrast button stays with ITS OWN −/+ buttons (never split from them)
      const contrast = byCmd.get(cmdId("CmdContrastToggle"));
      const contrastDown = byCmd.get(cmdId("CmdContrastDecrease"));
      const contrastUp = byCmd.get(cmdId("CmdContrastIncrease"));
      const contrastGroup = [contrast, contrastDown, contrastUp].filter(Boolean);
      const contrastRows = contrastGroup.map((b) => rowOf.get(b!.idx));
      if (new Set(contrastRows).size > 1) {
        failures.push(`width=${w}: Contrast SPLIT from its −/+ across rows ${JSON.stringify(contrastRows)}`);
      }
      // (c) Contrast not orphaned: its row contains at least one of its −/+
      if (contrast) {
        const cr = rowOf.get(contrast.idx);
        let withMinus = false, withPlus = false;
        if (contrastDown && rowOf.get(contrastDown.idx) === cr) withMinus = true;
        if (contrastUp && rowOf.get(contrastUp.idx) === cr) withPlus = true;
        if (!withMinus || !withPlus) {
          failures.push(`width=${w}: Contrast ORPHANED from its −/+ on row ${cr} (withMinus=${withMinus} withPlus=${withPlus})`);
        }
      }
      // (d) Invert is a standalone group: not split (trivially true for a single button),
      //     and the wrap happens only BETWEEN groups — Autoscroll group boundary and
      //     Contrast group boundary are the only places a break may occur.
      const invert = byCmd.get(cmdId("CmdInvertColors"));
      if (contrast && invert && rowOf.get(contrast.idx) === rowOf.get(invert.idx)) {
        // Contrast and Invert sharing a row is OK only if Contrast is NOT split from its −/+.
        // The real check is (b) above; this is just informational.
      }
      // (e) Trim + Trim Config stay together (the only pair the user wants glued):
      //     ADJACENT in button order (Trim Config sits right of Trim) AND on the
      //     SAME row at every probed width (groupId 3 keeps them wrapping together).
      const trim = byCmd.get(cmdId("CmdMarginTrimToggle"));
      const trimConfig = byCmd.get(cmdId("CmdTrimConfig"));
      if (trim && trimConfig) {
        if (trimConfig.idx !== trim.idx + 1) {
          failures.push(`width=${w}: Trim Config NOT adjacent right of Trim (idx ${trim.idx} vs ${trimConfig.idx})`);
        }
        if (rowOf.get(trim.idx) !== rowOf.get(trimConfig.idx)) {
          failures.push(`width=${w}: Trim SPLIT from Trim Config across rows ${JSON.stringify([rowOf.get(trim.idx), rowOf.get(trimConfig.idx)])}`);
        }
      }
      // (f) standalone buttons are INDEPENDENT: they are NOT one block, so the
      //     pack must break BETWEEN them at some probed width. (Width-agnostic:
      //     on OLD code all standalones collapse onto one row at EVERY width;
      //     on FIXED code the break lands between Flashcard and Arch Tools.
      //     The exact width where it lands depends on the other buttons' widths —
      //     e.g. the Trim Config gear icon narrows its button — so we require the
      //     break at AT LEAST ONE width, not at a hard-coded one.)
      {
        const flashcard = byCmd.get(cmdId("CmdFlashcardToggle"));
        const archTools = byCmd.get(cmdId("CmdArchToolsToggle"));
        const fr = flashcard ? rowOf.get(flashcard.idx) : undefined;
        const ar = archTools ? rowOf.get(archTools.idx) : undefined;
        if (fr !== undefined && ar !== undefined && fr === ar) {
          standaloneSameRow.push(w);
        }
      }
    }
    return "";
  }, ["-for-testing", pdf]);

  // print the before/after table
  console.log(reportLines.join("\n"));

  // (f) fails only when Flashcard and Arch Tools share a row at EVERY probed width
  if (standaloneSameRow.length === WIDTHS.length) {
    failures.push(`standalone Flashcard and Arch Tools on the SAME row at ALL widths ${JSON.stringify(standaloneSameRow)} — they must be independent`);
  }

  if (failures.length > 0) {
    throw new Error("Contrast wrap defect present:\n" + failures.join("\n"));
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
