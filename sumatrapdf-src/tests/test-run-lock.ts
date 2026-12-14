// Test-run lock to serialize app runs and prevent cross-agent kill by image name.
// Lock file: C:\Users\Testa\AppData\Local\Temp\opencode\t1-test-run.lock
// Contains: PID of the holder + timestamp

import { openSync, closeSync, unlinkSync, readFileSync, writeFileSync, existsSync } from "node:fs";
import { join } from "node:path";

const LOCK_DIR = join(process.env.LOCALAPPDATA || "C:\\Users\\Testa\\AppData\\Local", "Temp", "opencode");
const LOCK_FILE = join(LOCK_DIR, "t1-test-run.lock");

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
    // On Windows, `tasklist` with PID filter
    const { spawnSync } = require("node:child_process");
    const result = spawnSync("tasklist", ["/FI", `PID eq ${pid}`, "/FO", "CSV", "/NH"], { encoding: "utf8" });
    return result.stdout.trim().length > 0;
  } catch {
    return false;
  }
}

export async function acquireTestRunLock(timeoutMs = 10 * 60 * 1000): Promise<void> {
  const start = Date.now();
  while (Date.now() - start < timeoutMs) {
    try {
      // Atomic create-if-not-exists
      const fd = openSync(LOCK_FILE, "wx");
      writeFileSync(fd, `${process.pid}\n`, "utf8");
      closeSync(fd);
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