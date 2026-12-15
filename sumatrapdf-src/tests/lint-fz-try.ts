// Lint: catch MuPDF fz_try blocks with early returns that skip the error-stack pop.
//
// MuPDF's fz_try/fz_catch macros (context.h:64-66):
//   #define fz_try(ctx)   if (!fz_setjmp(*fz_push_try(ctx))) if (fz_do_try(ctx)) do
//   #define fz_catch(ctx) while (0); if (fz_do_caught(ctx))
//
// fz_push_try pushes the error stack (error.c:253-278). fz_do_caught POPS the stack
// AS THE CONDITION of a SEPARATE `if` (error.c:306-307).
// => Any `return` that jumps out of the fz_try block BEFORE that `if (fz_do_caught(ctx))`
//    is evaluated leaves the error stack pushed -> assert at context drop (context.c:212).
//
// Safe returns (do NOT skip the pop):
//   - `continue`/`break` out of the `do { } while(0)` body (catch's `if` still evaluated)
//   - `return` inside the `fz_catch` block (pop already happened in the condition)
//   - `return` inside a nested LAMBDA (the lambda's return exits the lambda, not the function)
//
// This lint scans OUR sources (src/**/*.cpp) for fz_try blocks and reports:
//   1. A return inside the try block that is NOT inside a lambda/nested function
//   2. A fz_try with NO matching fz_catch (missing catch)
//
// Run standalone: bun tests/lint-fz-try.ts

import { readdirSync, readFileSync } from "node:fs";
import { join, resolve } from "node:path";

const SRC_ROOT = resolve(import.meta.dir, "..", "src");

function findCppFiles(dir: string, out: string[] = []): string[] {
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const full = join(dir, entry.name);
    if (entry.isDirectory()) {
      if (entry.name !== "mupdf" && entry.name !== "ext") {
        findCppFiles(full, out);
      }
    } else if (entry.name.endsWith(".cpp")) {
      out.push(full);
    }
  }
  return out;
}

interface Finding {
  file: string;
  line: number;
  message: string;
}

// Pre-scan a file to find all lambda bodies: returns a set of (startChar, endChar) ranges
// where we are inside a lambda body (excluding the signature, including the { body })
function findLambdaBodies(content: string): Array<{ start: number; end: number }> {
  const lambdas: Array<{ start: number; end: number }> = [];
  let pos = 0;
  const len = content.length;

  while (pos < len) {
    // Look for '[' that might start a lambda capture
    if (content[pos] === '[') {
      // Check if this is a lambda capture by scanning forward
      const captureStart = pos;
      let p = pos + 1;
      let inCapture = true;
      let bracketDepth = 1;
      let captureEnd = -1;

      // Find the closing ']' of the capture
      while (p < len && inCapture) {
        const ch = content[p];
        if (ch === '[') bracketDepth++;
        else if (ch === ']') {
          bracketDepth--;
          if (bracketDepth === 0) {
            captureEnd = p;
            inCapture = false;
          }
        }
        p++;
      }

      if (captureEnd > 0) {
        // Now look for '(' after the capture
        while (p < len && /\s/.test(content[p])) p++;
        if (p < len && content[p] === '(') {
          // Found parameter list - find matching ')'
          let parenDepth = 1;
          p++;
          while (p < len && parenDepth > 0) {
            if (content[p] === '(') parenDepth++;
            else if (content[p] === ')') parenDepth--;
            p++;
          }
          if (parenDepth === 0) {
            // Check for trailing return type: -> Type
            while (p < len && /\s/.test(content[p])) p++;
            if (p + 1 < len && content[p] === '-' && content[p + 1] === '>') {
              // Skip '->'
              p += 2;
              while (p < len && /\s/.test(content[p])) p++;
              // Skip the type - look for the '{' that follows
              let angleDepth = 0;
              while (p < len) {
                if (content[p] === '<') angleDepth++;
                else if (content[p] === '>') angleDepth = Math.max(0, angleDepth - 1);
                else if (content[p] === '{' && angleDepth === 0) break;
                p++;
              }
            }
            // Now p should be at or before the '{' of the lambda body
            while (p < len && content[p] !== '{') p++;
            if (p < len && content[p] === '{') {
              // Found lambda body start at p
              const bodyStart = p;
              // Find matching '}'
              let braceDepth = 1;
              p++;
              while (p < len && braceDepth > 0) {
                if (content[p] === '{') braceDepth++;
                else if (content[p] === '}') braceDepth--;
                p++;
              }
              if (braceDepth === 0) {
                const bodyEnd = p; // position after the closing '}'
                lambdas.push({ start: bodyStart, end: bodyEnd });
                pos = p;
                continue;
              }
            }
          }
        }
      }
    }
    pos++;
  }

  return lambdas;
}

function isInLambda(pos: number, lambdas: Array<{ start: number; end: number }>): boolean {
  for (const l of lambdas) {
    if (pos >= l.start && pos < l.end) return true;
  }
  return false;
}

// Pre-scan for preprocessor directives: returns map of char offset -> directive info
function findPreprocessorDirectives(content: string): Map<number, { type: string; text: string }> {
  const directives = new Map<number, { type: string; text: string }>();
  const lines = content.split("\n");
  let charOffset = 0;
  for (const line of lines) {
    const trimmed = line.trim();
    if (trimmed.startsWith("#")) {
      // #if, #else, #elif, #endif, #ifdef, #ifndef
      const match = trimmed.match(/^#\s*(if|ifdef|ifndef|else|elif|endif)\b/);
      if (match) {
        directives.set(charOffset, { type: match[1], text: trimmed });
      }
    }
    charOffset += line.length + 1;
  }
  return directives;
}

function lintFile(filePath: string): Finding[] {
  const content = readFileSync(filePath, "utf-8");
  const lines = content.split("\n");
  const findings: Finding[] = [];
  const relPath = filePath.replace(SRC_ROOT + "/", "");

  // Pre-compute lambda bodies
  const lambdaBodies = findLambdaBodies(content);
  // Pre-compute preprocessor directives
  const ppDirectives = findPreprocessorDirectives(content);

  interface TryBlock {
    startLine: number;
    startChar: number;
    hasCatch: boolean;
    catchLine: number;
    catchChar: number;
    endLine: number;
    endChar: number;
    // Track if this try is in a preprocessor conditional branch
    inIfBranch: boolean;
    ifBranchEndChar: number; // char offset of #else or #endif that ends this branch
  }

  // First pass: find all fz_try and fz_catch positions
  const tryBlocks: TryBlock[] = [];
  const catchBlocks: { line: number; char: number }[] = [];

  let charOffset = 0;
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const trimmed = line.trim();

    const tryMatch = trimmed.match(/\bfz_try\s*\(\s*\w+\s*\)\s*\{/);
    if (tryMatch) {
      const startChar = charOffset + tryMatch.index!;
      // Check if this try is inside an #if/#ifdef/#ifndef branch
      let inIfBranch = false;
      let ifBranchEndChar = -1;
      // Look backwards for the nearest #if/#ifdef/#ifndef before this try
      // and forwards for the matching #else/#endif
      for (let p = startChar - 1; p >= 0; p--) {
        const dir = ppDirectives.get(p);
        if (dir && (dir.type === "if" || dir.type === "ifdef" || dir.type === "ifndef")) {
          inIfBranch = true;
          // Find the matching #else or #endif after startChar
          for (let q = startChar; q < content.length; q++) {
            const dir2 = ppDirectives.get(q);
            if (dir2 && (dir2.type === "else" || dir2.type === "elif" || dir2.type === "endif")) {
              ifBranchEndChar = q;
              break;
            }
          }
          break;
        } else if (dir && (dir.type === "else" || dir.type === "elif" || dir.type === "endif")) {
          // We hit an #else/#endif before an #if - not in a simple if branch
          break;
        }
      }
      tryBlocks.push({
        startLine: i + 1,
        startChar,
        hasCatch: false,
        catchLine: -1,
        catchChar: -1,
        endLine: -1,
        endChar: -1,
        inIfBranch,
        ifBranchEndChar,
      });
    }

    const catchMatch = trimmed.match(/\bfz_catch\s*\(\s*\w+\s*\)/);
    if (catchMatch) {
      const catchChar = charOffset + catchMatch.index!;
      catchBlocks.push({ line: i + 1, char: catchChar });
    }

    charOffset += line.length + 1;
  }

  // Match each fz_catch to the most recent unmatched fz_try before it
  for (const cb of catchBlocks) {
    for (let i = tryBlocks.length - 1; i >= 0; i--) {
      const tb = tryBlocks[i];
      if (!tb.hasCatch && tb.startChar < cb.char) {
        tb.hasCatch = true;
        tb.catchLine = cb.line;
        tb.catchChar = cb.char;
        break;
      }
    }
  }

  // For try blocks in #if branches that end at #else, check if there's a corresponding
  // try in the #else branch that gets matched to the same catch. If so, don't flag
  // the #if branch try as missing catch.
  for (let i = 0; i < tryBlocks.length; i++) {
    const tb = tryBlocks[i];
    if (tb.inIfBranch && tb.ifBranchEndChar > 0 && !tb.hasCatch) {
      // Check if there's another try in the #else branch (between ifBranchEndChar and the catch)
      // that IS matched to a catch
      for (let j = i + 1; j < tryBlocks.length; j++) {
        const tb2 = tryBlocks[j];
        if (tb2.startChar > tb.ifBranchEndChar && tb2.hasCatch && tb2.catchChar > tb.ifBranchEndChar) {
          // There's a try in the #else branch that has a catch - this is a preprocessor
          // conditional where only one branch is compiled. Don't flag the #if try as missing.
          tb.hasCatch = true; // Mark as matched to suppress the error
          tb.catchLine = tb2.catchLine;
          tb.catchChar = tb2.catchChar;
          break;
        }
      }
    }
  }

  // For each try block, find where its body ends (the '}' before fz_catch)
  for (const tb of tryBlocks) {
    if (!tb.hasCatch) continue;

    let braceDepth = 1;
    let inString = false;
    let inChar = false;
    let inLineComment = false;
    let inBlockComment = false;
    let escapeNext = false;
    let foundEnd = false;

    for (let pos = tb.startChar; pos < tb.catchChar && pos < content.length; pos++) {
      const ch = content[pos];
      const nextCh = pos + 1 < content.length ? content[pos + 1] : '\0';

      if (escapeNext) { escapeNext = false; continue; }

      if (inLineComment) { if (ch === '\n') inLineComment = false; continue; }
      if (inBlockComment) { if (ch === '*' && nextCh === '/') { inBlockComment = false; pos++; } continue; }
      if (inString) { if (ch === '\\') escapeNext = true; else if (ch === '"') inString = false; continue; }
      if (inChar) { if (ch === '\\') escapeNext = true; else if (ch === '\'') inChar = false; continue; }

      if (ch === '/' && nextCh === '/') { inLineComment = true; pos++; continue; }
      if (ch === '/' && nextCh === '*') { inBlockComment = true; pos++; continue; }
      if (ch === '"') { inString = true; continue; }
      if (ch === '\'') { inChar = true; continue; }

      if (ch === '{') braceDepth++;
      else if (ch === '}') {
        braceDepth--;
        if (braceDepth === 0) {
          let line = 1;
          for (let p = 0; p < pos; p++) if (content[p] === '\n') line++;
          tb.endLine = line;
          tb.endChar = pos;
          foundEnd = true;
          break;
        }
      }
    }
    if (!foundEnd) { tb.endLine = tb.catchLine; tb.endChar = tb.catchChar; }
  }

  // Check for returns inside try blocks (but not in lambdas)
  for (const tb of tryBlocks) {
    if (!tb.hasCatch) {
      findings.push({
        file: relPath,
        line: tb.startLine,
        message: "fz_try block has no matching fz_catch",
      });
      continue;
    }

    let braceDepth = 1;
    let inString = false;
    let inChar = false;
    let inLineComment = false;
    let inBlockComment = false;
    let escapeNext = false;

    for (let pos = tb.startChar; pos < tb.endChar && pos < content.length; pos++) {
      const ch = content[pos];
      const nextCh = pos + 1 < content.length ? content[pos + 1] : '\0';

      if (escapeNext) { escapeNext = false; continue; }

      if (inLineComment) { if (ch === '\n') inLineComment = false; continue; }
      if (inBlockComment) { if (ch === '*' && nextCh === '/') { inBlockComment = false; pos++; } continue; }
      if (inString) { if (ch === '\\') escapeNext = true; else if (ch === '"') inString = false; continue; }
      if (inChar) { if (ch === '\\') escapeNext = true; else if (ch === '\'') inChar = false; continue; }

      if (ch === '/' && nextCh === '/') { inLineComment = true; pos++; continue; }
      if (ch === '/' && nextCh === '*') { inBlockComment = true; pos++; continue; }
      if (ch === '"') { inString = true; continue; }
      if (ch === '\'') { inChar = true; continue; }

      if (ch === '{') braceDepth++;
      else if (ch === '}') braceDepth--;

      // Check for return statement
      if (ch === 'r' && content.startsWith("return", pos)) {
        const beforeOk = pos === tb.startChar || /\s|;|\{/.test(content[pos - 1]);
        const afterPos = pos + 6;
        const afterOk = afterPos >= content.length || /\s|;/.test(content[afterPos]);
        if (beforeOk && afterOk) {
          // Check if this return is inside a lambda body
          if (!isInLambda(pos, lambdaBodies)) {
            let line = 1;
            for (let p = 0; p < pos; p++) if (content[p] === '\n') line++;
            findings.push({
              file: relPath,
              line,
              message: `early return inside fz_try (from line ${tb.startLine}) skips fz_do_caught pop - leaves error stack pushed`,
            });
          }
          pos += 5;
        }
      }
    }
  }

  return findings;
}

export async function testit(): Promise<void> {
  const files = findCppFiles(SRC_ROOT);
  const allFindings: Finding[] = [];

  for (const file of files) {
    const findings = lintFile(file);
    allFindings.push(...findings);
  }

  if (allFindings.length > 0) {
    console.error(`FAIL: ${allFindings.length} finding(s):`);
    for (const f of allFindings) {
      console.error(`  ${f.file}:${f.line}: ${f.message}`);
    }
    throw new Error(`${allFindings.length} fz_try violation(s) found`);
  }

  console.log(`PASS: no fz_try violations in ${files.length} source files`);
}

if (import.meta.main) {
  try {
    await testit();
  } catch (e) {
    console.error(`❌ ${(e as Error)?.message ?? e}`);
    process.exit(1);
  }
  process.exit(0);
}