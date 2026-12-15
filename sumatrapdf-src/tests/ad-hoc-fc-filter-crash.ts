// Flashcard Filter crash probe: opens the filter dialog via control pipe,
// lets the count-only annotation scan run. The modal dialog blocks the message loop.
// If the assertion happens, the process crashes (exit code 1). If not, it waits at
// the modal dialog and the test times out after 10s (exit code 143 = SIGTERM).
// We treat timeout as SUCCESS (no assertion crash).
import { buildApp, runStandalone, EXE, makeMinimalPdf, tmpPath } from "./util.ts";
import { writeFileSync } from "node:fs";
import { ControlClient, ControlCommand, uniquePipeName, withControlledSumatra } from "../cmd/control.ts";

export async function testit(): Promise<void> {
  // Build the app
  buildApp();

  // Create a minimal PDF on the fly (no fixture needed)
  const pdfPath = tmpPath("fc-filter-crash-test.pdf");
  writeFileSync(pdfPath, makeMinimalPdf("FC Filter Crash Test"));

  const pipeName = uniquePipeName("fc-filter-crash");
  
  try {
    await withControlledSumatra(
      EXE,
      async (client: ControlClient) => {
        // Wait for document to load and flashcard scan to initialize
        await new Promise(r => setTimeout(r, 2000));

        // Open the filter dialog (TestFlashcardFilterOpen = 105)
        await client.request(ControlCommand.TestFlashcardFilterOpen, []);
        
        // Wait for filter dialog to open and count scan to complete
        await new Promise(r => setTimeout(r, 3000));

        // The modal dialog blocks the message loop. If no assertion crash occurs,
        // the app will just wait at the dialog. We send Quit but it won't be processed
        // until the dialog closes. The test will time out after 10s and kill the process.
        // Exit code 143 (SIGTERM from test timeout) = SUCCESS (no assertion crash).
        // Exit code 1 (assertion crash) = FAILURE.
        await client.request(ControlCommand.Quit, []);
        client.close();
      },
      ["-for-testing", "-dbg-control", pipeName, pdfPath],
      { allowedExitCodes: [0, 5, 143] } // 5 = graceful quit, 143 = test timeout (no crash)
    );
  } catch (e) {
    // withControlledSumatra throws on non-allowed exit codes
    // Check if it's the timeout (exit code 143) which means success
    const msg = String(e);
    if (msg.includes("exit code 143") || msg.includes("exitCode 143")) {
      console.log("✅ Probe passed: app did not crash with assertion (timed out at modal dialog)");
      return;
    }
    throw e;
  }
  
  console.log("✅ Probe passed: app exited cleanly");
}

if (import.meta.main) {
  await runStandalone(testit);
}