// harness/expect.ts — Tiny expectation helpers for tests
// No external dependencies. No sleep needed for synchronization.

export function expect(cond: boolean, msg: string): void {
  if (!cond) {
    throw new Error(`expect failed: ${msg}`);
  }
}

export function expectEq(actual: unknown, expected: unknown, msg: string): void {
  if (actual !== expected) {
    throw new Error(`${msg}: expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
  }
}

export async function expectEventually<T>(
  fn: () => Promise<T> | T,
  opts: { timeoutMs?: number; intervalMs?: number; label?: string } = {},
): Promise<T> {
  const timeoutMs = opts.timeoutMs ?? 5000;
  const intervalMs = opts.intervalMs ?? 50;
  const label = opts.label ?? "expectEventually";
  const deadline = Date.now() + timeoutMs;
  let lastError: Error | null = null;
  let lastValue: T | null = null;

  while (Date.now() < deadline) {
    try {
      const result = await fn();
      if (result) {
        return result;
      }
      lastValue = result;
    } catch (e) {
      lastError = e as Error;
    }
    await new Promise((r) => setTimeout(r, intervalMs));
  }

  const elapsed = timeoutMs;
  const suffix = lastError
    ? ` (last error: ${lastError.message})`
    : lastValue !== null
    ? ` (last value: ${JSON.stringify(lastValue)})`
    : "";
  throw new Error(`${label} timed out after ${elapsed}ms${suffix}`);
}