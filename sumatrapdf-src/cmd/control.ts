import { Socket, createConnection } from "node:net";

export enum ControlCommand {
  Ping = 1,
  Quit = 2,
  TestSynctex = 10,
  TestSearch = 11,
  TestDest = 12,
  TestNamedDest = 13,
  TestChm = 14,
  TestSelectionTranslate = 15,
  TestTripleClickLineSelect = 16,
  TestContextMenuSelection = 17,
  TestGoToFindMatch = 18,
  // IDs 19-21 unused (reserved on the -dbg-control wire protocol; do not renumber).
  // Assign new test commands starting at 23.
  TestInverseSearch = 22,
  TestImageResizeArrowKey = 23,
  TestFindResultPageColumnClip = 24,
  TestFileKind = 25,
  TestScrollToLink = 26,
  TestI18nErrorString = 27,
  TestPageInfoOverlay = 28,
  TestGetToc = 29,
  TestPageLinks = 30,
  TestWindowStateDuringLoad = 31,
  TestTocNavigate = 32,
  TestMarkdownTocNavigate = 33,
  TestFavoriteNav = 34,
  TestToolbarButtons = 35,
  TestKeyboardLinkFollow = 36,
  TestFindResultsOrder = 37,
  TestClickClearsSelection = 38,
  TestRectSelectionDrag = 39,
  TestSelectTextKeyboard = 40,
  TestAIChat = 41,
  TestAIChatReplay = 42,
  TestMarkdownFollowLink = 43,
  TestHomeListRows = 44,
  TestContextMenu = 45,
  TestStatsToggleGraph = 46,
  TestCvtRoundTrip = 47,
  TestVirtWndHitTest = 48,
  TestTabGroupActivate = 49,
  TestTabGroupList = 50,
  TestTabGroupNewSession = 51,
  TestTabGroupOpenNew = 52,
  TestTabGroupMenuCmd = 53,
  TestTabGroupDialogOpen = 54,
  TestMarkdownAdapter = 55,
  TestProfileImportPrompt = 56,
  TestProfileCloudRevert = 57,
  TestGetEngineErrors = 58,
  TestBookmarkAdd = 59,
  TestBookmarkDirty = 60,
  TestBookmarkToc = 61,
  TestBookmarkSave = 62,
  TestBookmarkMove = 63,
  TestAlignQueue = 64,
  TestGeomSave = 65,
  // TestAlignApply = 66: int pageNo, float angleDeg, float cropX, float cropY, float cropDx, float cropDy
  //   -> EngineMupdf::ApplyPreviewGeometry (gated preview; NOT a direct pending-geometry apply)
  TestAlignApply = 66,
  // TestAlignCommit = 67: int pageNo [, string outPath] -> promote preview to pending;
  //   if outPath given, also EngineMupdfSaveUpdated to outPath (pristine if no preview)
  TestAlignCommit = 67,
  // TestAlignDiscard = 68: int pageNo -> DiscardPreview on live engine
  TestAlignDiscard = 68,
  TestGetPageNo = 69,
  TestTocToolbarButton = 70,
  TestBookmarkDelete = 71,
  TestRunCommand = 72,
  TestPageHold = 73,
  TestGetZoom = 74,
  // Manual multi-window test instrumentation (intentional, kept).
  // Drives/focuses/reads stats per window via the control pipe.
  // No automated test uses these hooks yet.
  TestNewWindow = 76,
  TestWindowStats = 77,
  TestOpenInWindow = 78,
  TestFocusWindow = 79,
  TestRunCommandInWindow = 80,
  // Manual profile sync test instrumentation (intentional, kept).
  // Drives profile sync actions via the control pipe.
  // No automated test uses these hooks yet.
  TestProfileSetFolder = 81,
  TestProfileExport = 82,
  TestProfileImport = 83,
  TestProfileStatus = 84,
  TestCommandEnabled = 85,
  TestHomePinnedBook = 86,
  // Flashcard study perf test commands.
  // Rate a flashcard in the current study session: int cardIdx, int rating (1-4)
  TestRateFlashcard = 87,
  // Create a test flashcard at a specific page: int pageNo [, int stars=2]
  // Creates a flashcard with the given star level (0..3)
  TestCreateFlashcard = 88,
  // Flush deferred flashcard bookkeeping (prune/save/sidebar)
  TestFlushFlashcardBookkeeping = 89,
  // Flush flashcard bookkeeping and return detailed stats:
  // Request: int32 mode (0=full flush, 1=save-only)
  // Response: int32 ok, int32 pendingTabCount, int32 stateCount, string studyDocPath
  TestFlashcardFlush = 90,
  // Test FlashcardVisibleCardIndices helper (flashcard paint perf optimization)
  // Request: none
  // Response: int32 ok (1=passed, 0=failed), string message
  TestFlashcardVisibleCardIndices = 91,
  // Home page geometry probe (ITEM 1-3): returns layout rects, cell sizes, month mapping, hover state
  TestHomeGeometry = 92,
  // Resize the main window for responsiveness testing (ITEM D1)
  // Request: int width, int height
  // Response: OK newClientWidth=<w> newClientHeight=<h>
  SetWindowSize = 93,
  // Show the update dialog for testing (modal, runs on UI thread via WM_APP+0x430)
  // Request: int installerExists (0/1)
  // Response: int exitCode, string result (dialog button pressed or error)
  TestShowUpdateDialog = 94,
  // Create an annotation at a specific point (for testing TC2 virtual→physical pageNo routing)
  // Request: int32 x, int32 y, int32 commandId (CmdCreateAnnotText/CmdCreateAnnotStamp/...)
  // Response: int32 ok (1=created, 0=error), int32 virtualPageNo, int32 physPageNo
  TestCreateAnnotationAtPoint = 95,
  // Get canvas info for testing: canvas rect, page rects
  // Request: none
  // Response: int32 ok, int32 canvasX, int32 canvasY, int32 canvasW, int32 canvasH, int32 pageCount, list of page rects [x,y,w,h,pageNo]...
  TestGetCanvasInfo = 96,
  // Report the REAL main-toolbar button state for a command id (TB_GETBUTTONINFO
  // fsState — the same bits the UI paints). Request: int32 cmdId.
  // Response: int32 exitCode, string "present=%d enabled=%d text=%s"
  TestToolbarButtonEnabled = 97,
  // Flashcard rebar geometry (band cyChild vs wrapped rows vs window heights).
  // Request: none
  // Response: int32 exitCode, string "ok=%d fcOn=%d bandCy=%d rebarWinDy=%d rebarClientDy=%d tbWinDy=%d tbClientDy=%d tbClientDx=%d rows=%d"
  TestFlashcardRebarInfo = 98,
  // Resize the frame window (restores first if maximized). Request: int32 w, int32 h.
  // Response: int32 exitCode, string "ok=%d frameW=%d frameH=%d"
  TestResizeFrame = 99,
  // Dump session stats rows for testing per-window attribution. Request: none.
  // Response: list of rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
  TestSessionStatsDump = 100,
  // Credit reading time for a specific window. Request: int32 windowIndex, int32 seconds.
  // Response: int32 exitCode
  TestCreditReadingTime = 101,
  // Credit study time for a specific window. Request: int32 windowIndex, int32 seconds.
  // Response: int32 exitCode
  TestCreditStudyTime = 102,
  // Credit flashcard card for a specific window. Request: int32 windowIndex.
  // Response: int32 exitCode
  TestCreditFlashcardCard = 103,
  // Rename a session group and dump stats to verify migration. Request: string oldName, string newName.
  // Response: list of rows [name, readSec, fcSec, fcCards, lastUsedTs, windowId]
  TestSessionRenameAndDump = 104,
  // Flashcard Study Filter dialog: open the filter dialog by POSTING CmdFlashcardFilter.
  // Request: none. Response: int32 exitCode, string "OK posted\n"
  TestFlashcardFilterOpen = 105,
  // Dump the filter dialog state: list of key=value strings. Request: none.
  // Response: list of strings
  TestFlashcardFilterGetState = 106,
  // Toggle the idx-th document checkbox in the session document selector.
  // Request: int32 idx. Response: int32 ok
  TestFlashcardFilterToggleDoc = 107,
  // Set the Session study switch. Request: int32 on (0/1). Response: int32 ok
  TestFlashcardFilterSetSessionStudy = 108,
  // Dump the current study order: per entry, [string filePath, int32 cardIdx]. Request: none.
  // Response: list
  TestFlashcardFilterDumpOrder = 109,
  // Get the current flashcard chapter label text (formatted string). Request: none.
  // Response: int32 ok, string labelText ("" when no label / no TOC / page before first bookmark)
  TestGetChapterLabel = 110,
  // Get the raw TOC path levels for the current page. Request: none.
  // Response: int32 ok, list of strings (the ancestor chain, root->item)
  TestGetChapterPathLevels = 111,
  // Report the ETA overlay state: handle, visible, rect, caption. Request: none.
  // Response: int32 ok, int32 handle, int32 visible, int32 left, int32 top, int32 right, int32 bottom, string caption
  TestGetEtaOverlayState = 112,
  // Report the chapter label overlay state: handle, visible, rect, caption. Request: none.
  // Response: int32 ok, int32 handle, int32 visible, int32 left, int32 top, int32 right, int32 bottom, string caption
  TestGetChapterOverlayState = 113,
  // Flashcard toolbar: dump button list order (command IDs) to verify Focus position.
  // Request: none. Response: int32 ok, list of int32 command IDs
  TestFlashcardToolbarButtons = 115,
  // Flashcard study: get active card rect (screen coords) and viewport rect.
  // Request: none. Response: int32 ok, int32 cardRectL, T, R, B, vpL, T, R, B
  TestFlashcardActiveCardRect = 116,
  // Scroll the document by a delta. Request: int32 dx, int32 dy.
  // Response: int32 ok, int32 newYOffset
  TestScrollPage = 117,
  // Get the previous chapter's TOC path levels. Request: none.
  // Response: int32 ok, list of strings (the prevLevels ancestor chain)
  TestGetPreviousChapterPathLevels = 118,
  // Sidecar container (.tmt) test hook: drives SidecarRead/Write/Exists/
  // SidecarMigrateLegacy for the ad-hoc-sidecar-container test.
  // Request: string mode ("path"|"migrate"|"exists"|"read"|"roundtrip") [, string name [, string payload]].
  // Response: int32 exitCode, string result.
  TestSidecarContainer = 119,
  // Get tab state for a specific tab index in the window's tab list.
  // Request: int32 tabIndex (0-based), int32 cardIndex (card index into
  // tab->flashcard.cards; -1 = no card)
  // Response: int32 ok, int32 virtualPageNo, int32 yOffset,
  // int32 vpX, int32 vpY, int32 vpX2, int32 vpY2,
  // int32 ppX, int32 ppY, int32 ppX2, int32 ppY2,
  // int32 cardPhysicalPageNo, int32 cardVirtualPage,
  // int32 cardX, int32 cardY, int32 cardX2, int32 cardY2
  // (pageOnScreen is the page rect in viewport coords for the current virtual page;
  // cardX..cardY2 are the card's rect in VIEWPORT coords, computed as
  // dm->CvtToScreen(cardVirtualPage, card.bounds))
  TestGetTabState = 120,
  // Autoroller state/control (test-only). Request: optional int32 action
  // (absent/0 = read, 1 = switch to Autoroller mode and start, 2 = stop, 3 = switch back to Autoscroll).
  // Response: ok, autorollerMode, active, lineY, lineSpeed, cycleCount, etaMinutes,
  //           posY, vpDy, contTop, contBottom (canvas-client geometry),
  //           slotRect[4], autoscrollBtnRect[4], timerCheckRect[4], timerEditRect[4] (toolbar-client),
  //           buttonLabel (string, leading pad spaces trimmed)
  TestAutorollerState = 121,
  // Get the total flashcard count in the current document (all pages, not just visible)
  // Request: none
  // Response: int32 ok (1=success), int32 count
  TestFlashcardCount = 122,
  // Set the star level (0..3) of a flashcard in the current document.
  // Request: int32 cardIdx (index in tab->flashcard.cards), int32 stars (0..3)
  // Response: int32 ok (1=success, 0=error), string message
  TestFlashcardSetStars = 123,
  // Check if the current document has unsaved annotations.
  // Request: none
  // Response: int32 ok (1=has unsaved annotations, 0=clean), string "dirty\n" or "clean\n"
  TestUnsavedAnnotations = 124,
  // Test the SM-2 algorithm with specific parameters (for P3 probe).
  // Request: int32 rating (1=Again, 2=Hard, 3=Good, 4=Easy), int32 stars (0..3), int32 storedEaseFactor (x100, e.g. 200=2.0), int32 storedInterval (days)
  // Response: int32 ok (1=success), int32 newInterval, int32 newEaseFactor (x100), int32 effectiveEaseFactor (x100)
  TestFlashcardSm2 = 125,
  // Merged study/auto-scroll timer state (test-only). Request: none.
  // Response: ok, timerEnabled, timerMinutes, elapsedMs, currentMode
  // (0=none, 1=study, 2=autoscroll, 3=autoroller), progressBarVisible
  TestStudyTimerState = 126,
  // Get the Study button's label text from the flashcard toolbar to verify
  // no leading spaces (which would indicate reserved timer trio space).
  // Request: none. Response: int32 ok, string labelText
  TestFlashcardStudyButtonLabel = 127,
  // followup-25 item 5 (verification-only): in-process left-drag on the canvas + selected text.
  // Request: int32 x1, int32 y1, int32 x2, int32 y2 (canvas-client coords).
  // Response: int32 exitCode (0=selection non-empty, 1=drag ran but empty, 2=no window/doc),
  // string "OK mouseAction=%d selLen=%d sel=%s\n".
  TestBandDragSelect = 128,
}

export type ControlArg = number | string | Uint8Array | ControlArg[];

const enum ArgType {
  End = 0,
  Int32 = 1,
  Bytes = 2,
  String = 3,
  List = 4,
}

function appendU16(out: number[], v: number): void {
  out.push(v & 0xff, (v >>> 8) & 0xff);
}

function appendU32(out: number[], v: number): void {
  out.push(v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff);
}

function appendBytes(out: number[], bytes: Uint8Array): void {
  for (const b of bytes) {
    out.push(b);
  }
}

function encodeArg(out: number[], arg: ControlArg): void {
  if (typeof arg === "number") {
    appendU16(out, ArgType.Int32);
    appendU32(out, arg | 0);
    return;
  }
  if (typeof arg === "string") {
    const bytes = new TextEncoder().encode(arg);
    appendU16(out, ArgType.String);
    appendU32(out, bytes.length);
    appendBytes(out, bytes);
    out.push(0);
    return;
  }
  if (Array.isArray(arg)) {
    appendU16(out, ArgType.List);
    appendU16(out, arg.length);
    for (const el of arg) {
      encodeArg(out, el);
    }
    return;
  }
  appendU16(out, ArgType.Bytes);
  appendU32(out, arg.byteLength);
  appendBytes(out, arg);
}

function encodeRequest(cmd: number, id: number, args: ControlArg[]): Buffer {
  const payload: number[] = [];
  appendU16(payload, cmd);
  appendU16(payload, id);
  for (const arg of args) {
    encodeArg(payload, arg);
  }
  appendU16(payload, ArgType.End);

  const packet: number[] = [];
  appendU32(packet, payload.length);
  packet.push(...payload);
  return Buffer.from(packet);
}

class PacketReader {
  pos = 0;

  constructor(readonly data: Buffer) {}

  u16(): number {
    const v = this.data.readUInt16LE(this.pos);
    this.pos += 2;
    return v;
  }

  u32(): number {
    const v = this.data.readUInt32LE(this.pos);
    this.pos += 4;
    return v;
  }

  i32(): number {
    const v = this.data.readInt32LE(this.pos);
    this.pos += 4;
    return v;
  }

  bytes(len: number): Buffer {
    const v = this.data.subarray(this.pos, this.pos + len);
    this.pos += len;
    return v;
  }
}

function decodeArg(r: PacketReader): ControlArg | undefined {
  const type = r.u16();
  if (type === ArgType.End) {
    return undefined;
  }
  if (type === ArgType.Int32) {
    return r.i32();
  }
  if (type === ArgType.Bytes) {
    return r.bytes(r.u32());
  }
  if (type === ArgType.String) {
    const len = r.u32();
    const bytes = r.bytes(len);
    const zero = r.bytes(1)[0];
    if (zero !== 0) {
      throw new Error("invalid control string terminator");
    }
    return new TextDecoder().decode(bytes);
  }
  if (type === ArgType.List) {
    const n = r.u16();
    const list: ControlArg[] = [];
    for (let i = 0; i < n; i++) {
      const arg = decodeArg(r);
      if (arg === undefined) {
        throw new Error("unexpected end marker in control list");
      }
      list.push(arg);
    }
    return list;
  }
  throw new Error(`unknown control argument type ${type}`);
}

function pipePath(pipeName: string): string {
  return pipeName.startsWith("\\\\.\\pipe\\") ? pipeName : `\\\\.\\pipe\\${pipeName}`;
}

async function readExactly(socket: Socket, len: number): Promise<Buffer> {
  const chunks: Buffer[] = [];
  let total = 0;
  while (total < len) {
    const chunk = socket.read(len - total) as Buffer | null;
    if (chunk) {
      chunks.push(chunk);
      total += chunk.length;
      continue;
    }
    await waitForReadable(socket);
  }
  return Buffer.concat(chunks, total);
}

function waitForReadable(socket: Socket): Promise<void> {
  // if the pipe already closed (e.g. the app died on a debug report), the
  // close/end events fired in the past and will never fire again -- reject
  // instead of waiting forever
  if (socket.destroyed || socket.readableEnded) {
    return Promise.reject(new Error("control pipe closed while reading"));
  }
  return new Promise((resolve, reject) => {
    const cleanup = () => {
      socket.off("readable", onReadable);
      socket.off("end", onEnd);
      socket.off("close", onClose);
      socket.off("error", onError);
    };
    const onReadable = () => {
      cleanup();
      resolve();
    };
    const onEnd = () => {
      cleanup();
      reject(new Error("control pipe closed while reading"));
    };
    const onClose = () => {
      cleanup();
      reject(new Error("control pipe closed while reading"));
    };
    const onError = (err: Error) => {
      cleanup();
      reject(err);
    };
    socket.once("readable", onReadable);
    socket.once("end", onEnd);
    socket.once("close", onClose);
    socket.once("error", onError);
  });
}

function connectSocket(path: string): Promise<Socket> {
  return new Promise((resolve, reject) => {
    const socket = createConnection(path);
    const cleanup = () => {
      socket.off("connect", onConnect);
      socket.off("error", onError);
    };
    const onConnect = () => {
      cleanup();
      resolve(socket);
    };
    const onError = (err: Error) => {
      cleanup();
      socket.destroy();
      reject(err);
    };
    socket.once("connect", onConnect);
    socket.once("error", onError);
  });
}

function cleanEnv(env: Record<string, string | undefined> | undefined): Record<string, string> | undefined {
  if (!env) {
    return undefined;
  }
  const res: Record<string, string> = {};
  for (const [key, value] of Object.entries(env)) {
    if (value !== undefined) {
      res[key] = value;
    }
  }
  return res;
}

export class ControlClient {
  private nextId = 1;

  constructor(readonly socket: Socket) {}

  static async connect(pipeName: string, timeoutMs = 10000): Promise<ControlClient> {
    const path = pipePath(pipeName);
    const deadline = Date.now() + timeoutMs;
    let lastErr: unknown;
    while (Date.now() < deadline) {
      try {
        const socket = await connectSocket(path);
        return new ControlClient(socket);
      } catch (e) {
        lastErr = e;
        await new Promise((resolve) => setTimeout(resolve, 50));
      }
    }
    throw new Error(`failed to connect to Sumatra control pipe ${path}: ${lastErr}`);
  }

  async request(cmd: ControlCommand, args: ControlArg[] = []): Promise<ControlArg[]> {
    if (this.socket.destroyed) {
      throw new Error("control pipe closed");
    }
    const id = this.nextId++ & 0xffff;
    this.socket.write(encodeRequest(cmd, id, args));

    const sizeBuf = await readExactly(this.socket, 4);
    const size = sizeBuf.readUInt32LE(0);
    const payload = await readExactly(this.socket, size);
    const r = new PacketReader(payload);
    const responseId = r.u16();
    if (responseId !== id) {
      throw new Error(`control response id mismatch: got ${responseId}, expected ${id}`);
    }
    const result: ControlArg[] = [];
    for (;;) {
      const arg = decodeArg(r);
      if (arg === undefined) {
        break;
      }
      result.push(arg);
    }
    return result;
  }

  async quit(): Promise<void> {
    await this.request(ControlCommand.Quit);
  }

  close(): void {
    this.socket.end();
  }
}

export function uniquePipeName(prefix = "sumatra-control"): string {
  return `${prefix}-${process.pid}-${Date.now()}-${Math.floor(Math.random() * 0x100000000).toString(16)}`;
}

// exit code SumatraPDF uses when a debug report (ReportIf) fires in a
// -for-testing run; must match kDebugReportTestExitCode in src/CrashHandler.cpp
export const DEBUG_REPORT_EXIT_CODE = 105;

// fn also gets the spawned process so a test can combine control commands with
// real window messages (its pid is what finds the app's windows)
// Reimplemented atop launchApp from tests/harness/app.ts for isolation.
export async function withControlledSumatra<T>(
  exe: string,
  fn: (client: ControlClient, proc: Bun.Subprocess) => Promise<T>,
  extraArgs: string[] = [],
  options: {
    cwd?: string;
    env?: Record<string, string | undefined>;
    connectTimeoutMs?: number;
    /** extra NON-ZERO process exit codes treated as a normal shutdown (the app exits 5 on a graceful Quit with a document open — pre-existing, verified by a zero-interaction probe) */
    allowedExitCodes?: number[];
    /** if true (default), create isolated appdata dir and log file */
    isolate?: boolean;
  } = {},
): Promise<T> {
  const { launchApp } = await import("../tests/harness/app.ts");
  const app = await launchApp({
    args: extraArgs,
    isolate: options.isolate ?? true,
    cwd: options.cwd,
    env: options.env,
    allowedExitCodes: options.allowedExitCodes,
    exe,
    connectTimeoutMs: options.connectTimeoutMs,
  });

  let result: T | undefined;
  let fnErr: unknown;
  let fnOk = false;
  try {
    result = await fn(app.client, app.proc);
    fnOk = true;
  } catch (e) {
    fnErr = e;
  }
  try {
    await app.close();
  } catch (e) {
    if (fnOk) throw e;
    // fn already failed: surface close error as context, keep fnErr
    console.error(String((e as Error)?.message ?? e));
  }
  if (fnErr) throw fnErr;
  return result as T;
}

export async function runControlCommand(
  exe: string,
  cmd: ControlCommand,
  args: ControlArg[] = [],
  extraArgs: string[] = [],
): Promise<ControlArg[]> {
  return await withControlledSumatra(exe, (client) => client.request(cmd, args), extraArgs);
}

if (import.meta.main) {
  const [exe, cmdName, ...args] = process.argv.slice(2);
  if (!exe || !cmdName) {
    console.log(
      "Usage: bun cmd/control.ts <SumatraPDF.exe> <ping|test-search|test-command-enabled|test-home-pinned-book|test-flashcard-visible-card-indices|test-flashcard-flush|test-flashcard-count|test-rate-flashcard|test-create-flashcard|test-flush-flashcard-bookkeeping|test-home-geometry|set-window-size|test-create-annotation-at-point|test-get-canvas-info|test-toolbar-button-enabled|test-flashcard-rebar-info|test-resize-frame|test-session-stats-dump|test-credit-reading-time|test-credit-study-time|test-credit-flashcard-card|test-session-rename-and-dump|test-flashcard-filter-open|test-flashcard-filter-get-state|test-flashcard-filter-toggle-doc|test-flashcard-filter-set-session-study|test-flashcard-filter-dump-order|test-get-chapter-label|test-get-chapter-path-levels|test-get-previous-chapter-path-levels|test-sidecar-container|test-study-timer-state|test-flashcard-study-button-label> [args...]",
    );
    process.exit(1);
  }
  let cmd = 0;
  if (cmdName === "ping") {
    cmd = ControlCommand.Ping;
  } else if (cmdName === "test-search") {
    cmd = ControlCommand.TestSearch;
  } else if (cmdName === "test-command-enabled") {
    cmd = ControlCommand.TestCommandEnabled;
  } else if (cmdName === "test-home-pinned-book") {
    cmd = ControlCommand.TestHomePinnedBook;
  } else if (cmdName === "test-flashcard-visible-card-indices") {
    cmd = ControlCommand.TestFlashcardVisibleCardIndices;
  } else if (cmdName === "test-flashcard-flush") {
    cmd = ControlCommand.TestFlashcardFlush;
  } else if (cmdName === "test-flashcard-count") {
    cmd = ControlCommand.TestFlashcardCount;
  } else if (cmdName === "test-flashcard-set-stars") {
    cmd = ControlCommand.TestFlashcardSetStars;
  } else if (cmdName === "test-unsaved-annotations") {
    cmd = ControlCommand.TestUnsavedAnnotations;
  } else if (cmdName === "test-flashcard-sm2") {
    cmd = ControlCommand.TestFlashcardSm2;
  } else if (cmdName === "test-rate-flashcard") {
    cmd = ControlCommand.TestRateFlashcard;
  } else if (cmdName === "test-create-flashcard") {
    cmd = ControlCommand.TestCreateFlashcard;
  } else if (cmdName === "test-flush-flashcard-bookkeeping") {
    cmd = ControlCommand.TestFlushFlashcardBookkeeping;
  } else if (cmdName === "test-home-geometry") {
    cmd = ControlCommand.TestHomeGeometry;
  } else if (cmdName === "set-window-size") {
    cmd = ControlCommand.SetWindowSize;
  } else if (cmdName === "test-create-annotation-at-point") {
    cmd = ControlCommand.TestCreateAnnotationAtPoint;
  } else if (cmdName === "test-get-canvas-info") {
    cmd = ControlCommand.TestGetCanvasInfo;
  } else if (cmdName === "test-toolbar-button-enabled") {
    cmd = ControlCommand.TestToolbarButtonEnabled;
  } else if (cmdName === "test-flashcard-rebar-info") {
    cmd = ControlCommand.TestFlashcardRebarInfo;
  } else if (cmdName === "test-resize-frame") {
    cmd = ControlCommand.TestResizeFrame;
  } else if (cmdName === "test-session-stats-dump") {
    cmd = ControlCommand.TestSessionStatsDump;
  } else if (cmdName === "test-credit-reading-time") {
    cmd = ControlCommand.TestCreditReadingTime;
  } else if (cmdName === "test-credit-study-time") {
    cmd = ControlCommand.TestCreditStudyTime;
  } else if (cmdName === "test-credit-flashcard-card") {
    cmd = ControlCommand.TestCreditFlashcardCard;
  } else if (cmdName === "test-session-rename-and-dump") {
    cmd = ControlCommand.TestSessionRenameAndDump;
  } else if (cmdName === "test-flashcard-filter-open") {
    cmd = ControlCommand.TestFlashcardFilterOpen;
  } else if (cmdName === "test-flashcard-filter-get-state") {
    cmd = ControlCommand.TestFlashcardFilterGetState;
  } else if (cmdName === "test-flashcard-filter-toggle-doc") {
    cmd = ControlCommand.TestFlashcardFilterToggleDoc;
  } else if (cmdName === "test-flashcard-filter-set-session-study") {
    cmd = ControlCommand.TestFlashcardFilterSetSessionStudy;
  } else if (cmdName === "test-flashcard-filter-dump-order") {
    cmd = ControlCommand.TestFlashcardFilterDumpOrder;
  } else if (cmdName === "test-get-chapter-label") {
    cmd = ControlCommand.TestGetChapterLabel;
  } else if (cmdName === "test-get-chapter-path-levels") {
    cmd = ControlCommand.TestGetChapterPathLevels;
  } else if (cmdName === "test-flashcard-toolbar-buttons") {
    cmd = ControlCommand.TestFlashcardToolbarButtons;
  } else if (cmdName === "test-flashcard-active-card-rect") {
    cmd = ControlCommand.TestFlashcardActiveCardRect;
  } else if (cmdName === "test-scroll-page") {
    cmd = ControlCommand.TestScrollPage;
  } else if (cmdName === "test-get-previous-chapter-path-levels") {
    cmd = ControlCommand.TestGetPreviousChapterPathLevels;
  } else if (cmdName === "test-sidecar-container") {
    cmd = ControlCommand.TestSidecarContainer;
  } else if (cmdName === "test-study-timer-state") {
    cmd = ControlCommand.TestStudyTimerState;
  } else if (cmdName === "test-flashcard-study-button-label") {
    cmd = ControlCommand.TestFlashcardStudyButtonLabel;
  }
  if (!cmd) {
    throw new Error(`unknown command: ${cmdName}`);
  }
  const cmdArgs =
    (cmdName === "test-command-enabled" ||
      cmdName === "test-rate-flashcard" ||
      cmdName === "test-create-flashcard" ||
      cmdName === "test-flashcard-flush") &&
    args[0] !== undefined
      ? [Number(args[0])]
      : cmdName === "test-create-flashcard" && args[1] !== undefined
        ? [Number(args[0]), Number(args[1])]
        : cmdName === "test-flashcard-set-stars" && args[1] !== undefined
        ? [Number(args[0]), Number(args[1])]
        : cmdName === "test-flashcard-sm2" && args[3] !== undefined
        ? [Number(args[0]), Number(args[1]), Number(args[2]), Number(args[3])]
        : cmdName === "set-window-size" && args[0] !== undefined && args[1] !== undefined
          ? [Number(args[0]), Number(args[1])]
          : cmdName === "test-scroll-page" && args[0] !== undefined && args[1] !== undefined
            ? [Number(args[0]), Number(args[1])]
            : [];
  const res = await runControlCommand(exe, cmd, cmdArgs);
  console.log(JSON.stringify(res));
}
