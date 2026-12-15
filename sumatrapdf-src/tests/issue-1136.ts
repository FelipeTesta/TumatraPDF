// #1136: keyboard navigation of the home page file list.
//  - arrows move a selection, drawn with a light blue outline
//  - Enter opens the selected file
//  - the first entry is selected at startup
//  - Up from the first row moves focus to the search box, Down there comes back
//  - filtering re-selects the first entry
//
// Everything is asserted through observable effects (which document opens, which
// control has focus) rather than pixels, so it doesn't depend on the drawing.
import { copyFileSync, mkdirSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { EXE, ROOT, cmdId, runStandalone, tmpPath } from "./util";
import { getClassName, getFocusedHwnd, getWindowText, postMessage, sleep, waitForTopWindow, waitForChildWindow } from "./winapi";
import { FRAME_CLASS, sendCommand, CANVAS_CLASS } from "./win-automation";
import { ControlCommand } from "../cmd/control.ts";
import { launchApp } from "./harness/app.ts";

const WM_KEYDOWN = 0x0100;
const WM_CHAR = 0x0102;
const VK_RETURN = 0x0d;
const VK_UP = 0x26;
const VK_RIGHT = 0x27;
const VK_DOWN = 0x28;
const nFiles = 6;

function makeAppDir(name: string): string {
    const dir = tmpPath(`issue-1136-${name}`);
    rmSync(dir, { recursive: true, force: true });
    mkdirSync(join(dir, "sub"), { recursive: true });
    const src = join(ROOT, "ext", "a-zlib", "zlib.3.pdf");
    const states: string[] = [];
    for (let i = 0; i < nFiles; i++) {
        const p = join(dir, "sub", `doc-${String(i).padStart(2, "0")}.pdf`);
        copyFileSync(src, p);
        states.push(`\t[\n\t\tFilePath = ${p}\n\t\tOpenCount = ${nFiles - i}\n\t]`);
    }
    writeFileSync(
        join(dir, "TumatraPDF-settings.txt"),
        `UiLanguage = en\nCheckForUpdates = false\nRestoreSession = false\nRememberOpenedFiles = true\n` +
            `ShowStartPage = true\nHomePageViewMode = list\nFileStates [\n${states.join("\n")}\n]\n`,
    );
    return dir;
}

// send a key to the canvas (home page list), where keyboard navigation is handled
async function key(canvas: number, vk: number): Promise<void> {
    postMessage(canvas, WM_KEYDOWN, vk, 0);
    await sleep(500);
}

// Wait for home page layout cache to be valid by forcing a paint via TestHomeGeometry
// TestHomeGeometry returns exitCode=0 when cache is valid, exitCode=2 when invalid
async function waitForHomeLayoutCache(client: any): Promise<void> {
    for (let i = 0; i < 50; i++) {
        const result = await client.request(ControlCommand.TestHomeGeometry);
        // result is an array of decoded values: [exitCode: number, resultString: string]
        const exitCode = result[0];
        const msg = result[1] || "";
        console.log(`TestHomeGeometry attempt ${i}: exitCode=${exitCode}, msg=${msg.substring(0, 200)}`);
        if (exitCode === 0) {
            return; // cache is valid
        }
        await sleep(200);
    }
    throw new Error("Home layout cache did not become valid in time");
}

async function withHomePage(name: string, fn: (frame: number, canvas: number, client: any) => Promise<void>): Promise<void> {
    const appDataDir = makeAppDir(name);
    const app = await launchApp({
        args: ["-appdata", appDataDir],
        isolate: false, // we manage appdata ourselves
    });
    try {
        const frame = await waitForTopWindow(app.proc.pid, FRAME_CLASS);
        if (!frame) {
            throw new Error("no frame window");
        }
        const canvas = await waitForChildWindow(frame, CANVAS_CLASS, 5000);
        if (!canvas) {
            throw new Error("canvas not found");
        }
        // Force paint and wait for layout cache to be valid
        await waitForHomeLayoutCache(app.client);
        await fn(frame, canvas, app.client);
    } finally {
        await app.close();
        await sleep(300);
    }
}

export async function testit(): Promise<void> {
    // arrows move the selection and Enter opens it. The first entry is selected
    // at startup, so two Downs land on the third document (list view)
    await withHomePage("enter", async (frame, canvas, client) => {
        await key(canvas, VK_DOWN);
        await key(canvas, VK_DOWN);
        await key(canvas, VK_RETURN);
        await sleep(2500);
        const title = getWindowText(frame);
        if (!title.includes("doc-02.pdf")) {
            throw new Error(`Enter did not open the selected file, title: '${title}'`);
        }
    });

    // Up from the first row goes to the search box, Down there comes back to the
    // list; then filtering re-selects the first (only) match, so Enter opens it
    await withHomePage("search", async (frame, canvas, client) => {
        await key(canvas, VK_UP);
        let focus = getFocusedHwnd(frame);
        let cls = focus ? getClassName(focus) : "?";
        if (cls !== "Edit") {
            throw new Error(`Up on the first row should focus the search box, focus is '${cls}'`);
        }
        // Down in the search box should move focus to the list (canvas).
        // The search box's WndProcHomeSearch handles VK_DOWN by setting focus to canvas.
        // Post to the search box (currently focused), not the canvas.
        await key(focus, VK_DOWN);
        focus = getFocusedHwnd(frame);
        cls = focus ? getClassName(focus) : "?";
        if (cls !== CANVAS_CLASS) {
            throw new Error(`Down in the search box should focus the list, focus is '${cls}'`);
        }

        // move off the first entry, then filter down to a single different file:
        // the selection must reset to it
        await key(canvas, VK_DOWN);
        sendCommand(frame, cmdId("CmdFindFirst")); // focuses the home search box
        await sleep(600);
        const edit = getFocusedHwnd(frame);
        if (!edit || getClassName(edit) !== "Edit") {
            throw new Error("could not focus the home page search box");
        }
        for (const ch of "doc-04") {
            postMessage(edit, WM_CHAR, ch.charCodeAt(0), 0);
            await sleep(120);
        }
        await sleep(900);
        // Down in the search box (after filtering) should move focus to the list
        await key(edit, VK_DOWN); // search box -> the filtered list
        await key(canvas, VK_RETURN);
        await sleep(2500);
        const title = getWindowText(frame);
        if (!title.includes("doc-04.pdf")) {
            throw new Error(`filtering should re-select the first match, opened title: '${title}'`);
        }
    });
}

if (import.meta.main) {
    await runStandalone(testit);
}