// Test-run lock to serialize app runs and prevent cross-agent kill by image name.
// Lock file: %TEMP%\opencode\t1-test-run.lock
// Contains: PID of the holder + timestamp
// Stale rule: if the holder's PID is no longer running, the lock is taken over.
// Release must be safe to call twice and only removes the lock if it is OURS (PID matches).

import { openSync, closeSync, unlinkSync, readFileSync, writeFileSync, existsSync, mkdirSync } from "node:fs";
import { join } from "node:path";

const TEMP_DIR = process.env.TEMP || process.env.TMP || "C:\\Users\\Testa\\AppData\\Local\\Temp";
const LOCK_DIR = join(TEMP_DIR, "opencode");
const LOCK_FILE = join(LOCK_DIR, "t1-test-run.lock");

// Ensure the lock directory exists
try {
  mkdirSync(LOCK_DIR, { recursive: true });
} catch {
  // ignore
}

function getPidFromLock(): number | null {
  try {
    const content = readFileSync(LOCK_FILE, "utf8").trim();
    const pid = parseInt(content, 10);
    return isNaN(pid) ? null : pid;
  } catch {
    return null;
  }
}

function isPidRunning(pid: number): boolean {
  try {
    const { spawnSync } = require("node:child_process");
    const result = spawnSync("tasklist", ["/FI", `PID eq ${pid}`, "/FO", "CSV", "/NH"], { encoding: "utf8" });
    const out = (result.stdout || "").trim();
    if (!out) {
      return false;
    }
    // tasklist answers with a NON-EMPTY message when nothing matches
    // ("INFO: No tasks are running which match the specified criteria.") - so a
    // non-empty output does NOT mean the process is alive. A live process yields a
    // CSV row whose 2nd field is the PID: "image.exe","1234","Console",...
    return new RegExp(`^"[^"]*","${pid}",`, "m").test(out);
  } catch {
    return false;
  }
}

export async function acquireTestRunLock(timeoutMs = 10 * 60 * 1000): Promise<void> {
  const start = Date.now();
  let loggedWaiting = false;
  while (Date.now() - start < timeoutMs) {
    try {
      // Atomic create-if-not-exists
      const fd = openSync(LOCK_FILE, "wx");
      writeFileSync(fd, `${process.pid}\n`, "utf8");
      closeSync(fd);
      if (loggedWaiting) {
        console.log(`[testlock] acquired the app lock after waiting ${Date.now() - start}ms`);
      }
      return; // acquired
    } catch (e: any) {
      if (e.code !== "EEXIST") {
        throw e; // unexpected error
      }
      // Lock exists - check if stale
      const holderPid = getPidFromLock();
      if (holderPid !== null && !isPidRunning(holderPid)) {
        // Stale - take it over
        try {
          unlinkSync(LOCK_FILE);
          continue; // retry immediately
        } catch {
          // another process may have taken it
        }
      }
      // Wait and retry
      if (!loggedWaiting) {
        console.log(`[testlock] waiting for the app lock (holder PID: ${holderPid ?? "unknown"})...`);
        loggedWaiting = true;
      }
      await new Promise((r) => setTimeout(r, 2000));
    }
  }
  throw new Error(`Timeout acquiring test-run lock after ${timeoutMs}ms`);
}

export function releaseTestRunLock(): void {
  try {
    const holderPid = getPidFromLock();
    if (holderPid === process.pid) {
      unlinkSync(LOCK_FILE);
    }
  } catch {
    // lock already gone or not ours - ignore
  }
}

export async function withTestRunLock<T>(fn: () => Promise<T>, opts?: { timeoutMs?: number }): Promise<T> {
  await acquireTestRunLock(opts?.timeoutMs);
  try {
    return await fn();
  } finally {
    releaseTestRunLock();
  }
}