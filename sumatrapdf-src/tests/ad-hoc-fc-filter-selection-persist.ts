// Ad-hoc: the flashcard Filter dialog must KEEP the user's per-document selection
// across close+reopen (leg A), have an Apply button that applies and closes (leg B),
// persist the selection + Session-study switch across an app restart (leg C), and
// render with the Apply button in light and dark theme (leg D screenshots).
// FAILS on old code: leg A reopen shows selectedCount=2 (the open path wipes the
// selection, FlashcardToolbar.cpp:3065-3070), leg B finds hasApplyButton=0 / no
// applyRect, leg C finds no persisted SessionDocSelection pref.
// Run:  bun tests/ad-hoc-fc-filter-selection-persist.ts [--no-build]
import { ControlCommand, ControlClient, uniquePipeName, withControlledSumatra } from "../cmd/control.ts";
import { EXE, runStandalone, cmdId, tmpPath } from "./util.ts";
import { captureWindowToPng, enumWindows, getClassName, postMessage, VK_ESCAPE, WM_KEYDOWN } from "./winapi.ts";
import { spawn, type ChildProcess } from "node:child_process";
import * as fs from "node:fs";
import * as path from "node:path";

const WM_LBUTTONDOWN = 0x0201;
const WM_LBUTTONUP = 0x0202;
const DLG_CLASS = "TUMATRA_FLASHCARD_FILTER";

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}
function assert(cond: boolean, msg: string): void {
  if (!cond) throw new Error(`ASSERT: ${msg}`);
}
function stateMap(lines: string[]): Map<string, string> {
  const m = new Map<string, string>();
  for (const l of lines) {
    const i = l.indexOf("=");
    if (i > 0) m.set(l.slice(0, i), l.slice(i + 1));
  }
  return m;
}
async function waitPage(client: ControlClient): Promise<void> {
  for (let i = 0; i < 60; i++) {
    const r = await client.request(ControlCommand.TestGetPageNo);
    if ((r[0] as number) > 0) return;
    await sleep(500);
  }
  throw new Error("ASSERT: app never reached page > 0");
}
async function getState(client: ControlClient): Promise<Map<string, string>> {
  for (let i = 0; i < 50; i++) {
    const r = await client.request(ControlCommand.TestFlashcardFilterGetState, []);
    const lines = r[0] as unknown as string[];
    const m = stateMap(lines);
    if (m.has("docCount")) return m;
    await sleep(200);
  }
  throw new Error("ASSERT: no dialog state (dialog not open)");
}
async function openDialog(client: ControlClient): Promise<Map<string, string>> {
  const r = await client.request(ControlCommand.TestFlashcardFilterOpen, []);
  assert(r[0] === 0, `TestFlashcardFilterOpen failed: ${JSON.stringify(r)}`);
  return await getState(client);
}
function findDialogHwnd(): number | null {
  let found: number | null = null;
  enumWindows((h) => {
    if (getClassName(h) === DLG_CLASS) {
      found = h;
      return false;
    }
    return true;
  });
  return found;
}
async function closeDialog(): Promise<void> {
  for (let i = 0; i < 50; i++) {
    const h = findDialogHwnd();
    if (!h) return;
    postMessage(h, WM_KEYDOWN, VK_ESCAPE, 0);
    await sleep(200);
  }
  throw new Error("ASSERT: dialog did not close on ESC");
}
async function waitDialogGone(): Promise<void> {
  for (let i = 0; i < 25; i++) {
    if (!findDialogHwnd()) return;
    await sleep(200);
  }
  throw new Error("ASSERT: dialog still open after Apply click");
}
function selectedPaths(m: Map<string, string>): string[] {
  const s = m.get("selected") ?? "";
  return s.length > 0 ? s.split(";") : [];
}

// Spawn WITHOUT -for-testing (so settings are saved on Quit) against an isolated
// app dir, with a control pipe. Returns { client, proc, pipe, appdata }.
// Uses -appdata <dir> (the app resolves its settings dir from this flag, NOT from
// the APPDATA/LOCALAPPDATA env vars - those are ignored by SHGetKnownFolderPath).
// every spawned app is tracked and killed when the probe exits (an assert throw must
// not leave the app alive: the next run would be forwarded to it as a second instance
// and its control pipe would never appear)
const spawnedProcs: ChildProcess[] = [];
process.on("exit", () => {
  for (const p of spawnedProcs) {
    try {
      p.kill();
    } catch {
      /* already gone */
    }
  }
});

async function spawnIsolated(
  pdfs: string[],
  appdata: string,
  seedSettings?: string,
): Promise<{
  client: ControlClient;
  proc: ChildProcess;
  pipe: string;
  appdata: string;
}> {
  fs.mkdirSync(appdata, { recursive: true });
  if (seedSettings) {
    fs.writeFileSync(path.join(appdata, "TumatraPDF-settings.txt"), seedSettings);
  }
  const pipe = uniquePipeName("fc-persist");
  const proc = spawn(EXE, ["-appdata", appdata, "-dbg-control", pipe, ...pdfs], {
    stdio: "ignore",
  });
  spawnedProcs.push(proc);
  let client: ControlClient | null = null;
  for (let i = 0; i < 40 && !client; i++) {
    try {
      // a loaded machine can make the app slow to create its pipe: be generous
      client = await ControlClient.connect(pipe, 20000);
    } catch {
      await sleep(500);
    }
  }
  if (!client) {
    throw new Error(
      "ASSERT: could not connect to control pipe of isolated spawn. NOTE: this spawn has NO " +
        "-for-testing (the settings must be saved on Quit), so another running SumatraPDF " +
        "instance absorbs it (the launch is forwarded to it and exits) - close every " +
        "TumatraPDF window and run the probe again",
    );
  }
  return { client, proc, pipe, appdata };
}
function findFileWith(dir: string, needle: string): string | null {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, e.name);
    if (e.isDirectory()) {
      const r = findFileWith(p, needle);
      if (r) return r;
    } else {
      try {
        if (fs.readFileSync(p, "utf8").includes(needle)) return p;
      } catch {
        /* binary */
      }
    }
  }
  return null;
}
async function quitAndWait(proc: ChildProcess, client: ControlClient): Promise<void> {
  try {
    await client.request(ControlCommand.Quit, []);
  } catch {
    /* may already be gone */
  }
  await Promise.race([new Promise((r) => proc.on("exit", r)), sleep(15000)]);
  // The instance ID of a launch is hash(exe path | app-data dir) (SumatraStartup.cpp:583),
  // so a second launch with the SAME app-data dir would be absorbed by the first one
  // (the file open is forwarded to it and the new process exits -> no control pipe).
  // Leg C reuses the same dir on purpose (the settings must survive the restart), so
  // the first instance MUST be gone before the next launch: kill it if it lingers.
  if (proc.exitCode === null && proc.signalCode === null) {
    try {
      proc.kill();
    } catch {
      /* already gone */
    }
    await Promise.race([new Promise((r) => proc.on("exit", r)), sleep(5000)]);
  }
}

export async function testit(): Promise<void> {
  const fixturePdf = path.resolve(path.join("ext", "a-zlib", "zlib.3.pdf"));
  if (!fs.existsSync(fixturePdf)) throw new Error(`Fixture not found: ${fixturePdf}`);
  const pdf1 = tmpPath(`fc-persist-1-${process.pid}.pdf`);
  const pdf2 = tmpPath(`fc-persist-2-${process.pid}.pdf`);
  fs.copyFileSync(fixturePdf, pdf1);
  fs.copyFileSync(fixturePdf, pdf2);

  // ---- legs A + B (+ light screenshot): dialog close/reopen keeps the selection,
  //      Apply button applies and closes ----
  await withControlledSumatra(
    EXE,
    async (client) => {
      await waitPage(client);
      await sleep(1000);
      await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardToggle")]);
      await sleep(800);
      await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardStudy")]);
      await sleep(800);

      let st = await openDialog(client);
      console.log("open:", [...st.entries()].map(([k, v]) => `${k}=${v}`).join(" | "));
      assert(st.get("docCount") === "2", `expected docCount=2, got ${st.get("docCount")}`);
      assert(st.get("selectedCount") === "2", `expected selectedCount=2 on first open, got ${st.get("selectedCount")}`);

      // uncheck doc #2 (pdf2)
      const t = await client.request(ControlCommand.TestFlashcardFilterToggleDoc, [1]);
      assert(t[0] === 1, `TestFlashcardFilterToggleDoc(1) failed: ${JSON.stringify(t)}`);
      await sleep(300);
      st = await getState(client);
      const sel = selectedPaths(st);
      assert(st.get("selectedCount") === "1", `after uncheck expected selectedCount=1, got ${st.get("selectedCount")}`);
      assert(sel.includes(pdf1) && !sel.includes(pdf2), `selected must be [pdf1] only, got ${JSON.stringify(sel)}`);
      console.log("after uncheck doc2:", [...st.entries()].map(([k, v]) => `${k}=${v}`).join(" | "));

      // LEG A: close + reopen must restore the selection (old code: all checked again)
      await closeDialog();
      st = await openDialog(client);
      const selA = selectedPaths(st);
      console.log("reopen:", [...st.entries()].map(([k, v]) => `${k}=${v}`).join(" | "));
      assert(
        st.get("selectedCount") === "1",
        `LEG A FAIL: after reopen expected selectedCount=1, got ${st.get("selectedCount")}`,
      );
      assert(
        selA.includes(pdf1) && !selA.includes(pdf2),
        `LEG A FAIL: selected after reopen must exclude pdf2, got ${JSON.stringify(selA)}`,
      );

      // LEG B: Apply button applies and closes the dialog
      const applyRect = st.get("applyRect");
      assert(
        !!applyRect,
        `LEG B FAIL: no applyRect= in state (old code has no Apply button); hasApplyButton=${st.get("hasApplyButton")}`,
      );
      assert(st.get("hasApplyButton") === "1", `LEG B FAIL: hasApplyButton=${st.get("hasApplyButton")}`);
      const [l, t2, r, b] = applyRect!.split(",").map(Number);
      const cx = Math.floor((l + r) / 2);
      const cy = Math.floor((t2 + b) / 2);
      const lparam = ((cy & 0xffff) << 16) | (cx & 0xffff);
      const h = findDialogHwnd();
      assert(!!h, "LEG B FAIL: dialog hwnd not found");
      console.log(`applyRect=${applyRect} click at (${cx},${cy}) hwnd=${h}`);
      postMessage(h!, WM_LBUTTONDOWN, 0, lparam);
      postMessage(h!, WM_LBUTTONUP, 0, lparam);
      await sleep(1500);
      if (findDialogHwnd()) {
        // posted mouse coords can arrive DPI-virtualized (x1.25) in the target:
        // retry with the client coords scaled down by 1/1.25
        const vx = Math.floor(cx / 1.25);
        const vy = Math.floor(cy / 1.25);
        const lparamV = ((vy & 0xffff) << 16) | (vx & 0xffff);
        console.log(`retry Apply click at virtual (${vx},${vy})`);
        postMessage(h!, WM_LBUTTONDOWN, 0, lparamV);
        postMessage(h!, WM_LBUTTONUP, 0, lparamV);
      }
      await waitDialogGone(); // Apply must close the window
      // reopen: applied state must still be the uncheck (selection kept)
      st = await openDialog(client);
      const selB = selectedPaths(st);
      assert(
        st.get("selectedCount") === "1" && selB.includes(pdf1) && !selB.includes(pdf2),
        `LEG B FAIL: after Apply+reopen selected must still exclude pdf2, got ${JSON.stringify(selB)}`,
      );
      console.log("after apply+reopen:", [...st.entries()].map(([k, v]) => `${k}=${v}`).join(" | "));

      // screenshot of the dialog WITH the Apply button (the theme is the system's -
      // leg D captures the explicit Light and Dark themes)
      const h2 = findDialogHwnd();
      assert(!!h2, "dialog hwnd not found for screenshot");
      const defaultPng = tmpPath(`fc-filter-apply-default-${process.pid}.png`);
      captureWindowToPng(h2!, defaultPng);
      console.log(`default screenshot: ${defaultPng} applyRect=${st.get("applyRect")} label="Apply"`);

      try {
        await client.request(ControlCommand.TestRunCommand, [cmdId("CmdDiscardChanges")]);
        await sleep(500);
      } catch {
        /* optional */
      }
      await closeDialog();
      console.log("✅ legs A+B (+light shot): pass");
    },
    [pdf1, pdf2],
    // the app can be slow to create its control pipe on a loaded machine (the default
    // 10s connect timeout is too tight when a build runs in parallel)
    { connectTimeoutMs: 30000 },
  );

  // ---- leg C: selection + switch survive an app restart (no -for-testing so the
  //      app saves settings on Quit; isolated APPDATA) ----
  const appdata = tmpPath(`fc-persist-appdata-${process.pid}`);
  {
    // seed RestoreSession=false: with the default (true) the app restores the saved
    // session on start, which replaces the 2 command-line PDFs with the saved session
    // (1 doc) and hides the restart check
    const { client, proc } = await spawnIsolated([pdf1, pdf2], appdata, "RestoreSession = false\r\n");
    await waitPage(client);
    await sleep(800);
    await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardToggle")]);
    await sleep(500);
    await client.request(ControlCommand.TestRunCommand, [cmdId("CmdFlashcardStudy")]);
    await sleep(500);
    let st = await openDialog(client);
    assert(st.get("docCount") === "2", `leg C run1: docCount=${st.get("docCount")}`);
    await client.request(ControlCommand.TestFlashcardFilterToggleDoc, [1]);
    await sleep(300);
    st = await getState(client);
    assert(st.get("selectedCount") === "1", `leg C run1: selectedCount=${st.get("selectedCount")}`);
    await closeDialog();
    await quitAndWait(proc, client);
    let settingsFile: string | null = null;
    for (const root of [appdata, appdata + "-local"]) {
      settingsFile = findFileWith(root, "SessionDocSelection");
      if (settingsFile) break;
    }
    assert(
      !!settingsFile,
      `LEG C FAIL: no settings file with SessionDocSelection under ${appdata} or ${appdata}-local`,
    );
    const content = fs.readFileSync(settingsFile!, "utf8");
    // scope the check to the SessionDocSelection line: the rest of the settings file
    // legitimately lists both PDFs (the session / recently-opened files)
    const selLine =
      content.split(/\r?\n/).find((l) => l.trimStart().startsWith("SessionDocSelection")) ?? "";
    assert(
      selLine.includes(pdf1) && !selLine.includes(pdf2),
      `LEG C FAIL: persisted SessionDocSelection must contain pdf1 and not pdf2; file ${settingsFile}: ${selLine}`,
    );
    console.log(
      `leg C run1: persisted in ${settingsFile}: ${content
        .split("\n")
        .filter((l) => l.includes("SessionDocSelection") || l.includes("CrossDocSession"))
        .join(" | ")}`,
    );
  }
  {
    const { client, proc } = await spawnIsolated([pdf1, pdf2], appdata);
    await waitPage(client);
    await sleep(800);
    const st = await openDialog(client); // restored from prefs at window init
    const selC = selectedPaths(st);
    console.log("leg C run2 (after restart):", [...st.entries()].map(([k, v]) => `${k}=${v}`).join(" | "));
    assert(
      st.get("selectedCount") === "1",
      `LEG C FAIL: after restart expected selectedCount=1, got ${st.get("selectedCount")}`,
    );
    assert(
      selC.includes(pdf1) && !selC.includes(pdf2),
      `LEG C FAIL: after restart selected must exclude pdf2, got ${JSON.stringify(selC)}`,
    );
    await closeDialog();
    await quitAndWait(proc, client);
    console.log("✅ leg C (restart persistence): pass");
  }

  // ---- leg D (theme shots): the same dialog with the theme seeded in the isolated
  //      appdata - ONE capture per theme (the app otherwise follows the system theme,
  //      so on a dark Windows both captures would come out dark) ----
  for (const theme of ["Light", "Dark"]) {
    const themedAppdata = tmpPath(`fc-persist-${theme.toLowerCase()}-${process.pid}`);
    const seed = `Theme = ${theme}\r\n`;
    const { client, proc } = await spawnIsolated([pdf1, pdf2], themedAppdata, seed);
    await waitPage(client);
    await sleep(800);
    const st = await openDialog(client);
    const h = findDialogHwnd();
    assert(!!h, `${theme} run: dialog hwnd not found`);
    assert(st.get("hasApplyButton") === "1", `${theme} run: hasApplyButton=${st.get("hasApplyButton")}`);
    const png = tmpPath(`fc-filter-apply-${theme.toLowerCase()}-${process.pid}.png`);
    captureWindowToPng(h!, png);
    console.log(
      `${theme.toLowerCase()} screenshot: ${png} applyRect=${st.get("applyRect")} hasApplyButton=${st.get(
        "hasApplyButton",
      )} label="Apply"`,
    );
    await closeDialog();
    await quitAndWait(proc, client);
    console.log(`✅ leg D (${theme.toLowerCase()} shot): pass`);
  }

  console.log("✅ ad-hoc-fc-filter-selection-persist: all legs pass");
}

if (import.meta.main) {
  await runStandalone(testit);
}
