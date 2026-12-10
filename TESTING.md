# TESTING.md — TumatraPDF test architecture

English + caveman. Single source for test practices.

## Layers (L0–L4) with budgets

| Layer | Name         | Scope                                   | Budget         |
| ----- | ------------ | --------------------------------------- | -------------- |
| L0    | Static       | lint, typecheck, generated code checks  | <30s           |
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
