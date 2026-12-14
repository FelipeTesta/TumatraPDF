// Cross-process proof for the test-run lock.
// This script starts TWO processes which both try to take the lock,
// and shows the SECOND one WAITING (the log says "waiting for the app lock")
// and only proceeds after the first releases it.
// Run with: bun tests/harness/testlock-proof.ts

import { spawn } from "node:child_process";
import { join } from "node:path";

const SCRIPT = join(import.meta.dir, "testlock-proof-child.ts");

async function runChild(id: number, delayMs: number): Promise<string[]> {
  return new Promise((resolve) => {
    const child = spawn("bun", ["run", SCRIPT, String(id), String(delayMs)], {
      stdio: ["ignore", "pipe", "pipe"],
      cwd: process.cwd(),
    });
    const lines: string[] = [];
    child.stdout?.on("data", (data) => {
      const str = data.toString();
      for (const line of str.trim().split("\n")) {
        if (line) lines.push(`[child${id}] ${line}`);
      }
    });
    child.stderr?.on("data", (data) => {
      const str = data.toString();
      for (const line of str.trim().split("\n")) {
        if (line) lines.push(`[child${id} stderr] ${line}`);
      }
    });
    child.on("close", (code) => {
      lines.push(`[child${id}] exit code: ${code}`);
      resolve(lines);
    });
  });
}

async function main() {
  console.log("=== Cross-process test-run lock proof ===");
  console.log("Starting child 1 (will acquire lock immediately)...");
  
  // Start child 1 - it acquires the lock and holds it for 3 seconds
  const child1Promise = runChild(1, 3000);
  
  // Give child 1 time to acquire the lock
  await new Promise((r) => setTimeout(r, 500));
  
  console.log("Starting child 2 (should wait for lock)...");
  
  // Start child 2 - it should wait for the lock
  const child2Promise = runChild(2, 1000);
  
  // Wait for both to complete
  const [child1Lines, child2Lines] = await Promise.all([child1Promise, child2Promise]);
  
  console.log("\n=== Child 1 output ===");
  for (const line of child1Lines) console.log(line);
  
  console.log("\n=== Child 2 output ===");
  for (const line of child2Lines) console.log(line);
  
  // Verify child 2 waited
  const child2Waited = child2Lines.some((l) => l.includes("waiting for the app lock"));
  const child2Acquired = child2Lines.some((l) => l.includes("acquired the app lock"));
  const child1Released = child1Lines.some((l) => l.includes("released the app lock"));
  
  console.log("\n=== Verification ===");
  console.log(`Child 2 waited for lock: ${child2Waited ? "YES ✅" : "NO ❌"}`);
  console.log(`Child 2 acquired lock after wait: ${child2Acquired ? "YES ✅" : "NO ❌"}`);
  console.log(`Child 1 released lock: ${child1Released ? "YES ✅" : "NO ❌"}`);
  
  if (child2Waited && child2Acquired && child1Released) {
    console.log("\n✅ CROSS-PROCESS PROOF PASSED: Second process waited for the lock!");
    process.exit(0);
  } else {
    console.log("\n❌ CROSS-PROCESS PROOF FAILED");
    process.exit(1);
  }
}

main().catch((e) => {
  console.error("Proof failed:", e);
  process.exit(1);
});