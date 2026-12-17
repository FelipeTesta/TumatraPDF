// Ad-hoc: the flashcard toolbar's FIRST label (item index 0) must show the
// card count "Cards: N/N/N | " on first open AND after every relayout — never
// "Ranking".
//
// Root cause (phase 1/2): EnforceToolbarTextButtonWidths used to write the
// leading-space pad text (and the pinned size) BY COMMAND (wParam = idCommand,
// no TBIF_BYINDEX). The FC toolbar has TWO id-0 buttons (Cards at index 0,
// Ranking at index 13), so the Ranking iteration's pad write landed on the
// Cards button (comctl first-match), painting "Ranking" over the count label
// on the first relayout after open. Fix: TBIF_BYINDEX + loop index in
// Toolbar.cpp + hardened dwMask in FlashcardToolbar.cpp.
//
// Reading item text: a cross-process SendMessage with a pointer lParam is
// unreliable here (ad-hoc-fc-ranking-format.ts TEST42 documents button reads
// returning 0 cross-process), so this probe marshals TBBUTTONINFOW through
// the app's OWN memory (OpenProcess + VirtualAllocEx + Write/ReadProcessMemory
// + TB_GETBUTTONINFOW with TBIF_BYINDEX|TBIF_TEXT). Fallback: pixel
// ink-width comparison against the GDI extent of "Ranking" (the count label
// is much wider). NEVER TB_GETITEMRECT on this toolbar (s36-ax layout trap).
import { ControlClient, ControlCommand, withControlledSumatra } from "../cmd/control";
import { EXE, runStandalone, cmdId, tmpPath } from "./util";
import * as fs from "node:fs";
import * as path from "node:path";

const FIXTURE_SRC = path.join(import.meta.dir, "..", "ext", "a-zlib", "zlib.3.pdf");
const FIXTURE_NAME = "fc-count-label.pdf";

// commctrl.h (verified against the installed SDK header):
// TBIF_TEXT = 0x2, TBIF_BYINDEX = 0x80000000, TB_GETBUTTONINFOW = WM_USER+63.
const TBIF_TEXT = 0x00000002;
const TBIF_BYINDEX = 0x80000000;
const TB_GETBUTTONINFOW = 0x043f;

// x64 TBBUTTONINFOW layout: cbSize@0, dwMask@4, idCommand@8, iImage@12,
// iBitmap@13, fsState@14, fsStyle@16, cx@20, pszText@24, cchText@32,
// lParam@40 — total 48. The read self-verifies (cbSize echo + idCommand
// check); on any mismatch it returns null and the pixel fallback takes over.
const TBI_SIZE = 48;
const OFF_CB_SIZE = 0;
const OFF_DWMASK = 4;
const OFF_IDCOMMAND = 8;
const OFF_PSZTEXT = 24;
const OFF_CCHTEXT = 32;
const REMOTE_TEXT_OFF = 256; // text buffer inside the remote allocation

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function assert(cond: boolean, msg: string): void {
  if (!cond) {
    throw new Error(`ASSERT: ${msg}`);
  }
}

async function runCmd(client: ControlClient, id: number): Promise<void> {
  const res = await client.request(ControlCommand.TestRunCommand, [id]);
  if (res[0] !== 1) {
    throw new Error(`TestRunCommand(${id}) failed: ${JSON.stringify(res)}`);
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

function findFrame(wa: any, titlePart: string): number {
  const tops: number[] = [];
  wa.enumWindows((h: number) => {
    tops.push(h);
    return true;
  });
  for (const h of tops) {
    if (wa.getClassName(h) === "SUMATRA_PDF_FRAME" && wa.getWindowTextFull(h).includes(titlePart)) {
      return h;
    }
  }
  return 0;
}

// BFS over all descendants (frame -> rebar -> toolbar), like TEST42.
function findAllToolbars(wa: any, frame: number): { hwnd: number; count: number }[] {
  const seen = new Set<number>([frame]);
  const out: { hwnd: number; count: number }[] = [];
  const queue: number[] = [frame];
  while (queue.length > 0) {
    const parent = queue.shift()!;
    const direct: number[] = [];
    wa.enumChildWindows(parent, (h: number) => {
      direct.push(h);
      return true;
    });
    for (const h of direct) {
      if (seen.has(h)) continue;
      seen.add(h);
      queue.push(h);
      if (wa.getClassName(h) === "ToolbarWindow32") {
        out.push({ hwnd: h, count: wa.toolbarButtonCount(h) });
      }
    }
  }
  return out;
}

// Reads button `index`'s text via TB_GETBUTTONINFOW with TBIF_BYINDEX|TBIF_TEXT,
// marshalled through the target process's memory. Returns null when the read
// is unavailable or the struct layout self-check fails (-> pixel fallback).
async function readItemText(tb: number, pid: number, index: number): Promise<{ text: string; idCmd: number } | null> {
  const ffi = await import("bun:ffi");
  const k32 = ffi.dlopen("kernel32", {
    OpenProcess: { args: [ffi.FFIType.u32, ffi.FFIType.i32, ffi.FFIType.u32], returns: ffi.FFIType.u64 },
    VirtualAllocEx: { args: [ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u32, ffi.FFIType.u32], returns: ffi.FFIType.u64 },
    WriteProcessMemory: { args: [ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u64], returns: ffi.FFIType.i32 },
    ReadProcessMemory: { args: [ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.u64], returns: ffi.FFIType.i32 },
    CloseHandle: { args: [ffi.FFIType.u64], returns: ffi.FFIType.i32 },
  });
  const u32 = ffi.dlopen("user32", {
    SendMessageW: { args: [ffi.FFIType.u64, ffi.FFIType.u32, ffi.FFIType.u64, ffi.FFIType.i64], returns: ffi.FFIType.i64 },
  });
  // PROCESS_VM_OPERATION|PROCESS_VM_READ|PROCESS_VM_WRITE|PROCESS_QUERY_INFORMATION
  const hProc = k32.symbols.OpenProcess(0x0438, 0, pid);
  if (!hProc) return null;
  try {
    const remote = k32.symbols.VirtualAllocEx(hProc, BigInt(0), BigInt(512), 0x3000, 0x04); // MEM_COMMIT|MEM_RESERVE, PAGE_READWRITE
    if (!remote) return null;
    const local = new Uint8Array(TBI_SIZE);
    const dv = new DataView(local.buffer);
    dv.setUint32(OFF_CB_SIZE, TBI_SIZE, true);
    dv.setUint32(OFF_DWMASK, TBIF_BYINDEX | TBIF_TEXT, true);
    dv.setBigUint64(OFF_PSZTEXT, BigInt(remote) + BigInt(REMOTE_TEXT_OFF), true);
    dv.setUint32(OFF_CCHTEXT, 120, true);
    const wpm = k32.symbols.WriteProcessMemory(hProc, remote, ffi.ptr(local), BigInt(TBI_SIZE), BigInt(0));
    if (!wpm) return null;
    // TB_GETBUTTONINFOW returns the button INDEX on success, -1 on failure
    // (repo learning s64-R9s — never truthiness-test it).
    const ret = u32.symbols.SendMessageW(BigInt(tb), TB_GETBUTTONINFOW, BigInt(index), remote);
    if (ret < 0) return null;
    // read back the WHOLE remote allocation — the text lives at REMOTE_TEXT_OFF
    const back = new Uint8Array(512);
    const rpm = k32.symbols.ReadProcessMemory(hProc, remote, ffi.ptr(back), BigInt(512), BigInt(0));
    if (!rpm) return null;
    const bdv = new DataView(back.buffer);
    const cbSize = bdv.getUint32(OFF_CB_SIZE, true);
    const dwMask = bdv.getUint32(OFF_DWMASK, true);
    const idCmd = bdv.getInt32(OFF_IDCOMMAND, true);
    if (cbSize !== TBI_SIZE) {
      console.log(`[probe] FFI layout mismatch: cbSize=${cbSize} (expected ${TBI_SIZE})`);
      return null;
    }
    if (!(dwMask & TBIF_TEXT)) return null;
    const cch = Math.min(bdv.getUint32(OFF_CCHTEXT, true), 120);
    const text = Buffer.from(back.buffer, REMOTE_TEXT_OFF, cch * 2).toString("utf16le");
    return { text, idCmd };
  } finally {
    k32.symbols.CloseHandle(hProc);
  }
}

// Pixel fallback: width of the leftmost ink group (the label glyphs; the pad
// spaces paint no ink). TEST42-style capture + ink segmentation, simplified
// to the first group.
async function pixelInkWidth(wa: any, tb: number): Promise<number | null> {
  let cap = wa.captureWindowPixels(tb);
  for (let attempt = 0; attempt < 8 && cap === null; attempt++) {
    await sleep(250);
    cap = wa.captureWindowPixels(tb);
  }
  if (!cap) return null;
  const tw = cap.w;
  const th = cap.h;
  const data = cap.data as Uint8Array;
  const pxAt = (x: number, y: number): number[] => {
    const o = (y * tw + x) * 4;
    return [data[o], data[o + 1], data[o + 2]];
  };
  const bgPx = pxAt(1, 1);
  const isInk = (x: number, y: number): boolean => {
    const [r, g, b] = pxAt(x, y);
    return Math.abs(r - bgPx[0]) + Math.abs(g - bgPx[1]) + Math.abs(b - bgPx[2]) > 60;
  };
  let firstInkX = -1;
  outer: for (let x = 0; x < tw; x++) {
    for (let y = 0; y < th; y++) {
      if (isInk(x, y)) {
        firstInkX = x;
        break outer;
      }
    }
  }
  if (firstInkX < 0) return null;
  let empty = 0;
  let lastInkX = firstInkX;
  for (let x = firstInkX; x < tw; x++) {
    let colInk = false;
    for (let y = 0; y < th; y++) if (isInk(x, y)) colInk = true;
    if (colInk) {
      lastInkX = x;
      empty = 0;
    } else {
      empty++;
      if (empty >= 4) break;
    }
  }
  return lastInkX - firstInkX + 1;
}

// GDI text extent of `text` in the toolbar's own font (TEST42 pattern).
async function gdiTextWidth(tb: number, text: string): Promise<number> {
  const ffi = await import("bun:ffi");
  const wa = await import("./winapi");
  const gdi = ffi.dlopen("gdi32", {
    GetTextExtentPoint32W: { args: [ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.i32, ffi.FFIType.u64], returns: ffi.FFIType.i32 },
    SelectObject: { args: [ffi.FFIType.u64, ffi.FFIType.u64], returns: ffi.FFIType.u64 },
  });
  const usr = ffi.dlopen("user32", {
    GetDC: { args: [ffi.FFIType.u64], returns: ffi.FFIType.u64 },
    ReleaseDC: { args: [ffi.FFIType.u64, ffi.FFIType.u64], returns: ffi.FFIType.i32 },
  });
  const fontH = wa.sendMessage(tb, 0x31, 0, 0); // WM_GETFONT
  const dc = usr.symbols.GetDC(BigInt(tb));
  const oldF = gdi.symbols.SelectObject(dc, BigInt(fontH));
  const sizeBuf = new Int32Array(2);
  const wide = wa.wideZ(text);
  gdi.symbols.GetTextExtentPoint32W(dc, BigInt(ffi.ptr(wide)), text.length, BigInt(ffi.ptr(sizeBuf)));
  if (oldF) gdi.symbols.SelectObject(dc, oldF);
  usr.symbols.ReleaseDC(BigInt(tb), dc);
  return sizeBuf[0];
}

// Forces a frame relayout (WM_SIZE -> toolbar enforce pass) by resizing +-dw px.
async function resizeFrame(wa: any, frame: number, dw: number): Promise<void> {
  const ffi = await import("bun:ffi");
  const u32 = ffi.dlopen("user32", {
    SetWindowPos: { args: [ffi.FFIType.u64, ffi.FFIType.u64, ffi.FFIType.i32, ffi.FFIType.i32, ffi.FFIType.i32, ffi.FFIType.i32, ffi.FFIType.u32], returns: ffi.FFIType.i32 },
  });
  const wr = wa.getWindowRect(frame);
  const SWP_NOZORDER = 0x0004;
  const SWP_NOMOVE = 0x0002;
  const SWP_NOACTIVATE = 0x0010;
  u32.symbols.SetWindowPos(BigInt(frame), BigInt(0), 0, 0, wr.right - wr.left + dw, wr.bottom - wr.top, SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
}

export async function testit(): Promise<void> {
  const pdf = tmpPath(FIXTURE_NAME);
  fs.copyFileSync(FIXTURE_SRC, pdf);

  await withControlledSumatra(
    EXE,
    async (client: ControlClient, proc: Bun.Subprocess) => {
      await waitForDoc(client);

      // open the flashcard toolbar
      await runCmd(client, cmdId("CmdFlashcardToggle"));
      await sleep(500);

      const wa = await import("./winapi");
      const frame = findFrame(wa, FIXTURE_NAME);
      assert(frame !== 0, "main frame not found");

      // identify the FC toolbar by button count matching the control-pipe list
      const tbRes = await client.request(ControlCommand.TestFlashcardToolbarButtons, []);
      assert(tbRes[0] === 1, `TestFlashcardToolbarButtons failed: ${JSON.stringify(tbRes)}`);
      const expected = (tbRes[1] as number[]).length;
      const tbs = findAllToolbars(wa, frame);
      console.log(`[probe] toolbars=${JSON.stringify(tbs)} expectedFcButtons=${expected}`);
      const tb = tbs.find((t) => t.count === expected)?.hwnd ?? 0;
      assert(tb !== 0, `FC toolbar not found (expected ${expected} buttons)`);

      const readLeg = async (label: string): Promise<string> => {
        const r = await readItemText(tb, proc.pid, 0);
        const ffiText = r ? r.text.replace(/\u0000/g, "").replace(/^ +/, "").replace(/ +$/, "") : "";
        if (ffiText.length > 0) {
          console.log(`[probe] ${label}: FFI item0 raw=${JSON.stringify(r!.text)} idCommand=${r!.idCmd}`);
          assert(r!.idCmd === 0, `${label}: item 0 idCommand=${r!.idCmd} (expected 0 = Cards)`);
          assert(ffiText.startsWith("Cards:"), `${label}: first label is ${JSON.stringify(ffiText)}, expected "Cards: ..."`);
          return ffiText;
        }
        // FFI text unavailable (observed 2026-12-16: cross-process
        // TB_GETBUTTONINFOW left the marshalled struct UNMODIFIED — comctl did
        // not fill pszText/cchText across the process boundary). Decisive
        // fallback: the count label "Cards: N/N/N | " paints ~2x the ink width
        // of "Ranking"; on corrupted code the leftmost label ink collapses to
        // the "Ranking" extent.
        console.log(`[probe] ${label}: FFI text read unavailable — pixel ink-width fallback`);
        const inkW = await pixelInkWidth(wa, tb);
        assert(inkW !== null, `${label}: pixel capture failed`);
        const rankW = await gdiTextWidth(tb, "Ranking");
        console.log(`[probe] ${label}: inkW=${inkW} rankingTextW=${rankW}`);
        assert(inkW! > rankW + 6, `${label}: leftmost label ink (${inkW}px) not wider than "Ranking" (${rankW}px) — still corrupted?`);
        return "PIXEL_OK";
      };

      // leg 1: settle + one forced relayout (resize) — the corruption window
      await resizeFrame(wa, frame, 37);
      await sleep(700);
      const t1 = await readLeg("leg1-after-first-relayout");
      assert(t1.startsWith("Cards:") || t1 === "PIXEL_OK", `leg1: first label is ${JSON.stringify(t1)}, expected it to start with "Cards:"`);

      // leg 2 (recurrence): a second relayout must NOT re-corrupt the label
      await resizeFrame(wa, frame, -37);
      await sleep(700);
      const t2 = await readLeg("leg2-after-second-relayout");
      assert(t2.startsWith("Cards:") || t2 === "PIXEL_OK", `leg2: first label is ${JSON.stringify(t2)}, expected "Cards: ..."`);

      console.log("\n=== FC COUNT LABEL PROBE PASSED ===");
    },
    [pdf],
  );
}

if (import.meta.main) {
  await runStandalone(testit);
}