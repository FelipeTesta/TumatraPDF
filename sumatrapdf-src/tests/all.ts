// Runs every tests/issue-<n>.ts test in sequence, stopping at the first failure.
// Delegates to runSuite("regression") from run.ts for the actual test list.
//
// Run:  bun tests/all.ts [--no-build] [-silent]

import { buildApp, isSilentArg } from "./util.ts";
import { runSuite } from "./run.ts";

export type AllTestOptions = {
  silent?: boolean;
};

// runs all registered tests in order; throws (stopping) at the first failure
export async function testit(opts?: AllTestOptions): Promise<void> {
  const silent = opts?.silent ?? false;
  // runSuite handles --no-build from CLI
  await runSuite("regression", { silent });
}

if (import.meta.main) {
  const silent = isSilentArg();
  if (!process.argv.includes("--no-build")) {
    buildApp({ silent });
  }
  try {
    await testit({ silent });
  } catch (e) {
    console.error(`\n❌ ${(e as Error)?.message ?? e}`);
    process.exit(1);
  }
  process.exit(0);
}