// harness/app.ts — App launcher with full isolation for tests
// Reuses ControlClient, ControlCommand, uniquePipeName, DEBUG_REPORT_EXIT_CODE from cmd/control.ts

import { dirname, join } from "node:path";
import { mkdirSync } from "node:fs";
import { EXE, TMP_DIR } from "../util.ts";
import { ControlClient, ControlCommand, uniquePipeName, DEBUG_REPORT_EXIT_CODE } from "../../cmd/control.ts";
import { expectEventually } from "./expect.ts";
import { acquireTestRunLock, releaseTestRunLock } from "./testlock.ts";

export interface LaunchAppOptions {
  args?: string[];
  isolate?: boolean;
  cwd?: string;
  env?: Record<string, string | undefined>;
  allowedExitCodes?: number[];
  exe?: string;
  connectTimeoutMs?: number;
}

export interface LaunchedApp {
  client: ControlClient;
  proc: Bun.Subprocess;
  cmd: (command: ControlCommand, args?: unknown[]) => Promise<unknown[]>;
  expect: (
    fn: () => Promise<unknown> | unknown,
    opts?: { timeoutMs?: number; intervalMs?: number; label?: string },
  ) => Promise<unknown>;
  close: () => Promise<void>;
  logPath: string;
  appDataDir: string | undefined;
}

let runCounter = 0;

function cleanEnv(env: Record<string, string | undefined> | undefined): Record<string, string> | undefined {
  if (!env) return undefined;
  const res: Record<string, string> = {};
  for (const [key, value] of Object.entries(env)) {
    if (value !== undefined) res[key] = value;
  }
  return res;
}

export async function launchApp(opts: LaunchAppOptions = {}): Promise<LaunchedApp> {
  const isolate = opts.isolate !== false;
  const args = [...(opts.args ?? [])];

  // Always pass -for-testing and unique debug control pipe
  const pipeName = uniquePipeName();
  args.push("-for-testing", "-dbg-control", pipeName);

  // Isolation: unique appdata dir
  // Do not add -appdata when caller already isolates via env (LOCALAPPDATA/APPDATA)
  let appDataDir: string | undefined;
  const envHasAppData = opts.env?.LOCALAPPDATA || opts.env?.APPDATA;
  if (isolate && !args.includes("-appdata") && !envHasAppData) {
    const pid = process.pid;
    const ts = Date.now().toString(36);
    const counter = (++runCounter).toString(36);
    const baseDir = join(TMP_DIR, "runs");
    appDataDir = join(baseDir, `${pid}-${ts}-${counter}`, "appdata");
    mkdirSync(appDataDir, { recursive: true });
    args.push("-appdata", appDataDir);
  }

  // No -log flag exists (Flags.cpp:381 — unknown args become files to open).
  // A DEBUG build always logs to <exeDir>/sumlog.txt (SumatraStartup.cpp:2318-2327).
  const logPath = join(dirname(opts.exe ?? EXE), "sumlog.txt");

  // Acquire the app-run lock BEFORE spawning the app
  await acquireTestRunLock();

  const exe = opts.exe ?? EXE;
  const proc = Bun.spawn([exe, ...args], {
    stdout: "ignore",
    stderr: "pipe",
    cwd: opts.cwd,
    env: cleanEnv(opts.env),
  });

  // Connect to control pipe
  let client: ControlClient;
  try {
    client = await ControlClient.connect(pipeName, opts.connectTimeoutMs ?? 10000);
  } catch (e) {
    // Connection failed - release the lock before re-throwing
    proc.kill();
    await proc.exited;
    releaseTestRunLock();
    throw e;
  }

  let closed = false;

  async function close(): Promise<void> {
    if (closed) return;
    closed = true;

    try {
      await client.quit();
    } catch {
      proc.kill();
    }
    client.close();

    // Wait for graceful exit (30s), then force kill
    const exitCode = await Promise.race([
      proc.exited,
      new Promise<"timeout">((resolve) => setTimeout(() => resolve("timeout"), 30_000)),
    ]);

    if (exitCode === "timeout") {
      proc.kill();
      await proc.exited;
    }

    // Release the app-run lock
    releaseTestRunLock();

    // Check for debug report / crash
    const allowed = opts.allowedExitCodes ?? [];
    if (exitCode !== "timeout" && exitCode !== 0 && !allowed.includes(exitCode)) {
      const stderrText = proc.stderr ? (await new Response(proc.stderr).text()).trim() : "";
      const what = exitCode === DEBUG_REPORT_EXIT_CODE ? "debug report (ReportIf) fired" : `exit code ${exitCode}`;
      const details = stderrText ? `\n${stderrText}` : "";
      throw new Error(`SumatraPDF: ${what}${details}`);
    }
  }

  return {
    client,
    proc,
    cmd: (command: ControlCommand, args?: unknown[]) => client.request(command, args as any[]),
    expect: expectEventually,
    close,
    logPath,
    appDataDir,
  };
}

if (import.meta.main) {
  // Quick self-test: launch and ping
  const app = await launchApp({ isolate: true });
  const res = await app.client.request(ControlCommand.Ping);
  console.log("Ping result:", res);
  await app.close();
  console.log("launchApp self-test OK");
}
