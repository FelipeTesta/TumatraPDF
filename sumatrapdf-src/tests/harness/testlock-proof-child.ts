// Child process for the cross-process lock proof.
// Arg 1: child ID (1 or 2)
// Arg 2: hold time in ms (how long to hold the lock after acquiring)

import { acquireTestRunLock, releaseTestRunLock } from "./testlock.ts";

async function main() {
  const childId = parseInt(process.argv[2] || "1", 10);
  const holdMs = parseInt(process.argv[3] || "1000", 10);
  
  console.log(`Child ${childId}: attempting to acquire lock...`);
  
  await acquireTestRunLock();
  
  console.log(`Child ${childId}: acquired the app lock`);
  
  // Hold the lock for the specified time
  await new Promise((r) => setTimeout(r, holdMs));
  
  releaseTestRunLock();
  
  console.log(`Child ${childId}: released the app lock`);
}

main().catch((e) => {
  console.error(`Child ${process.argv[2]} error:`, e);
  process.exit(1);
});