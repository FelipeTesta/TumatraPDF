// Generates the Autoroller zoom / two-columns fixture: tests/autoroller-grid.pdf
//
// A tall page (600 x 3040 pt) with a 6 columns x 30 rows grid of 100x100 pt cells.
// Every cell has:
//   - a UNIQUE fill color, built so a screenshot tells WHERE it came from:
//       * the HUE moves WARM -> COLD left -> right (col 0 = red ... col 5 = blue-violet)
//         -> with Two Columns on, the left column's cells are warm and the right's cold;
//       * the VALUE moves LIGHT -> DARK top -> bottom (the page's top row is the
//         lightest, the bottom row the darkest) -> the shade tells how far down the
//         page the visible part is;
//   - a text label with the cell id ("C3R17") and the cell's page coordinates
//     ("x=200 y=1600") - readable from the app's text output (the search hook
//     returns the rect of a match), so a test can tell WHICH part of the page is
//     on screen without OCR.
//
// Why: the Autoroller preview paints the NEXT viewport position. With zoom (and
// with Two Columns on), the colors + the coordinate labels tell exactly which cells
// the preview shows - the proof does not depend on "some blue rectangle".
//
// Regenerate: bun tests/gen-autoroller-grid.ts
import { writeFileSync } from "node:fs";
import { join } from "node:path";

export const GRID_COLS = 6;
export const GRID_ROWS = 30;
export const CELL = 100;
export const PAGE_W = GRID_COLS * CELL; // 600
export const GRID_H = GRID_ROWS * CELL; // 3000
export const PAGE_H = GRID_H + 40; // 3000 + a title band

// The hue per column: WARM on the left -> COLD on the right (the owner asked for
// it, so a screenshot with Two Columns on shows the warm half on the left and the
// cold half on the right). Not a full rainbow: the warm hues come first, then the
// cold ones, so the two halves are visually distinct.
const HUES = [0, 30, 60, 180, 225, 270]; // red, orange, yellow | cyan, blue, violet
const SAT = 0.72;
const VAL_TOP = 1.0; // the page's top row: the lightest
const VAL_BOTTOM = 0.15; // the page's bottom row: the darkest

function hsvToRgb(h: number, s: number, v: number): [number, number, number] {
  const c = v * s;
  const hp = (((h % 360) + 360) % 360) / 60;
  const x = c * (1 - Math.abs((hp % 2) - 1));
  const m = v - c;
  let rgb: [number, number, number];
  if (hp < 1) rgb = [c, x, 0];
  else if (hp < 2) rgb = [x, c, 0];
  else if (hp < 3) rgb = [0, c, x];
  else if (hp < 4) rgb = [0, x, c];
  else if (hp < 5) rgb = [x, 0, c];
  else rgb = [c, 0, x];
  return rgb.map((v2) => Math.round((v2 + m) * 255)) as [number, number, number];
}

// The fill color of a cell.
//   col -> the hue: warm (left) to cold (right)
//   row -> the value: row 0 is the BOTTOM of the page (PDF space) = the darkest,
//          row 29 is the TOP = the lightest (so the page reads light -> dark
//          from top to bottom, as the user sees it).
export function cellColor(col: number, row: number): [number, number, number] {
  const hue = HUES[col % HUES.length];
  // row 0 is the BOTTOM of the page (PDF space, y=0) and row 29 is the TOP (y=2900).
  // The owner asked for LIGHT at the top -> DARK at the bottom, so the value grows
  // with the row index.
  const val = VAL_BOTTOM + (row / (GRID_ROWS - 1)) * (VAL_TOP - VAL_BOTTOM);
  return hsvToRgb(hue, SAT, val);
}

// The cell a sampled RGB belongs to: the NEAREST expected color (the rendering
// can shift the value by a few). Returns null when the color is not a cell color.
export function cellFromColor(r: number, g: number, b: number): { col: number; row: number } | null {
  let best = -1;
  let bestD = Infinity;
  for (let row = 0; row < GRID_ROWS; row++) {
    for (let col = 0; col < GRID_COLS; col++) {
      const [er, eg, eb] = cellColor(col, row);
      const d = (er - r) ** 2 + (eg - g) ** 2 + (eb - b) ** 2;
      if (d < bestD) {
        bestD = d;
        best = row * GRID_COLS + col;
      }
    }
  }
  if (best < 0) return null;
  // a cell color must be within a small distance (the render shifts by a few)
  if (bestD > 40 * 40) return null;
  return { col: best % GRID_COLS, row: Math.floor(best / GRID_COLS) };
}

// The minimum distance between two cell colors - the decoder is only unambiguous
// if it is comfortably above the rendering noise.
export function minCellDistance(): number {
  let min = Infinity;
  for (let i = 0; i < GRID_COLS * GRID_ROWS; i++) {
    const [r1, g1, b1] = cellColor(i % GRID_COLS, Math.floor(i / GRID_COLS));
    for (let j = i + 1; j < GRID_COLS * GRID_ROWS; j++) {
      const [r2, g2, b2] = cellColor(j % GRID_COLS, Math.floor(j / GRID_COLS));
      const d = Math.sqrt((r1 - r2) ** 2 + (g1 - g2) ** 2 + (b1 - b2) ** 2);
      if (d < min) min = d;
    }
  }
  return min;
}

function esc(s: string): string {
  return s.replace(/\\/g, "\\\\").replace(/\(/g, "\\(").replace(/\)/g, "\\)");
}

function build(pageCount = 1): Buffer {
  const enc = (s: string) => Buffer.from(s, "latin1");
  // one content stream per page
  const pageContents: string[] = [];
  for (let p = 0; p < pageCount; p++) {
    const ops: string[] = [];
    // the title band
    ops.push("0 0 0 rg");
    ops.push(
      `BT /F2 13 Tf 12 ${GRID_H + 14} Td (${esc(
        pageCount === 1
          ? "AUTOROLLER GRID 6x30 - 600x3000 pt - cell 100x100 pt - warm left / cold right - light top / dark bottom"
          : `AUTOROLLER GRID 6x30 - PAGE ${p + 1} of ${pageCount} - 600x3000 pt - cell 100x100 pt`,
      )}) Tj ET`,
    );
    ops.push(
      `BT /F1 9 Tf 12 ${GRID_H + 2} Td (${esc(
        `cell P${p + 1}C<col>R<row> - x,y = the cell's page coords in pt (origin bottom-left)`,
      )}) Tj ET`,
    );
    for (let row = 0; row < GRID_ROWS; row++) {
      for (let col = 0; col < GRID_COLS; col++) {
        const [r, g, b] = cellColor(col, row);
        const x = col * CELL;
        const y = row * CELL;
        // the fill (a 2pt inset leaves the grid lines visible)
        ops.push(`${r / 255} ${g / 255} ${b / 255} rg`);
        ops.push(`${x + 2} ${y + 2} ${CELL - 4} ${CELL - 4} re f`);
        // the label: the id + the coordinates, in a contrasting color
        const lum = 0.299 * r + 0.587 * g + 0.114 * b;
        ops.push(lum > 140 ? "0 0 0 rg" : "1 1 1 rg");
        ops.push(`BT /F2 13 Tf ${x + 8} ${y + 58} Td (${esc(`P${p + 1}C${col + 1}R${row + 1}`)}) Tj ET`);
        ops.push(`BT /F1 10 Tf ${x + 8} ${y + 42} Td (${esc(`x=${x} y=${y}`)}) Tj ET`);
      }
    }
    pageContents.push(ops.join("\n"));
  }

  // the object layout: 1 catalog, 1 pages, 1 page per content, N contents, 2 fonts, 1 info
  const objBodies: string[] = [];
  const pageObjNums: number[] = [];
  let nextNum = 3;
  for (let p = 0; p < pageCount; p++) {
    pageObjNums.push(nextNum++);
  }
  const contentObjNums: number[] = [];
  for (let p = 0; p < pageCount; p++) {
    contentObjNums.push(nextNum++);
  }
  const font1 = nextNum++;
  const font2 = nextNum++;
  const info = nextNum++;
  const kids = pageObjNums.map((n) => `${n} 0 R`).join(" ");
  objBodies.push("<< /Type /Catalog /Pages 2 0 R >>");
  objBodies.push(`<< /Type /Pages /Kids [${kids}] /Count ${pageCount} >>`);
  for (let p = 0; p < pageCount; p++) {
    objBodies.push(
      `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ${PAGE_W} ${PAGE_H}] /Resources << /Font << /F1 ${font1} 0 R /F2 ${font2} 0 R >> >> /Contents ${contentObjNums[p]} 0 R >>`,
    );
  }
  for (let p = 0; p < pageCount; p++) {
    const c = pageContents[p];
    objBodies.push(`<< /Length ${c.length} >>\nstream\n${c}\nendstream`);
  }
  objBodies.push("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
  objBodies.push("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>");
  objBodies.push("<< /Title (TumatraPDF Autoroller grid fixture) /Creator (gen-autoroller-grid.ts) >>");

  const parts: Buffer[] = [enc("%PDF-1.7\n%\xe2\xe3\xcf\xd3\n")];
  const offsets: number[] = [];
  let pos = parts[0]!.length;
  objBodies.forEach((body, i) => {
    offsets.push(pos);
    const obj = enc(`${i + 1} 0 obj\n${body}\nendobj\n`);
    parts.push(obj);
    pos += obj.length;
  });
  let xref = `xref\n0 ${objBodies.length + 1}\n0000000000 65535 f \n`;
  for (const off of offsets) {
    xref += `${String(off).padStart(10, "0")} 00000 n \n`;
  }
  parts.push(
    enc(`${xref}trailer\n<< /Size ${objBodies.length + 1} /Root 1 0 R /Info ${info} 0 R >>\nstartxref\n${pos}\n%%EOF\n`),
  );
  const buf = Buffer.concat(parts);

  // self-checks: the xref offsets, the content streams, the color separation
  const text = buf.toString("latin1");
  offsets.forEach((off, i) => {
    const at = text.slice(off, off + 20);
    if (!at.startsWith(`${i + 1} 0 obj`)) {
      throw new Error(`xref offset ${off} does not point at object ${i + 1} (got "${at}")`);
    }
  });
  for (const c of pageContents) {
    if (!text.includes(`stream\n${c}\nendstream`)) {
      throw new Error("a content stream is not intact");
    }
  }
  const minDist = minCellDistance();
  // 30 shades of one hue cannot be far apart: the vertical step is ~7 in RGB. That
  // is enough because the PDF writes the exact color (`rg` with /255) and the probe
  // samples the FLAT CENTER of a cell (no anti-aliasing there), so the sampled value
  // is the exact one and the nearest neighbor resolves the row unambiguously.
  if (minDist < 5) {
    throw new Error(`the cell colors are too close (min distance ${minDist.toFixed(1)}) - the decoder would be ambiguous`);
  }
  return buf;
}

if (import.meta.main) {
  // --pages N: a multi-page fixture (the Autoroller cycle crosses a page boundary:
  // the line reaches the page's bottom -> the scroll jumps to the NEXT page -> the line
  // restarts at the top). Each page carries its own grid + the page index in the labels.
  const pagesArg = process.argv.indexOf("--pages");
  const pageCount = pagesArg >= 0 ? Number(process.argv[pagesArg + 1]) : 1;
  if (!Number.isFinite(pageCount) || pageCount < 1) {
    throw new Error(`bad --pages value: ${process.argv[pagesArg + 1]}`);
  }
  const out = join(import.meta.dir, pageCount === 1 ? "autoroller-grid.pdf" : `autoroller-grid-${pageCount}p.pdf`);
  const buf = build(pageCount);
  writeFileSync(out, buf);
  console.log(`wrote ${out} (${buf.length} bytes) - ${pageCount} page(s), the grid is ${GRID_COLS}x${GRID_ROWS} cells of ${CELL}x${CELL} pt`);
  console.log(`the minimum distance between two cell colors: ${minCellDistance().toFixed(1)} (the decoder samples the flat cell center: the exact color)`);
  console.log(`the corners: top-left ${cellColor(0, GRID_ROWS - 1)} top-right ${cellColor(GRID_COLS - 1, GRID_ROWS - 1)}`);
  console.log(`                bottom-left ${cellColor(0, 0)} bottom-right ${cellColor(GRID_COLS - 1, 0)}`);
}
