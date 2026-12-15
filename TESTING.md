# TESTING.md — TumatraPDF test architecture

English + caveman. Single source for test practices.

## Layers (L0–L4) with budgets

| Layer | Name         | Scope                                   | Budget         |
| ----- | ------------ | --------------------------------------- | -------------- |
| L0    | Static       | lint, typecheck, generated code checks  | <30s           |

### L0 Static Lints

| Lint | File | Purpose |
| ---- | ---- | ------- |
| `lint-command-ids` | `tests/lint-command-ids.ts` | Forbids hardcoded command IDs in tests; must use `cmdId("CmdName")` |
| `lint-mingw-sources` | `tests/lint-mingw-sources.ts` | Ensures mingw cross-compile source list matches premake |
| `lint-fz-try` | `tests/lint-fz-try.ts` | Catches MuPDF `fz_try` blocks with early `return` that skips the error-stack pop (the `fz_do_caught` condition). The MuPDF contract: `fz_try` pushes the error stack; `fz_catch` pops it as the CONDITION of a separate `if (fz_do_caught(ctx))`. Any `return` inside the `fz_try` body BEFORE that `if` leaves the stack pushed → assert at context drop. Safe: `continue`/`break` (catch `if` still evaluated), `return` inside `fz_catch` block (pop already happened), `return` inside nested lambda (exits lambda, not function). Runs in regression suite. |
| L1    | Unit         | C++ test_util.exe (1,309 assertions)    | <2min          |
| L2    | Component    | Bun tests via control pipe, no UI       | <5min each     |
| L3    | UI           | Bun tests with window automation        | <10min each    |
| L4    | Perf/Nightly | startup, cache, latency, external tools | manual/nightly |

## Manifest — how to add a test

1. Create `sumatrapdf-src/tests/issue-<N>.ts` (or `ad-hoc-<name>.ts`)
2. Export `async function testit(): Promise<void>` that throws on failure
3. Add `import.meta.main` block with `runStandalone(testit)`
4. Classify in `manifest.ts` OVERRIDES or auto-classify:
   - `issue-*` → `component`, tag `issue`, issue number
   - `security-ghsa-*` → `component`, tag `security`
   - `lint-*` → `static`
   - `ad-hoc-*` → `component`; `-visual|-pixel|-progress|-theme` → `ui`; `-perf|-latency|-timing` → `perf`; scratch/debug → `legacy`
   - `util.ts`, `winapi.ts`, `win-automation.ts`, `check-deps.ts`, `print-util.ts`, `run-freeze-multiple.ts`, `*-make*`, `all.ts`, `before-release.ts`, `latex.ts` → `tool`
5. Add to appropriate suite(s) in `manifest.ts`:
   - `smoke`: 5-8 fast component, no external tools
   - `regression`: all `all.ts` tests + 3 previously unregistered issue tests (80)
   - `release`: regression + `before-release` ad-hoc + latex
   - `gate`: 15 from `verify-batch.ts` (CI gate)
   - `nightly`: ui + perf + external tools
6. Run `bun tests/lint-manifest.ts` → PASS

## Isolation rules (launchApp)

- Unique named pipe: `uniquePipeName()` → `sumatra-control-<pid>-<ts>-<rand>`
- Always: `-for-testing -dbg-control <pipe>`
- If `isolate !== false` and no `-appdata`: create `tests/tmp/runs/<pid>-<ts>/<counter>/appdata`, pass `-appdata <dir>`
- No `-log` flag exists; a DEBUG build logs to `<exeDir>/sumlog.txt` (best-effort pointer returned in `logPath`)
- Returns `{ client, proc, cmd, expect, close, logPath, appDataDir }`
- `close()`: `client.quit()` → wait 30s → `proc.kill()`
- Fixture copy: `copyFixtureToTmp()` into `tests/tmp/` (gitignored)
- Never write to tracked repo files

### The app lock (one test at a time)

- **Lock file**: `%TEMP%\opencode\t1-test-run.lock` (same folder as the build lock used by `verify-batch.ts`)
- **Contents**: holder PID (written atomically with `openSync(path, "wx")`)
- **Stale rule**: if the holder PID is no longer running (checked via `tasklist /FI "PID eq <pid>"`), the lock is taken over — a crashed test must not block the suite forever
- **Acquisition**: `acquireTestRunLock(timeoutMs?)` — polls every 2s, logs "waiting for the app lock" when blocked
- **Release**: `releaseTestRunLock()` — safe to call twice, only removes the lock if the PID matches
- **Scoped wrapper**: `withTestRunLock(fn, opts?)` — acquires, runs fn, releases in finally
- **Harness integration**: `launchApp` in `harness/app.ts` acquires the lock BEFORE spawning the app and releases it in `close()` AND in the error path (if the connect fails, the lock must NOT leak)
- **Direct spawn sites**: probes that spawn the app themselves via `Bun.spawn([EXE, ...])` must wrap their app lifetime with the lock (import from `./harness/testlock.ts`)

### The instance ID (why a test never disturbs the user's app)

- The app's single-instance identity is `hash(self exe path | app-data dir)`
  (`SumatraStartup.cpp`, `FindExistingSumatraProcessHwnd`). The `-appdata` override is
  applied BEFORE that hash, so **a unique `-appdata` per launch IS the instance ID**:
  the test instance gets its own memory-mapping name and never matches the window of
  the user's running app (the lookup also filters by the previous process id).
- `-for-testing` additionally skips the reuse path entirely (`SumatraStartup.cpp`:
  the reuse branch is skipped when `gForTesting`), so a test launch never forwards
  its files to a running instance.
- The DDE service/topic are GLOBAL: only a launch with `-dde` (or
  `reuseInstance`) talks to another instance. A test launch must never pass `-dde`.
- A launch WITHOUT `-for-testing` (a test that needs the settings to be saved on
  Quit) reuses the identity of its own app-data dir: two such launches with the same
  dir would be absorbed by the first one (the new process exits, the control pipe
  never appears → `ENOENT`). Either use a fresh dir per launch or make sure the
  previous instance is dead before the next launch.
- The connect timeout is generous: the app can be slow to create its pipe on a
  loaded machine (`connectTimeoutMs`, default 10 s in `launchApp`).

### The `-appdata` rule for process killing (NEVER kill the user's app)

- **Rule**: A TEST INSTANCE is a `TumatraPDF.exe` process whose COMMAND LINE contains `-appdata <path>`; the USER'S instance has NO `-appdata` → NEVER kill it.
- **Enforcement**: All probes that previously used `taskkill /F /IM TumatraPDF.exe` (which kills ALL instances including the user's) must be replaced with:
  1. The app-run lock (serializes app runs so there's only one test instance at a time)
  2. Killing ONLY the process the test spawned (`proc.kill()` on the Bun handle)
  3. Where a taskkill is genuinely needed to clear an orphan, scope it to the app whose app-data belongs to THIS test
- **Helper**: `listTestInstances()` / `killOwnInstances(appdata)` in the harness (uses `Get-CimInstance Win32_Process -Filter "Name='TumatraPDF.exe'" | Select-Object ProcessId, CommandLine` to enumerate command lines and filter by `-appdata` path)
- **Worst offender fixed**: `ad-hoc-fc-prewarm-latency.ts` (it used `taskkill /F /IM TumatraPDF.exe` which killed the user's app too)

## Result contract

- Console line per test: `RESULT|PASS|<name>|<ms>` or `RESULT|FAIL|<name>|<ms>|<message>`
- JSON per suite: `out/test-results/<suite>.json`
  ```json
  { "suite": "gate", "startedAt": "...", "durationMs": N, "results": [{ "name": "...", "status": "PASS|FAIL|SKIP", "ms": N, "error?" }] }
  ```
- Exit code: 0 = all PASS, 1 = any FAIL (SKIP only if declared in manifest)

## Suites + gate/CI commands

| Suite      | Command                                            | CI                  |
| ---------- | -------------------------------------------------- | ------------------- |
| smoke      | `bun tests/run.ts --suite smoke --no-build`        | component-smoke job |
| regression | `bun tests/run.ts --suite regression --no-build`   | manual              |
| release    | `bun tests/run.ts --suite release --no-build`      | pre-release         |
| gate       | `bun scripts/verify-batch.ts` (clean build + gate) | landing gate        |
| nightly    | `bun tests/run.ts --suite nightly --no-build`      | scheduled           |

## Flaky/orphan policy

- Quarantine: add `skip: { reason: "...", until: "YYYY-MM-DD" }` in manifest OVERRIDES
- Owner + expiry required
- Zero orphan lint: T1 `lint-manifest.ts` WARNs for unregistered `issue-*`; T2 will make it FAIL
- Scratch only in `tests/tmp/` (gitignored)

## Do / Don't

| Do                                              | Don't                            |
| ----------------------------------------------- | -------------------------------- |
| Use `cmdId("CmdName")` from util.ts             | Hardcode command IDs             |
| Use `runTest` / `runStandalone` / `buildApp`    | Re-implement per file            |
| Drive app via `-dbg-control` + `cmd/control.ts` | GUI automation or new test flags |
| Write runtime files to `tests/tmp/`             | Write to tracked repo files      |
| Copy fixtures with `copyFixtureToTmp()`         | Modify tracked fixtures in place |
| Run `bun tests/lint-manifest.ts` before PR      | Skip manifest validation         |
| Register `issue-*` in regression suite          | Leave issue tests unregistered   |
| Use `expectEventually` for sync                 | Use `sleep()` for sync           |

## Key files

- `sumatrapdf-src/tests/manifest.ts` — ENTRIES, OVERRIDES, SUITES
- `sumatrapdf-src/tests/lint-manifest.ts` — validation
- `sumatrapdf-src/tests/run.ts` — runner, `runSuite()`
- `sumatrapdf-src/tests/harness/app.ts` — `launchApp()`
- `sumatrapdf-src/tests/harness/expect.ts` — `expect`, `expectEq`, `expectEventually`
- `sumatrapdf-src/tests/util.ts` — `runTest`, `buildApp`, `cmdId`, `copyFixtureToTmp`
- `sumatrapdf-src/cmd/control.ts` — `withControlledSumatra`, `ControlClient`, `ControlCommand`
- `scripts/verify-batch.ts` — gate (reads `SUITES.gate`)
- `.github/workflows/tests.yml` — CI: unit-tests, manifest-lint, component-smoke
