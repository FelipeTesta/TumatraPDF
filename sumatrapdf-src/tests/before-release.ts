// Runs the release suite (regression + ad-hoc + latex).
// Delegates to runSuite("release") from run.ts for the actual test list.
//
// Run:  bun tests/before-release.ts [--no-build]

import { buildApp, isSilentArg } from "./util.ts";
import { runSuite } from "./run.ts";

export async function testit(opts?: { silent?: boolean }): Promise<void> {
  const silent = opts?.silent ?? false;
  // runSuite handles --no-build from CLI
  await runSuite("release", { silent });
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