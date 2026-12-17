# Regenerates the ad-hoc-scan-pan probe fixtures (PyMuPDF).
# Run from sumatrapdf-src/:  py -3 tests/ad-hoc-scan-pan-gen.py
# Needs: py -3 -m pip install pymupdf
#
# Geometry mirrors the user's real OCR'd scan
# (G:\...\Introduccion a La Psiquiatria Suarez Richards 4Ed_Split_ocr.pdf,
# pages 302-309, inspected 2026-12-16): A4 pages sliced into horizontal
# strips — 12 bands x 7.5% + a 2.3% footer = ~92% coverage — plus an OCR
# text layer. No single strip reaches the 0.8 area rule, which is exactly
# the s103 bug (drag armed image drag-out instead of panning).
#
# keep_proportion=False is REQUIRED: the real file places each strip with an
# explicit full-rect transform; the default letterboxes the pixmap inside the
# rect (536x41 pixmap in a 542.88x69 rect -> 41.5pt-tall element, sum drops
# to 55% and the fixture no longer reproduces the bug — caught by the probe).
#
# Fixtures produced next to this file (committed):
#   ad-hoc-scan-pan-notext.pdf       full-page image, NO text   -> pan (s36-az baseline)
#   ad-hoc-scan-pan-tiled-ocr.pdf    13 strips (~92%) + text    -> pan (s103 fix subject)
#   ad-hoc-scan-pan-text-figure.pdf  text page + 58% figure     -> drag-out kept (s31)
#
# TRAP (memory m18c5d176d6cd): base-14 text needs extractable encoding or
# mupdf extracts NOTHING (hasText=0 silently) and the fixture degenerates to
# the no-text case. Each fixture is re-opened and verified below; the probe
# also asserts the runtime witness shows the expected hasText flag.
import os
import sys

import fitz

OUT = os.path.dirname(os.path.abspath(__file__))
PAGE_W, PAGE_H = 595.32, 841.92  # A4, identical to the user's real file
TEXT = "Scanned page OCR text layer for the drag-pan probe"


def solid_pixmap(w, h):
    """Solid RGB pixmap via the canonical fitz.Pixmap(cs, irect) constructor
    (the bytes-data constructor is rejected by PyMuPDF 1.27). Pixel content
    is irrelevant: the predicate is geometry + text; solid keeps fixtures tiny."""
    return fitz.Pixmap(fitz.csRGB, fitz.IRect(0, 0, w, h))


def make_notext(path):
    doc = fitz.open()
    page = doc.new_page(width=PAGE_W, height=PAGE_H)
    page.insert_image(fitz.Rect(0, 0, PAGE_W, PAGE_H), pixmap=solid_pixmap(300, 424), keep_proportion=False)
    doc.save(path)
    doc.close()


def make_tiled_ocr(path):
    doc = fitz.open()
    page = doc.new_page(width=PAGE_W, height=PAGE_H)
    # 12 strips, real-file geometry: x 0..542.88, y0=1.68+68.16*i, height 69
    for i in range(12):
        y0 = 1.68 + 68.16 * i
        page.insert_image(fitz.Rect(0, y0, 542.88, y0 + 69.0), pixmap=solid_pixmap(536, 41), keep_proportion=False)
    # footer strip (real-file 13th element)
    page.insert_image(fitz.Rect(0, 819.36, 542.88, 840.6), pixmap=solid_pixmap(536, 11), keep_proportion=False)
    # sparse OCR-like text layer: top + bottom bands ONLY, so the probe click
    # (page middle) has no glyph under it (isOverText=false -> the drag-out
    # branch runs, which is the s103 subject). Text must be extractable.
    page.insert_text((40, 30), TEXT, fontsize=11, fontname="helv")
    page.insert_text((40, 810), TEXT, fontsize=11, fontname="helv")
    doc.save(path)
    doc.close()


def make_text_figure(path):
    doc = fitz.open()
    page = doc.new_page(width=PAGE_W, height=PAGE_H)
    # figure: 535x547 pt = 58.4% of the page (< 0.8 -> drag-out must stay armed)
    page.insert_image(fitz.Rect(30, 84, 565, 631), pixmap=solid_pixmap(268, 274), keep_proportion=False)
    # text bands away from the figure (probe clicks the figure middle)
    for y in (30, 44, 798, 812):
        page.insert_text((40, y), TEXT, fontsize=11, fontname="helv")
    doc.save(path)
    doc.close()


def verify(path, want_text, want_images, want_min_sum_frac):
    doc = fitz.open(path)
    page = doc.load_page(0)
    tlen = len(page.get_text())
    info = page.get_image_info()
    nimg = len(page.get_images(full=True))
    pa = fitz.Rect(0, 0, PAGE_W, PAGE_H).get_area()
    total = sum(fitz.Rect(ii["bbox"]).get_area() for ii in info)
    frac = total / pa
    doc.close()
    ok = (tlen > 30) == want_text and nimg == want_images and frac >= want_min_sum_frac
    print(
        f"  {os.path.basename(path)}: textlen={tlen} (want_text={want_text}) images={nimg} (want={want_images}) "
        f"imgSumFrac={frac:.3f} (want>={want_min_sum_frac}) -> {'OK' if ok else 'FAIL'}"
    )
    return ok


def main():
    fixtures = [
        (os.path.join(OUT, "ad-hoc-scan-pan-notext.pdf"), make_notext, False, 1, 0.8),
        (os.path.join(OUT, "ad-hoc-scan-pan-tiled-ocr.pdf"), make_tiled_ocr, True, 13, 0.85),
        (os.path.join(OUT, "ad-hoc-scan-pan-text-figure.pdf"), make_text_figure, True, 1, 0.0),
    ]
    bad = []
    for path, make, want_text, want_images, want_min in fixtures:
        make(path)
        if not verify(path, want_text, want_images, want_min):
            bad.append(path)
    if bad:
        print("FIXTURE VERIFICATION FAILED (WinAnsi trap / geometry drift / letterboxing):", *bad, file=sys.stderr)
        sys.exit(1)
    print("all fixtures OK")


if __name__ == "__main__":
    main()