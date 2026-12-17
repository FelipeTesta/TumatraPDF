/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/BitManip.h"
#include "base/WinDynCalls.h"
#include "base/Dpi.h"
#include "base/File.h"
#include "base/Timer.h"
#include "base/UITask.h"
#include "base/Win.h"
#include "base/ScopedWin.h"
#include "base/Http.h"
#include "base/GdiPlusUtil.h"
#include "base/GuessFileType.h"

#include <mmsystem.h> // timeBeginPeriod / timeEndPeriod for smooth-scroll timer
#include <shlobj.h>   // IDragSourceHelper for image drag thumbnails
#pragma comment(lib, "winmm.lib")

#include "wingui/UIModels.h"
#include "wingui/Layout.h"
#include "wingui/WinGui.h"

#include "wingui/FrameRateWnd.h"

#include "Settings.h"
#include "DisplayMode.h"
#include "Annotation.h"
#include "Flashcard.h"
#include "FlashcardChapterPath.h"
#include "FormFields.h"
#include "DocController.h"
#include "EngineBase.h"
#include "EngineAll.h"

extern "C" {
#include <mupdf/pdf.h>
}
#include "EngineMupdf.h"

#include "DisplayModel.h"
#include "Theme.h"
#include "GlobalPrefs.h"
#include "RenderCache.h"
#include "ProgressUpdateUI.h"
#include "TextSelection.h"
#include "TextSearch.h"
#include "SumatraConfig.h"
#include "WindowTab.h"
#include "SumatraPDF.h"
#include "EditAnnotations.h"
#include "Notifications.h"
#include "MainWindow.h"
#include "Canvas.h"
#include "TrimConfigDialog.h"
#include "ArchScaleDialog.h"
#include "Menu.h"
#include "ArchVector.h"
#include "Commands.h"
#include "Commands_Edit.h"
#include "Commands_Flashcard.h"
#include "uia/Provider.h"
#include "SearchAndDDE.h"
#include "Selection.h"
#include "LinkFollow.h"
#include "SelectTextKeyboard.h"
#include "SelectionToolbar.h"
#include "ReadAloudHighlight.h"
#include "ReadAloudPlaybackBar.h"
#include "TextToSpeech.h"
#include "HomePage.h"
#include "Toolbar.h"
#include "ToolbarLayout.h"
#include "AutoScroll.h"
#include "Translations.h"

#include "RefHover.h"
#include "SumatraLog.h"

// Conversion table: meters per unit (index matches ArchUnit enum: 0=mm,1=cm,2=m,3=in,4=ft)
static const float kMeterPerUnit[5] = {0.001f, 0.01f, 1.0f, 0.0254f, 0.3048f};

// Relative ms timestamp for [arch] debug logs (ms since first call in this TU).
static u64 ArchElapsedMs() {
    static u64 base = 0;
    u64 now = (u64)GetTickCount64();
    if (base == 0) base = now;
    return now - base;
}

// if set instead of trying to render pages we don't have, we simply do nothing
// this reduces the flickering when going quickly through pages but creates
// impression of lag
static bool gNoFlickerRender = true;

Kind kNotifAnnotation = "notifAnnotation";

constexpr int kRenderDelayShowNotif = 500;

//--- laser pointer (CmdToggleLaserPointer)

// Forward declarations
class EngineMupdf;
struct DisplayModel;

// A laser pointer is a session mode, not a setting: it's turned on to point
// things out during a presentation and off again afterwards, and an app that
// started up with the mouse cursor replaced by a red dot would look broken.
static bool gLaserPointer = false;

// logical size of the cursor bitmap. The dot itself is a small part of it,
// the rest is the glow fading out to fully transparent
constexpr int kLaserPointerCursorSize = 32;

static HCURSOR gCursorLaserPointer = nullptr;
static int gCursorLaserPointerSize = 0;

// A laser dot: a white-hot center inside a saturated red core, surrounded by a
// glow that fades to transparent so the dot is visible on light and dark pages
// alike. The hotspot is the center of the dot, unlike an arrow's tip.
static HCURSOR CreateLaserPointerCursor(int size) {
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbmpColor = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hbmpColor || !bits) {
        if (hbmpColor) {
            DeleteObject(hbmpColor);
        }
        return nullptr;
    }

    float center = (float)size / 2.f;
    float glowR = center;
    float coreR = (float)size * 0.16f;
    float hotR = (float)size * 0.07f;
    DWORD* pixels = (DWORD*)bits;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            float dx = ((float)x + 0.5f) - center;
            float dy = ((float)y + 0.5f) - center;
            float d = sqrtf((dx * dx) + (dy * dy));

            // the glow, densest where it meets the core and quadratically
            // fading out; it also fills the core, so that anti-aliasing the
            // core's edge blends it into the glow rather than into a gap
            float t = limitValue((d - coreR) / (glowR - coreR), 0.f, 1.f);
            float glowA = (d < glowR) ? 0.45f * (1.f - t) * (1.f - t) : 0.f;
            // the dot itself, white-hot in the middle, saturated red at the edge
            float coreA = limitValue(coreR + 0.5f - d, 0.f, 1.f);
            float hot = limitValue(d / hotR, 0.f, 1.f);
            float coreG = 255.f - (200.f * hot);

            // core over glow, written out premultiplied (as 32bpp cursors want)
            float glowW = glowA * (1.f - coreA);
            float alpha = coreA + glowW;
            if (alpha <= 0.f) {
                pixels[(y * size) + x] = 0;
                continue;
            }
            u8 a = (u8)(alpha * 255.f);
            u8 r = (u8)((255.f * coreA) + (255.f * glowW));
            u8 g = (u8)((coreG * coreA) + (16.f * glowW));
            u8 b = g;
            pixels[(y * size) + x] = ((DWORD)a << 24) | ((DWORD)r << 16) | ((DWORD)g << 8) | b;
        }
    }

    // 32bpp cursors carry their own alpha, but CreateIconIndirect still wants a
    // mask bitmap; an all-zero AND mask leaves the color bitmap in charge
    int maskBytesPerRow = ((size + 15) / 16) * 2;
    u8* maskBits = AllocArray<u8>(maskBytesPerRow * size);
    HBITMAP hbmpMask = CreateBitmap(size, size, 1, 1, maskBits);
    HCURSOR res = nullptr;
    if (hbmpMask) {
        ICONINFO ii{};
        ii.fIcon = FALSE;
        ii.xHotspot = (DWORD)(size / 2);
        ii.yHotspot = (DWORD)(size / 2);
        ii.hbmMask = hbmpMask;
        ii.hbmColor = hbmpColor;
        res = (HCURSOR)CreateIconIndirect(&ii);
        DeleteObject(hbmpMask);
    }
    DeleteObject(hbmpColor);
    free(maskBits);
    return res;
}

// the cursor is sized for the DPI of the window it's shown in, so it's
// re-created when the canvas moves to a monitor with a different scaling
static HCURSOR GetLaserPointerCursor(HWND hwnd) {
    int size = DpiScale(hwnd, kLaserPointerCursorSize);
    if (gCursorLaserPointer && (gCursorLaserPointerSize == size)) {
        return gCursorLaserPointer;
    }
    HCURSOR cur = CreateLaserPointerCursor(size);
    if (!cur) {
        // a cursor of the wrong size beats no cursor at all
        return gCursorLaserPointer;
    }
    if (gCursorLaserPointer) {
        DestroyCursor(gCursorLaserPointer);
    }
    gCursorLaserPointer = cur;
    gCursorLaserPointerSize = size;
    return cur;
}

void DeleteLaserPointerCursor() {
    if (gCursorLaserPointer) {
        DestroyCursor(gCursorLaserPointer);
        gCursorLaserPointer = nullptr;
        gCursorLaserPointerSize = 0;
    }
}

bool IsLaserPointerActive() {
    return gLaserPointer;
}

// while on, the canvas cursor is the laser dot no matter what is under it:
// links, text and annotations still work, they just don't change the cursor
static bool SetLaserPointerCursor(MainWindow* win) {
    if (!gLaserPointer) {
        return false;
    }
    if (PM_BLACK_SCREEN == win->presentation || PM_WHITE_SCREEN == win->presentation) {
        // the presenter blanked the screen on purpose, don't put a dot on it
        return false;
    }
    HCURSOR cur = GetLaserPointerCursor(win->hwndCanvas);
    if (!cur) {
        return false;
    }
    SetCursor(cur);
    return true;
}

// canvas code sets its cursor through this instead of SetCursorCached() so
// that the laser pointer can take over
void SetCanvasCursor(MainWindow* win, LPWSTR cursorId) {
    if (SetLaserPointerCursor(win)) {
        return;
    }
    SetCursorCached(cursorId);
}

void ToggleLaserPointer(MainWindow* win) {
    gLaserPointer = !gLaserPointer;
    // change the cursor now rather than on the next mouse move
    SendMessageW(win->hwndCanvas, WM_SETCURSOR, 0, 0);
}

// OLE drag-drop support for dragging selected text out of the window
class TextDropSource : public IDropSource {
    AtomicInt refCount = 1;

  public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return AtomicIntInc(&refCount); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refCount);
        if (r == 0) {
            delete this;
        }
        return r;
    }
    STDMETHODIMP QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) override {
        if (fEscapePressed) {
            return DRAGDROP_S_CANCEL;
        }
        if (!(grfKeyState & MK_LBUTTON)) {
            return DRAGDROP_S_DROP;
        }
        return S_OK;
    }
    STDMETHODIMP GiveFeedback(__unused DWORD dwEffect) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

// Drop source that paints a proportional thumbnail via ImageList_BeginDrag
// (IDragSourceHelper does not show a drag image for our custom IDataObject).
class ImageDropSource : public IDropSource {
    AtomicInt refCount = 1;
    HIMAGELIST himl = nullptr;
    bool dragStarted = false;

  public:
    explicit ImageDropSource(HIMAGELIST list) : himl(list) {}
    ~ImageDropSource() {
        EndImageListDrag();
        if (himl) {
            ImageList_Destroy(himl);
            himl = nullptr;
        }
    }

    bool BeginImageListDrag(int hotX, int hotY) {
        if (!himl) {
            return false;
        }
        if (!ImageList_BeginDrag(himl, 0, hotX, hotY)) {
            return false;
        }
        Point pt = GetCursorPosition();
        // Desktop HWND so the drag image is not clipped to our canvas
        if (!ImageList_DragEnter(GetDesktopWindow(), pt.x, pt.y)) {
            ImageList_EndDrag();
            return false;
        }
        dragStarted = true;
        return true;
    }

    void EndImageListDrag() {
        if (!dragStarted) {
            return;
        }
        ImageList_DragLeave(GetDesktopWindow());
        ImageList_EndDrag();
        dragStarted = false;
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return AtomicIntInc(&refCount); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refCount);
        if (r == 0) {
            delete this;
        }
        return r;
    }
    STDMETHODIMP QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) override {
        if (fEscapePressed) {
            return DRAGDROP_S_CANCEL;
        }
        if (!(grfKeyState & MK_LBUTTON)) {
            return DRAGDROP_S_DROP;
        }
        return S_OK;
    }
    STDMETHODIMP GiveFeedback(__unused DWORD dwEffect) override {
        if (dragStarted) {
            Point pt = GetCursorPosition();
            ImageList_DragMove(pt.x, pt.y);
            // S_OK: we supply the drag visual via ImageList (not the OLE default cursor)
            return S_OK;
        }
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }
};

class SimpleEnumFormatEtc : public IEnumFORMATETC {
    AtomicInt refCount = 1;
    const FORMATETC* formats = nullptr;
    ULONG count = 0;
    ULONG index = 0;

  public:
    SimpleEnumFormatEtc(const FORMATETC* fmts, ULONG n) : formats(fmts), count(n) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IEnumFORMATETC) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return AtomicIntInc(&refCount); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refCount);
        if (r == 0) {
            delete this;
        }
        return r;
    }

    STDMETHODIMP Next(ULONG celt, FORMATETC* rgelt, ULONG* pceltFetched) override {
        if (!rgelt) {
            return E_POINTER;
        }
        ULONG fetched = 0;
        while (fetched < celt && index < count) {
            rgelt[fetched++] = formats[index++];
        }
        if (pceltFetched) {
            *pceltFetched = fetched;
        }
        return fetched == celt ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG celt) override {
        if (index + celt < count) {
            index += celt;
            return S_OK;
        }
        index = count;
        return S_FALSE;
    }
    STDMETHODIMP Reset() override {
        index = 0;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumFORMATETC** ppEnum) override {
        if (!ppEnum) {
            return E_POINTER;
        }
        auto* e = new SimpleEnumFormatEtc(formats, count);
        e->index = index;
        *ppEnum = e;
        return S_OK;
    }
};

class TextDataObject : public IDataObject {
    AtomicInt refCount = 1;
    HGLOBAL hText = nullptr;

  public:
    explicit TextDataObject(WStr text) {
        if (!text) {
            return;
        }
        size_t cb = (size_t)(text.len + 1) * sizeof(WCHAR);
        hText = GlobalAlloc(GMEM_MOVEABLE, cb);
        if (hText) {
            void* p = GlobalLock(hText);
            if (p) {
                memcpy(p, text.s, text.len * sizeof(WCHAR));
                ((WCHAR*)p)[text.len] = 0;
                GlobalUnlock(hText);
            } else {
                GlobalFree(hText);
                hText = nullptr;
            }
        }
    }
    ~TextDataObject() {
        if (hText) {
            GlobalFree(hText);
        }
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return AtomicIntInc(&refCount); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refCount);
        if (r == 0) {
            delete this;
        }
        return r;
    }

    STDMETHODIMP GetData(FORMATETC* pFE, STGMEDIUM* pMedium) override {
        if (!hText) {
            return E_UNEXPECTED;
        }
        if (pFE->cfFormat != CF_UNICODETEXT || !(pFE->tymed & TYMED_HGLOBAL)) {
            return DV_E_FORMATETC;
        }
        size_t cb = GlobalSize(hText);
        HGLOBAL hCopy = GlobalAlloc(GMEM_MOVEABLE, cb);
        if (!hCopy) {
            return E_OUTOFMEMORY;
        }
        void* src = GlobalLock(hText);
        void* dst = GlobalLock(hCopy);
        if (!src || !dst) {
            if (src) {
                GlobalUnlock(hText);
            }
            if (dst) {
                GlobalUnlock(hCopy);
            }
            GlobalFree(hCopy);
            return E_OUTOFMEMORY;
        }
        memcpy(dst, src, cb);
        GlobalUnlock(hCopy);
        GlobalUnlock(hText);
        pMedium->tymed = TYMED_HGLOBAL;
        pMedium->hGlobal = hCopy;
        pMedium->pUnkForRelease = nullptr;
        return S_OK;
    }
    STDMETHODIMP GetDataHere(__unused FORMATETC* pFE, __unused STGMEDIUM* pMed) override { return E_NOTIMPL; }
    STDMETHODIMP QueryGetData(FORMATETC* pFE) override {
        if (pFE->cfFormat == CF_UNICODETEXT && (pFE->tymed & TYMED_HGLOBAL)) {
            return S_OK;
        }
        return DV_E_FORMATETC;
    }
    STDMETHODIMP GetCanonicalFormatEtc(__unused FORMATETC* pIn, FORMATETC* pOut) override {
        pOut->ptd = nullptr;
        return E_NOTIMPL;
    }
    STDMETHODIMP SetData(__unused FORMATETC* pFE, __unused STGMEDIUM* pMed, __unused BOOL fRelease) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP EnumFormatEtc(__unused DWORD dwDirection, __unused IEnumFORMATETC** ppEnum) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP DAdvise(__unused FORMATETC* pFE, __unused DWORD advf, __unused IAdviseSink* pAdvSink,
                         __unused DWORD* pdwConn) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP DUnadvise(__unused DWORD dwConn) override { return E_NOTIMPL; }
    STDMETHODIMP EnumDAdvise(__unused IEnumSTATDATA** ppEnumAdvise) override { return E_NOTIMPL; }
};

static bool IsPointInSelection(MainWindow* win, Point pt) {
    WindowTab* tab = win->CurrentTab();
    if (!tab || !tab->selectionOnPage) {
        return false;
    }
    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        return false;
    }
    for (SelectionOnPage& sel : *tab->selectionOnPage) {
        Rect r = sel.GetRect(dm);
        if (r.Contains(pt)) {
            return true;
        }
    }
    return false;
}

// data object of the most recent drag-out, kept connected because cross-process
// drop targets can still extract data after DoDragDrop returns (e.g. Explorer
// fetches CFSTR_FILECONTENTS after IDropTarget::Drop returns)
static IDataObject* gLastDragDataObj = nullptr;

// DoDragDrop marshals the data object (CoMarshalInterface) for cross-process
// targets and never releases the stub's references, not even in
// OleUninitialize, which would leak the object. Disconnecting right after
// DoDragDrop returns breaks targets that extract data after Drop() returns,
// so we keep the object connected until the next drag-out or app exit.
void DisconnectLastDragDataObject() {
    if (!gLastDragDataObj) {
        return;
    }
    // best-effort disconnect: a failure here is not actionable
    HRESULT disconnectHr = CoDisconnectObject(gLastDragDataObj, 0);
    if (FAILED(disconnectHr)) {
        logf("DisconnectLastDragDataObject: CoDisconnectObject failed 0x%lx\n", (u32)disconnectHr);
    }
    gLastDragDataObj->Release();
    gLastDragDataObj = nullptr;
}

static void FinishDragDrop(IDataObject* dataObj) {
    DisconnectLastDragDataObject();
    gLastDragDataObj = dataObj; // transfers our reference
}

static void StartTextDragDrop(MainWindow* win) {
    WindowTab* tab = win->CurrentTab();
    bool isTextOnly = false;
    TempStr text = GetSelectedTextTemp(tab, "\r\n", isTextOnly);
    if (len(text) == 0) {
        return;
    }
    TempWStr wtext = ToWStrTemp(text);
    TextDataObject* dataObj = new TextDataObject(wtext);
    TextDropSource* dropSrc = new TextDropSource();
    DWORD dwEffect = 0;
    DoDragDrop(dataObj, dropSrc, DROPEFFECT_COPY, &dwEffect);
    dropSrc->Release();
    FinishDragDrop(dataObj);
}

// encode HBITMAP to PNG in memory using GDI+ IStream
static HGLOBAL EncodeBitmapToPngGlobal(HBITMAP hbmp) {
    Gdiplus::Bitmap gdipBmp(hbmp, nullptr);
    if (gdipBmp.GetLastStatus() != Gdiplus::Ok) {
        return nullptr;
    }
    CLSID pngClsid = GetGdiPlusEncoderClsid(L"image/png");
    IStream* stream = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, FALSE, &stream);
    if (FAILED(hr) || !stream) {
        return nullptr;
    }
    Gdiplus::Status status = gdipBmp.Save(stream, &pngClsid, nullptr);
    HGLOBAL hMem = nullptr;
    if (status == Gdiplus::Ok) {
        if (GetHGlobalFromStream(stream, &hMem) != S_OK) {
            hMem = nullptr;
        }
    }
    stream->Release();
    if (status != Gdiplus::Ok) {
        return nullptr;
    }
    return hMem;
}

// IDataObject that provides an image as a virtual file (CFSTR_FILEDESCRIPTOR + CFSTR_FILECONTENTS)
// without creating any temporary files on disk.
class ImageDataObject : public IDataObject {
    AtomicInt refCount = 1;
    HGLOBAL hPngData = nullptr; // PNG-encoded image data
    size_t pngSize = 0;
    UINT cfFileDescriptor = 0;
    UINT cfFileContents = 0;
    UINT cfPreferredDropEffect = 0;
    FORMATETC fmts[3]{};
    ULONG fmtCount = 0;

    bool QueryFormatSupported(FORMATETC* pFE) const {
        for (ULONG i = 0; i < fmtCount; i++) {
            const FORMATETC& fmt = fmts[i];
            if (pFE->cfFormat != fmt.cfFormat) {
                continue;
            }
            if (fmt.lindex >= 0 && pFE->lindex != fmt.lindex) {
                continue;
            }
            if (pFE->tymed & fmt.tymed) {
                return true;
            }
        }
        return false;
    }

  public:
    explicit ImageDataObject(HGLOBAL hPng) {
        hPngData = hPng;
        pngSize = GlobalSize(hPng);
        cfFileDescriptor = RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW);
        cfFileContents = RegisterClipboardFormatW(CFSTR_FILECONTENTS);
        cfPreferredDropEffect = RegisterClipboardFormatW(L"Preferred DropEffect");

        fmts[0] = {(CLIPFORMAT)cfFileDescriptor, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        fmts[1] = {(CLIPFORMAT)cfFileContents, nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM | TYMED_HGLOBAL};
        fmts[2] = {(CLIPFORMAT)cfPreferredDropEffect, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        fmtCount = 3;
    }
    ~ImageDataObject() {
        if (hPngData) {
            GlobalFree(hPngData);
        }
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return AtomicIntInc(&refCount); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refCount);
        if (r == 0) {
            delete this;
        }
        return r;
    }

    STDMETHODIMP GetData(FORMATETC* pFE, STGMEDIUM* pMedium) override {
        if (!hPngData) {
            return E_UNEXPECTED;
        }

        // CFSTR_FILEDESCRIPTORW: describe one virtual file "image.png"
        if (pFE->cfFormat == cfFileDescriptor && (pFE->tymed & TYMED_HGLOBAL)) {
            size_t cb = offsetof(FILEGROUPDESCRIPTORW, fgd) + sizeof(FILEDESCRIPTORW);
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, cb);
            if (!h) {
                return E_OUTOFMEMORY;
            }
            auto* fgd = (FILEGROUPDESCRIPTORW*)GlobalLock(h);
            if (!fgd) {
                GlobalFree(h);
                return E_OUTOFMEMORY;
            }
            fgd->cItems = 1;
            fgd->fgd[0].dwFlags = FD_FILESIZE | FD_ATTRIBUTES;
            fgd->fgd[0].dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
            fgd->fgd[0].nFileSizeLow = (DWORD)pngSize;
            fgd->fgd[0].nFileSizeHigh = 0;
            wstr::BufSet(WStr(fgd->fgd[0].cFileName, MAX_PATH), WStrL(L"image.png"));
            GlobalUnlock(h);
            pMedium->tymed = TYMED_HGLOBAL;
            pMedium->hGlobal = h;
            pMedium->pUnkForRelease = nullptr;
            return S_OK;
        }

        // CFSTR_FILECONTENTS: provide the PNG data as an IStream or HGLOBAL
        if (pFE->cfFormat == cfFileContents && pFE->lindex == 0) {
            if (pFE->tymed & TYMED_HGLOBAL) {
                HGLOBAL hCopy = GlobalAlloc(GMEM_MOVEABLE, pngSize);
                if (!hCopy) {
                    return E_OUTOFMEMORY;
                }
                void* src = GlobalLock(hPngData);
                void* dst = GlobalLock(hCopy);
                if (!src || !dst) {
                    if (src) {
                        GlobalUnlock(hPngData);
                    }
                    if (dst) {
                        GlobalUnlock(hCopy);
                    }
                    GlobalFree(hCopy);
                    return E_OUTOFMEMORY;
                }
                memcpy(dst, src, pngSize);
                GlobalUnlock(hCopy);
                GlobalUnlock(hPngData);
                pMedium->tymed = TYMED_HGLOBAL;
                pMedium->hGlobal = hCopy;
                pMedium->pUnkForRelease = nullptr;
                return S_OK;
            }
            if (pFE->tymed & TYMED_ISTREAM) {
                IStream* stream = nullptr;
                HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
                if (FAILED(hr) || !stream) {
                    return E_OUTOFMEMORY;
                }
                void* src = GlobalLock(hPngData);
                if (!src) {
                    stream->Release();
                    return E_OUTOFMEMORY;
                }
                ULONG written = 0;
                stream->Write(src, (ULONG)pngSize, &written);
                GlobalUnlock(hPngData);
                LARGE_INTEGER zero{};
                stream->Seek(zero, STREAM_SEEK_SET, nullptr);
                pMedium->tymed = TYMED_ISTREAM;
                pMedium->pstm = stream;
                pMedium->pUnkForRelease = nullptr;
                return S_OK;
            }
        }

        if (pFE->cfFormat == cfPreferredDropEffect && (pFE->tymed & TYMED_HGLOBAL)) {
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
            if (!h) {
                return E_OUTOFMEMORY;
            }
            auto* effect = (DWORD*)GlobalLock(h);
            if (!effect) {
                GlobalFree(h);
                return E_OUTOFMEMORY;
            }
            *effect = DROPEFFECT_COPY;
            GlobalUnlock(h);
            pMedium->tymed = TYMED_HGLOBAL;
            pMedium->hGlobal = h;
            pMedium->pUnkForRelease = nullptr;
            return S_OK;
        }

        return DV_E_FORMATETC;
    }
    STDMETHODIMP GetDataHere(__unused FORMATETC* pFE, __unused STGMEDIUM* pMed) override { return E_NOTIMPL; }
    STDMETHODIMP QueryGetData(FORMATETC* pFE) override { return QueryFormatSupported(pFE) ? S_OK : DV_E_FORMATETC; }
    STDMETHODIMP GetCanonicalFormatEtc(__unused FORMATETC* pIn, FORMATETC* pOut) override {
        pOut->ptd = nullptr;
        return E_NOTIMPL;
    }
    STDMETHODIMP SetData(__unused FORMATETC* pFE, __unused STGMEDIUM* pMed, __unused BOOL fRelease) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP EnumFormatEtc(DWORD dwDirection, IEnumFORMATETC** ppEnum) override {
        if (!ppEnum) {
            return E_POINTER;
        }
        if (dwDirection != DATADIR_GET) {
            return E_NOTIMPL;
        }
        *ppEnum = new SimpleEnumFormatEtc(fmts, fmtCount);
        return S_OK;
    }
    STDMETHODIMP DAdvise(__unused FORMATETC* pFE, __unused DWORD advf, __unused IAdviseSink* pAdvSink,
                         __unused DWORD* pdwConn) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP DUnadvise(__unused DWORD dwConn) override { return E_NOTIMPL; }
    STDMETHODIMP EnumDAdvise(__unused IEnumSTATDATA** ppEnumAdvise) override { return E_NOTIMPL; }
};

// Longest edge of the proportional drag-out thumbnail (logical px; DPI-scaled).
constexpr int kDragImageThumbnailSize = 220;

// Proportional drag thumbnail (longest edge capped), Chrome-like.
// GDI+ scales the source (StretchBlt on some DIB/mapped bitmaps leaves pure white).
// Top-down 32bpp DIB with a 1px border so light pages stay visible. Caller owns HBITMAP.
static HBITMAP CreateProportionalDragThumbnail(HBITMAP src, int maxEdge) {
    if (!src || maxEdge < 16) {
        return nullptr;
    }
    BITMAP bm{};
    if (!GetObject(src, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        return nullptr;
    }
    int sw = bm.bmWidth;
    int sh = bm.bmHeight;
    int maxDim = sw > sh ? sw : sh;
    int dw = sw;
    int dh = sh;
    if (maxDim > maxEdge) {
        dw = (int)((i64)sw * maxEdge / maxDim);
        dh = (int)((i64)sh * maxEdge / maxDim);
        dw = std::max(dw, 1);
        dh = std::max(dh, 1);
    }

    Gdiplus::Bitmap srcGdip(src, nullptr);
    if (srcGdip.GetLastStatus() != Gdiplus::Ok) {
        return nullptr;
    }
    Gdiplus::Bitmap scaled(dw, dh, PixelFormat32bppARGB);
    if (scaled.GetLastStatus() != Gdiplus::Ok) {
        return nullptr;
    }
    {
        Gdiplus::Graphics g(&scaled);
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.Clear(Gdiplus::Color(255, 255, 255, 255));
        g.DrawImage(&srcGdip, 0, 0, dw, dh);
        Gdiplus::Pen border(Gdiplus::Color(255, 60, 60, 60), 1.0f);
        g.DrawRectangle(&border, 0, 0, dw - 1, dh - 1);
    }

    Gdiplus::BitmapData bd{};
    Gdiplus::Rect lockRc(0, 0, dw, dh);
    if (scaled.LockBits(&lockRc, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        return nullptr;
    }
    if (!bd.Scan0) {
        scaled.UnlockBits(&bd);
        return nullptr;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dw;
    bmi.bmiHeader.biHeight = -dh; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HBITMAP dib = screenDc ? CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (screenDc) {
        ReleaseDC(nullptr, screenDc);
    }
    if (!dib || !bits) {
        scaled.UnlockBits(&bd);
        if (dib) {
            DeleteObject(dib);
        }
        return nullptr;
    }

    auto* dst = (BYTE*)bits;
    const auto* srcRow = (const BYTE*)bd.Scan0;
    for (int y = 0; y < dh; y++) {
        const auto* s = srcRow + ((size_t)y * bd.Stride);
        auto* d = dst + ((size_t)y * dw * 4);
        for (int x = 0; x < dw; x++) {
            // GDI+ 32bppARGB is B,G,R,A in memory on Windows; full opacity
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = 0xFF;
            s += 4;
            d += 4;
        }
    }
    scaled.UnlockBits(&bd);
    return dib;
}

// Build an imagelist from the thumbnail for ImageList_BeginDrag.
// Takes ownership of hbmp (always destroyed before return).
static HIMAGELIST CreateDragImageList(HBITMAP hbmp) {
    if (!hbmp) {
        return nullptr;
    }
    BITMAP bm{};
    if (!GetObject(hbmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        DeleteObject(hbmp);
        return nullptr;
    }
    HIMAGELIST himl = ImageList_Create(bm.bmWidth, bm.bmHeight, ILC_COLOR32, 1, 1);
    if (!himl) {
        DeleteObject(hbmp);
        return nullptr;
    }
    int idx = ImageList_Add(himl, hbmp, nullptr);
    DeleteObject(hbmp);
    if (idx < 0) {
        ImageList_Destroy(himl);
        return nullptr;
    }
    return himl;
}

static void StartImageDragDrop(MainWindow* win) {
    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        return;
    }
    IPageElement* el = win->imageDragElement;
    if (!el) {
        return;
    }
    RenderedBitmap* rb = dm->GetEngine()->GetImageForPageElement(el);
    if (!rb) {
        return;
    }
    HBITMAP srcBmp = rb->GetBitmap();
    HGLOBAL hPng = EncodeBitmapToPngGlobal(srcBmp);
    if (!hPng) {
        delete rb;
        return;
    }

    ImageDataObject* dataObj = new ImageDataObject(hPng);

    int maxEdge = DpiScale(win->hwndCanvas, kDragImageThumbnailSize);
    POINT hot{0, 0};
    HIMAGELIST himl = nullptr;
    HBITMAP thumb = CreateProportionalDragThumbnail(srcBmp, maxEdge);
    if (thumb) {
        BITMAP tbm{};
        GetObject(thumb, sizeof(tbm), &tbm);
        hot.x = tbm.bmWidth / 2;
        hot.y = tbm.bmHeight / 2;
        if (win->imageDragPageNo > 0 && tbm.bmWidth > 0 && tbm.bmHeight > 0) {
            Rect screenRc = dm->CvtToScreen(win->imageDragPageNo, el->GetRect());
            if (screenRc.dx > 0 && screenRc.dy > 0) {
                int relX = win->dragStart.x - screenRc.x;
                int relY = win->dragStart.y - screenRc.y;
                relX = limitValue(relX, 0, screenRc.dx);
                relY = limitValue(relY, 0, screenRc.dy);
                hot.x = (int)((i64)relX * tbm.bmWidth / screenRc.dx);
                hot.y = (int)((i64)relY * tbm.bmHeight / screenRc.dy);
            }
        }
        himl = CreateDragImageList(thumb); // takes ownership of thumb
    }
    delete rb;

    ImageDropSource* dropSrc = himl ? new ImageDropSource(himl) : nullptr;
    TextDropSource* plainSrc = dropSrc ? nullptr : new TextDropSource();
    IDropSource* src = dropSrc ? (IDropSource*)dropSrc : (IDropSource*)plainSrc;

    if (dropSrc) {
        dropSrc->BeginImageListDrag(hot.x, hot.y);
    }

    DWORD dwEffect = 0;
    DoDragDrop(dataObj, src, DROPEFFECT_COPY, &dwEffect);

    if (dropSrc) {
        dropSrc->EndImageListDrag();
        dropSrc->Release();
    } else {
        plainSrc->Release();
    }
    FinishDragDrop(dataObj);
}

// Resize handle positions that used in resizing annotations
enum class ResizeHandle {
    None = 0,
    TopLeft,
    Top,
    TopRight,
    Right,
    BottomRight,
    Bottom,
    BottomLeft,
    Left
};

// Size of resize handle hit area (in pixels)
constexpr int kResizeHandleSize = 8;

// Smooth wheel scrolling: frame-rate–independent exponential chase of the
// target offset (common browser-style "lerp toward destination").
//
// Why not duration + ease-out restarted each tick? Restarting ease-out on every
// WM_MOUSEWHEEL re-peaks velocity each notch → visible stutter/pumping while
// spinning the wheel. Updating only the target keeps velocity continuous.
//
// Rate k (1/s): after ~200 ms we close ~95% of remaining (1-e^(-k*0.2)≈0.95).
static const double kSmoothScrollRate = 15.0;
// Snap when this close (pixels) so we do not crawl forever.
static const double kSmoothScrollSnapPx = 0.5;

// these can be global, as the mouse wheel can't affect more than one window at once
static int gDeltaPerLine = 0;
// set when WM_MOUSEWHEEL has been passed on (to prevent recursion)
static bool gWheelMsgRedirect = false;
static bool gInMouseWheelScroll = false;

static void StopSmoothScroll(MainWindow* win) {
    if (!win) {
        return;
    }
    KillTimer(win->hwndCanvas, kSmoothScrollTimerID);
    win->scrollAnimActive = false;
    if (win->scrollAnimHiResTimer) {
        timeEndPeriod(1);
        win->scrollAnimHiResTimer = false;
    }
}

// Set/update destination for smooth vertical scroll. Does not restart motion
// from scratch — mid-flight target changes keep continuous velocity.
static void StartOrUpdateSmoothScrollY(MainWindow* win, int targetY) {
    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        return;
    }
    int current = dm->yOffset();
    if (current == targetY && !win->scrollAnimActive) {
        return;
    }
    if (current == targetY && win->scrollAnimActive && fabs(win->scrollAnimY - (double)targetY) < kSmoothScrollSnapPx) {
        StopSmoothScroll(win);
        return;
    }

    win->scrollTargetY = targetY;
    if (!win->scrollAnimActive) {
        win->scrollAnimY = (double)current;
        win->scrollAnimLastTime = TimeGet();
        win->scrollAnimActive = true;
        // 1 ms timer resolution while animating so WM_TIMER is less jumpy
        // (default ~15.6 ms is a common source of stutter).
        if (!win->scrollAnimHiResTimer) {
            timeBeginPeriod(1);
            win->scrollAnimHiResTimer = true;
        }
        SetTimer(win->hwndCanvas, kSmoothScrollTimerID, USER_TIMER_MINIMUM, nullptr);
    }
    // If already active: only target changes; scrollAnimY keeps going.
}

void UpdateDeltaPerLine() {
    ULONG ulScrollLines;
    BOOL ok = SystemParametersInfo(SPI_GETWHEELSCROLLLINES, 0, &ulScrollLines, 0);
    if (!ok) {
        return;
    }
    // ulScrollLines usually equals 3 or 0 (for no scrolling) or -1 (for page scrolling)
    // WHEEL_DELTA equals 120, so gDeltaPerLine will be 40
    gDeltaPerLine = 0;
    if (ulScrollLines == (ULONG)-1) {
        gDeltaPerLine = -1;
    } else if (ulScrollLines != 0) {
        gDeltaPerLine = WHEEL_DELTA / ulScrollLines;
    }
    // logf("SPI_GETWHEELSCROLLLINES: ulScrollLines=%d, gDeltaPerLine=%d\n", (int)ulScrollLines, gDeltaPerLine);
}

///// methods needed for FixedPageUI canvases with document loaded /////

__unused static Str scrollMsgStr(USHORT msg) {
    switch (msg) {
        case SB_LINEDOWN:
            return StrL("SB_LINEDOWN");
        case SB_LINEUP:
            return StrL("SB_LINEUP");
        case SB_HALF_PAGEDOWN:
            return StrL("SB_HALF_PAGEDOWN");
        case SB_HALF_PAGEUP:
            return StrL("SB_HALF_PAGEUP");
        case SB_PAGEDOWN:
            return StrL("SB_PAGEDOWN");
        case SB_PAGEUP:
            return StrL("SB_PAGEUP");
        default:
            break;
    }
    return fmt("%d", (int)msg);
}

static void OnVScroll(MainWindow* win, WPARAM wp) {
    ReportIf(!win->AsFixed());

    // Use overlay state whenever overlay mode is on — including SmartInvisible
    // (auto-hidden). Requiring IsOverlayScrollbarVisible() left keyboard scroll
    // updating nPos with redraw=false, so the bar never reappeared (issue #5850).
    bool overlayMode = ScrollbarsUseOverlay();
    bool useOverlay = overlayMode && win->overlayScrollV;
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    if (useOverlay) {
        OverlayScrollbarGetInfo(win->overlayScrollV, &si);
    } else {
        GetScrollInfo(win->hwndCanvas, SB_VERT, &si);
    }

    USHORT msg = LOWORD(wp);
    // for next-file-in-folder tip: scroll intent after handling the action
    bool scrollDown = (msg == SB_LINEDOWN || msg == SB_PAGEDOWN || msg == SB_HALF_PAGEDOWN || msg == SB_BOTTOM);
    bool scrollUp = (msg == SB_LINEUP || msg == SB_PAGEUP || msg == SB_HALF_PAGEUP || msg == SB_TOP);
    auto* ctrl = win->ctrl;
    bool dmIsSinglePage = (ctrl->GetDisplayMode() == DisplayMode::SinglePage);
    // scrollbarInSinglePage is false by default
    // if true, we show scrollbar in single page mode and make its position correspond to page number, so user can
    // scroll through pages using scrollbar even in single page mode
    bool singlePageWithScrollbar = gGlobalPrefs->scrollbarInSinglePage && dmIsSinglePage;

    int lineHeight = DpiScale(win->hwndCanvas, 16);
    bool isFitPage = (kZoomFitPage == ctrl->GetZoomVirtual());
    if (!IsContinuous(ctrl->GetDisplayMode()) && isFitPage) {
        lineHeight = 1;
    }
    // logf("OnVscroll: msg=%s, min: %d, max: %d, nPage: %d, pos: %d, fit page: %d, lineHeight: %d,
    // singlePageWithScrollbar: %d\n", scrollMsgStr(msg), si.nMin,
    //      si.nMax, si.nPage, si.nPos, isFitPage ? 1 : 0, lineHeight, singlePageWithScrollbar);

    if (singlePageWithScrollbar) {
        // In SinglePage mode, scrollbar position directly corresponds to page number
        int targetPage = ctrl->CurrentPageNo();

        switch (msg) {
            case SB_TOP:
                targetPage = 1;
                break;
            case SB_BOTTOM:
                targetPage = ctrl->PageCount();
                break;
            case SB_LINEUP:
                targetPage = std::max(1, targetPage - 1);
                break;
            case SB_LINEDOWN:
                targetPage = std::min(ctrl->PageCount(), targetPage + 1);
                break;
            case SB_HALF_PAGEUP:
                targetPage = std::max(1, targetPage - 1);
                break;
            case SB_HALF_PAGEDOWN:
                targetPage = std::min(ctrl->PageCount(), targetPage + 1);
                break;
            case SB_PAGEUP:
                targetPage = std::max(1, targetPage - 1);
                break;
            case SB_PAGEDOWN:
                targetPage = std::min(ctrl->PageCount(), targetPage + 1);
                break;
            case SB_THUMBTRACK:
                targetPage = si.nTrackPos + 1;
                break;
            default:
                break;
        }

        // Navigate to the target page
        if (targetPage != ctrl->CurrentPageNo()) {
            ctrl->GoToPage(targetPage, true);
            ReadAloudOnUserViewChanged(win);
        }
        if (scrollDown || scrollUp) {
            OnDocumentVerticalScrollIntent(win, scrollDown);
        }
        return;
    }

    // Original logic for other display modes

    bool smoothWheel = gGlobalPrefs->smoothScroll && gInMouseWheelScroll;
    // While a smooth scroll is in flight the animation moves the view a bit at a
    // time, and ScrollYTo -> UpdateScrollbars keeps nPos on that lagging
    // position. Stepping from it discards the distance still to be travelled, so
    // a fast stream of wheel events (touchpads send many small ones) advances
    // only a fraction of what the same events do with SmoothScroll off
    // (issue #5857). Step from the pending target instead, so wheel events
    // accumulate the same total distance either way.
    if (smoothWheel && win->scrollAnimActive) {
        si.nPos = win->scrollTargetY;
    }

    int currPos = si.nPos;
    int halfPage = (int)si.nPage / 2;
    switch (msg) {
        case SB_TOP:
            si.nPos = si.nMin;
            break;
        case SB_BOTTOM:
            si.nPos = si.nMax;

            break;
        case SB_LINEUP:
            si.nPos -= lineHeight;
            break;
        case SB_LINEDOWN:
            si.nPos += lineHeight;
            break;
        case SB_HALF_PAGEUP:
            si.nPos -= halfPage;
            break;
        case SB_HALF_PAGEDOWN:
            si.nPos += halfPage;
            break;
        case SB_PAGEUP:
            si.nPos -= (int)si.nPage;
            break;
        case SB_PAGEDOWN:
            si.nPos += (int)si.nPage;
            break;
        case SB_THUMBTRACK:
            si.nPos = si.nTrackPos;
            break;
        default:
            break;
    }
    // logf("OnVScroll: nPos: %d\n", si.nPos);

    // Set the position and then retrieve it.  Due to adjustments
    // by Windows it may not be the same as the value set.
    si.fMask = SIF_POS;
    bool showScrollbar = !ScrollbarsAreHidden();
    BOOL showWinScrollbar = showScrollbar && !overlayMode;
    BOOL showOverScrollbar = showScrollbar && useOverlay;
    if (smoothWheel) {
        // Don't hand the target to the scrollbar: the thumb would jump ahead of
        // the view and be pulled back by the next animation tick (which updates
        // it via ScrollYTo -> UpdateScrollbars as the view actually moves).
        // Clamp the way SetScrollInfo would have, so the target stays in range.
        int maxPos = si.nMax - (int)si.nPage + 1;
        si.nPos = limitValue(si.nPos, si.nMin, std::max(si.nMin, maxPos));
        // Still reveal the thin smart bar on wheel input (without moving the
        // thumb to the pending target). Mouse-move tracking alone is not enough
        // when the user scrolls with the wheel while the cursor is still (#5859).
        if (showOverScrollbar) {
            OverlayScrollbarNotifyScroll(win->overlayScrollV);
        }
    } else {
        SetScrollInfo(win->hwndCanvas, SB_VERT, &si, showWinScrollbar);
        GetScrollInfo(win->hwndCanvas, SB_VERT, &si);
        if (showOverScrollbar) {
            OverlayScrollbarSetInfo(win->overlayScrollV, &si, TRUE);
        }
    }

    // If the position has changed or we're dealing with a touchpad scroll event,
    // scroll the window and update it
    if (si.nPos != currPos || msg == SB_THUMBTRACK) {
        if (smoothWheel) {
            StartOrUpdateSmoothScrollY(win, si.nPos);
        } else {
            // Keyboard / scrollbar / programmatic scroll, or SmoothScroll off: apply immediately.
            StopSmoothScroll(win);
            win->AsFixed()->ScrollYTo(si.nPos);
            ReadAloudOnUserViewChanged(win);
        }
    }
    if (scrollDown || scrollUp) {
        OnDocumentVerticalScrollIntent(win, scrollDown);
    }
}

static void OnHScroll(MainWindow* win, WPARAM wp) {
    ReportIf(!win->AsFixed());

    bool overlayMode = ScrollbarsUseOverlay();
    bool useOverlay = overlayMode && win->overlayScrollH;
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    if (useOverlay) {
        OverlayScrollbarGetInfo(win->overlayScrollH, &si);
    } else {
        GetScrollInfo(win->hwndCanvas, SB_HORZ, &si);
    }

    int currPos = si.nPos;
    USHORT msg = LOWORD(wp);
    switch (msg) {
        case SB_LEFT:
            si.nPos = si.nMin;
            break;
        case SB_RIGHT:
            si.nPos = si.nMax;
            break;
        case SB_LINELEFT:
            si.nPos -= DpiScale(win->hwndCanvas, 16);
            break;
        case SB_LINERIGHT:
            si.nPos += DpiScale(win->hwndCanvas, 16);
            break;
        case SB_PAGELEFT:
            si.nPos -= (int)si.nPage;
            break;
        case SB_PAGERIGHT:
            si.nPos += (int)si.nPage;
            break;
        case SB_THUMBTRACK:
            si.nPos = si.nTrackPos;
            break;
        default:
            break;
    }

    // Set the position and then retrieve it.  Due to adjustments
    // by Windows it may not be the same as the value set.
    si.fMask = SIF_POS;
    SetScrollInfo(win->hwndCanvas, SB_HORZ, &si, !overlayMode);
    GetScrollInfo(win->hwndCanvas, SB_HORZ, &si);
    if (useOverlay) {
        OverlayScrollbarSetInfo(win->overlayScrollH, &si, TRUE);
    }

    // If the position has changed or we're dealing with a touchpad scroll event,
    // scroll the window and update it
    if (si.nPos != currPos || msg == SB_THUMBTRACK) {
        win->AsFixed()->ScrollXTo(si.nPos);
        ReadAloudOnUserViewChanged(win);
    }
}

static void DrawMovePattern(MainWindow* win, Point pt, Size size) {
    HWND hwnd = win->hwndCanvas;
    HDC hdc = GetDC(hwnd);
    auto [x, y] = pt;
    auto [dx, dy] = size;
    x += win->annotationBeingMovedOffset.x;
    y += win->annotationBeingMovedOffset.y;
    SetBrushOrgEx(hdc, x, y, nullptr);
    HBRUSH hbrushOld = (HBRUSH)SelectObject(hdc, win->brMovePattern);
    PatBlt(hdc, x, y, dx, dy, PATINVERT);
    SelectObject(hdc, hbrushOld);
    ReleaseDC(hwnd, hdc);
}

static void StartMouseDrag(MainWindow* win, int x, int y, bool right = false) {
    SetCapture(win->hwndCanvas);
    win->mouseAction = MouseAction::Dragging;
    win->dragRightClick = right;
    win->dragPrevPos = Point(x, y);
    if (GetCursor() && !SetLaserPointerCursor(win)) {
        SetCursor(gCursorDrag);
    }
}

// Get the resize handle at the given point for the selected annotation
static ResizeHandle GetResizeHandleAt(MainWindow* win, Point pt, Annotation* annot) {
    if (!annot) {
        return ResizeHandle::None;
    }

    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        return ResizeHandle::None;
    }

    int pageNo = annot->pageNo;
    if (!dm->PageVisible(pageNo)) {
        return ResizeHandle::None;
    }

    Rect rect = dm->CvtToScreen(pageNo, GetRect(annot));
    int hs = kResizeHandleSize;

    bool nearLeft = pt.x >= rect.x - hs && pt.x <= rect.x + hs;
    bool nearRight = pt.x >= rect.x + rect.dx - hs && pt.x <= rect.x + rect.dx + hs;
    bool nearTop = pt.y >= rect.y - hs && pt.y <= rect.y + hs;
    bool nearBottom = pt.y >= rect.y + rect.dy - hs && pt.y <= rect.y + rect.dy + hs;
    bool betweenX = pt.x >= rect.x + hs && pt.x <= rect.x + rect.dx - hs;
    bool betweenY = pt.y >= rect.y + hs && pt.y <= rect.y + rect.dy - hs;

    // clang-format off
    // corners have priority over edges
    if (nearLeft  && nearTop)    return ResizeHandle::TopLeft;
    if (nearRight && nearTop)    return ResizeHandle::TopRight;
    if (nearRight && nearBottom) return ResizeHandle::BottomRight;
    if (nearLeft  && nearBottom) return ResizeHandle::BottomLeft;
    // edges
    if (betweenX  && nearTop)    return ResizeHandle::Top;
    if (nearRight && betweenY)   return ResizeHandle::Right;
    if (betweenX  && nearBottom) return ResizeHandle::Bottom;
    if (nearLeft  && betweenY)   return ResizeHandle::Left;
    // clang-format on

    return ResizeHandle::None;
}

// Get the appropriate cursor for a resize handle
static LPWSTR GetCursorForResizeHandle(ResizeHandle handle) {
    switch (handle) {
        case ResizeHandle::TopLeft:
        case ResizeHandle::BottomRight:
            return IDC_SIZENWSE;
        case ResizeHandle::TopRight:
        case ResizeHandle::BottomLeft:
            return IDC_SIZENESW;
        case ResizeHandle::Top:
        case ResizeHandle::Bottom:
            return IDC_SIZENS;
        case ResizeHandle::Left:
        case ResizeHandle::Right:
            return IDC_SIZEWE;
        default:
            return IDC_ARROW;
    }
}

// Get the resize handle at the given point for the page-crop bounding box
// Inverse-rotate screen pt into box-local (axis-aligned) page frame, then run the
// same axis-aligned handle hit-test as R8. Returns which handle in LOCAL space.
// (boxPage is fitz page space y-down; cropAngle is screen/fitz deg y-down).
static ResizeHandle GetCropResizeHandleAt(MainWindow* win, Point pt, RectF boxPage, int pageNo) {
    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        return ResizeHandle::None;
    }
    const float PI = 3.14159265358979323846f;
    // screen pt -> page space
    Rect screenPt{pt.x, pt.y, 1, 1};
    RectF pagePt = dm->CvtFromScreen(screenPt, pageNo);
    float cx = boxPage.x + boxPage.dx * 0.5f;
    float cy = boxPage.y + boxPage.dy * 0.5f;
    float rad = win->archTools.cropAngle * PI / 180.0f;
    float cosA = cosf(rad), sinA = sinf(rad);
    // rotate by -theta into local frame: x' = cos*dx + sin*dy ; y' = -sin*dx + cos*dy
    float dx = pagePt.x - cx, dy = pagePt.y - cy;
    float lx = cx + cosA * dx + sinA * dy;
    float ly = cy - sinA * dx + cosA * dy;
    // tolerance: screen handle half-size converted to page units (approx uniform)
    RectF tolX = dm->CvtFromScreen(Rect{(int)(pt.x + kResizeHandleSize), pt.y, 1, 1}, pageNo);
    float tol = fabsf(tolX.x - pagePt.x);
    if (tol < 1.0f) tol = (float)kResizeHandleSize;
    RectF r = boxPage; // axis-aligned local rect [x, y, w, h]
    bool nearLeft = lx >= r.x - tol && lx <= r.x + tol;
    bool nearRight = lx >= r.x + r.dx - tol && lx <= r.x + r.dx + tol;
    bool nearTop = ly >= r.y - tol && ly <= r.y + tol;
    bool nearBottom = ly >= r.y + r.dy - tol && ly <= r.y + r.dy + tol;
    bool betweenX = lx >= r.x + tol && lx <= r.x + r.dx - tol;
    bool betweenY = ly >= r.y + tol && ly <= r.y + r.dy - tol;
    if (nearLeft && nearTop) return ResizeHandle::TopLeft;
    if (nearRight && nearTop) return ResizeHandle::TopRight;
    if (nearRight && nearBottom) return ResizeHandle::BottomRight;
    if (nearLeft && nearBottom) return ResizeHandle::BottomLeft;
    if (betweenX && nearTop) return ResizeHandle::Top;
    if (nearRight && betweenY) return ResizeHandle::Right;
    if (betweenX && nearBottom) return ResizeHandle::Bottom;
    if (nearLeft && betweenY) return ResizeHandle::Left;
    return ResizeHandle::None;
}

// Rotate grip: circle drawn just below the bottom-edge-midpoint handle (local point
// (0, +h/2 + offset), transformed by R(cropAngle) about the box center). All grip math is
// done in SCREEN space so the offset/radius stay constant in px regardless of zoom; screen
// and page axes share orientation (both y-down), so the local v axis direction is identical.
constexpr int kCropRotateGripOffsetPx = 20; // px below bottom edge midpoint along local +v axis
constexpr int kCropRotateGripRadiusPx = 7;  // hit radius (paint radius 6 + slop)

// Screen position of the rotate grip for the given box (bottom edge midpoint + offset along
// the local height axis). Used by paint + hit-test.
static Point GetCropRotateGripScreen(MainWindow* win, RectF boxPage, int pageNo) {
    DisplayModel* dm = win->AsFixed();
    const float PI = 3.14159265358979323846f;
    float halfH = boxPage.dy * 0.5f;
    float rad = win->archTools.cropAngle * PI / 180.0f;
    float cosA = cosf(rad), sinA = sinf(rad);
    float vx = -sinA, vy = cosA; // local +v axis (height axis) in page/screen space
    PointF midPage{boxPage.x + boxPage.dx * 0.5f + vx * halfH, boxPage.y + boxPage.dy * 0.5f + vy * halfH};
    Point mid = dm->CvtToScreen(pageNo, midPage);
    return Point{mid.x + (int)(vx * kCropRotateGripOffsetPx), mid.y + (int)(vy * kCropRotateGripOffsetPx)};
}

// Hit-test the rotate grip circle (screen-space distance check).
static bool CropRotateGripHit(MainWindow* win, Point pt, RectF boxPage, int pageNo) {
    Point g = GetCropRotateGripScreen(win, boxPage, pageNo);
    float dx = (float)(pt.x - g.x), dy = (float)(pt.y - g.y);
    return (dx * dx + dy * dy) <= (float)(kCropRotateGripRadiusPx * kCropRotateGripRadiusPx);
}

// Compute the resized/moved crop box from the drag delta. Resize deltas are
// inverse-rotated into the box-local (axis-aligned) frame so width/height adjust
// along the box's own axes; interior move translates in page space. Clamped to
// the page mediabox and a 20x20 page-unit min size.
static RectF CalculateCropResizedRect(MainWindow* win, int x, int y) {
    DisplayModel* dm = win->AsFixed();
    int pageNo = dm->CurrentPageNo();
    Rect screenPt{x, y, 1, 1};
    RectF pagePt = dm->CvtFromScreen(screenPt, pageNo);
    RectF orig = win->archTools.cropBboxStartPage;
    Rect startScreen{win->dragStart.x, win->dragStart.y, 1, 1};
    RectF startPage = dm->CvtFromScreen(startScreen, pageNo);
    float deltaX = pagePt.x - startPage.x;
    float deltaY = pagePt.y - startPage.y;
    // inverse-rotate delta into box-local frame (R(-theta))
    const float PI = 3.14159265358979323846f;
    float rad = win->archTools.cropAngle * PI / 180.0f;
    float cosA = cosf(rad), sinA = sinf(rad);
    float dlx = cosA * deltaX + sinA * deltaY;  // along local x (width) axis
    float dly = -sinA * deltaX + cosA * deltaY; // along local y (height) axis
    RectF r = orig;
    auto handle = (ResizeHandle)win->archTools.cropResizeHandle;
    bool moveLeft =
        handle == ResizeHandle::TopLeft || handle == ResizeHandle::Left || handle == ResizeHandle::BottomLeft;
    bool moveRight =
        handle == ResizeHandle::TopRight || handle == ResizeHandle::Right || handle == ResizeHandle::BottomRight;
    bool moveTop = handle == ResizeHandle::TopLeft || handle == ResizeHandle::Top || handle == ResizeHandle::TopRight;
    bool moveBottom =
        handle == ResizeHandle::BottomLeft || handle == ResizeHandle::Bottom || handle == ResizeHandle::BottomRight;
    const float kMinSize = 20.0f;
    bool isCorner = (handle == ResizeHandle::TopLeft || handle == ResizeHandle::TopRight ||
                     handle == ResizeHandle::BottomLeft || handle == ResizeHandle::BottomRight);
    if (isCorner) {
        // Proportional corner resize: dominant local axis wins; the other axis follows with
        // the box's local w/h aspect ratio (dw = du, dh = du * h/w). The opposite corner stays
        // anchored via the shared anchor-shift block below (it works off r.dx/r.dy deltas).
        float gu = moveRight ? dlx : -dlx;  // width growth (positive = growing)
        float gv = moveBottom ? dly : -dly; // height growth (positive = growing)
        float du = fabsf(gu) >= fabsf(gv) ? gu : gv;
        float aspect = orig.dy / orig.dx; // h/w
        float newW = orig.dx + du;
        if (newW < kMinSize) {
            newW = kMinSize;
        }
        float newH = newW * aspect;
        if (newH < kMinSize) {
            newH = kMinSize;
            newW = newH / aspect;
        }
        r.dx = newW;
        r.dy = newH;
        if (moveLeft) {
            r.x = orig.x + orig.dx - newW;
        }
        if (moveTop) {
            r.y = orig.y + orig.dy - newH;
        }
    } else {
        if (moveLeft) {
            r.x = orig.x + dlx;
            r.dx = orig.dx - dlx;
            if (r.dx < kMinSize) {
                r.x = orig.x + orig.dx - kMinSize;
                r.dx = kMinSize;
            }
        }
        if (moveRight) {
            r.dx = orig.dx + dlx;
            r.dx = std::max(r.dx, kMinSize);
        }
        if (moveTop) {
            r.y = orig.y + dly;
            r.dy = orig.dy - dly;
            if (r.dy < kMinSize) {
                r.y = orig.y + orig.dy - kMinSize;
                r.dy = kMinSize;
            }
        }
        if (moveBottom) {
            r.dy = orig.dy + dly;
            r.dy = std::max(r.dy, kMinSize);
        }
    }
    if (handle != ResizeHandle::None) {
        // Rotated box: keep the OPPOSITE local edge/corner anchored. The local
        // axes are u=(cosA,sinA) (width) and v=(-sinA,cosA) (height) in page space.
        // Resizing only edits w/h; without shifting the box center along u/v by
        // half the size delta, the center moves along page axes and the box
        // shrinks/grows from the wrong edge (bug: opposite edge floats).
        float cx0 = orig.x + orig.dx * 0.5f, cy0 = orig.y + orig.dy * 0.5f;
        float duU = r.dx - orig.dx, duV = r.dy - orig.dy;
        float su = (moveRight ? duU : (moveLeft ? -duU : 0.0f)) * 0.5f;
        float sv = (moveBottom ? duV : (moveTop ? -duV : 0.0f)) * 0.5f;
        float ncx = cx0 + su * cosA - sv * sinA;
        float ncy = cy0 + su * sinA + sv * cosA;
        r.x = ncx - r.dx * 0.5f;
        r.y = ncy - r.dy * 0.5f;
    }
    if (handle == ResizeHandle::None) {
        // Interior drag: translate the whole box in page space (rotation-invariant).
        r.x = orig.x + deltaX;
        r.y = orig.y + deltaY;
    }
    // Clamp to the page mediabox (page space).
    RectF mb = dm->GetEngine()->PageMediabox(pageNo);
    if (r.x < mb.x) r.x = mb.x;
    if (r.y < mb.y) r.y = mb.y;
    if (r.Right() > mb.Right()) r.x = mb.Right() - r.dx;
    if (r.Bottom() > mb.Bottom()) r.y = mb.Bottom() - r.dy;
    if (r.dx < kMinSize) r.dx = kMinSize;
    if (r.dy < kMinSize) r.dy = kMinSize;
    LogInfo("[crop] resize: handle=%d dlx=%.1f dly=%.1f rect=%.1f,%.1f,%.1f,%.1f angle=%.1f\n", (int)handle, dlx, dly,
            r.x, r.y, r.dx, r.dy, win->archTools.cropAngle);
    return r;
}

// return true if this was annotation dragging
static bool StopDraggingAnnotation(MainWindow* win, int x, int y, bool aborted) {
    Annotation* annot = win->annotationBeingDragged;
    if (!annot) {
        return false;
    }
    DrawMovePattern(win, win->dragPrevPos, win->annotationBeingMovedSize);

    win->annotationBeingDragged = nullptr;
    if (aborted) {
        return true;
    }

    DisplayModel* dm = win->AsFixed();
    x += win->annotationBeingMovedOffset.x;
    y += win->annotationBeingMovedOffset.y;
    Point pt{x, y};
    int pageNo = dm->GetPageNoByPoint(pt);
    // we can only move annotation within the same page
    if (pageNo == PageNo(annot)) {
        Rect rScreen{x, y, 1, 1};
        RectF r = dm->CvtFromScreen(rScreen, pageNo);
        RectF ar = GetRect(annot);
        r.dx = ar.dx;
        r.dy = ar.dy;
        // logf("prev rect: x=%.2f, y=%.2f, dx=%.2f, dy=%.2f\n", ar.x, ar.y, ar.dx, ar.dy);
        // logf(" new rect: x=%.2f, y=%.2f, dx=%.2f, dy=%.2f\n", r.x, r.y, r.dx, r.dy);
        SetRect(annot, r);
        NotifyAnnotationsChanged(win->CurrentTab()->editAnnotsWindow);
        MainWindowRerender(win);
        ToolbarUpdateStateForWindow(win, true);
    }
    return true;
}

static void StopMouseDrag(MainWindow* win, int x, int y, bool aborted) {
    if (GetCapture() != win->hwndCanvas) {
        return;
    }

    if (GetCursor()) {
        SetCanvasCursor(win, IDC_ARROW);
    }
    ReleaseCapture();

    if (StopDraggingAnnotation(win, x, y, aborted)) {
        return;
    }

    if (aborted) {
        return;
    }

    Size drag(x - win->dragPrevPos.x, y - win->dragPrevPos.y);
    win->MoveDocBy(drag.dx, -2 * drag.dy);
}

void CancelDrag(MainWindow* win) {
    auto pt = win->dragPrevPos;
    auto [x, y] = pt;
    StopMouseDrag(win, x, y, true);
    win->mouseAction = MouseAction::None;
    win->linkOnLastButtonDown = nullptr;
    win->annotationBeingDragged = nullptr;
    win->annotationBeingResized = false;
    SetCanvasCursor(win, IDC_ARROW);
}

bool IsDragDistance(int x1, int x2, int y1, int y2) {
    int dx = abs(x1 - x2);
    int dragDx = GetSystemMetrics(SM_CXDRAG);
    if (dx > dragDx) {
        return true;
    }

    int dy = abs(y1 - y2);
    int dragDy = GetSystemMetrics(SM_CYDRAG);
    return dy > dragDy;
}

// Forward declaration
static RectF CalculateResizedRect(MainWindow* win, int x, int y);
static void FinalizeArchMeasurement(MainWindow* win, DisplayModel* dm, int pageNo);
static void FinalizeArchRadius(MainWindow* win, int pageNo);
static void FinalizeArchReferenceLine(MainWindow* win, int pageNo);
static void FinalizeAlign(MainWindow* win, DisplayModel* dm, int pageNo);
// CaptureToolExecute is declared in Canvas.h and defined in SumatraPDF.cpp.

// --- touch text selection (issue #538) --------------------------------------
// Everything here logs under "touch:" so a session on a real touchscreen can be
// read back from the log (run with -log -log-to-file <path>).

// How long a finger has to hold still before it counts as a long press. The
// gesture engine only reports a contact once it has decided it is a pan, and
// the finger drifts while settling, so this is measured from when it comes to
// rest rather than from touch-down -- which leaves a lot less time than the
// second or so Windows' own press-and-hold takes.
constexpr DWORD kTouchLongPressMs = 300;

// How far from the word the press may land and still count as meaning it.
constexpr int kTouchLongPressMaxDistDip = 40;

// How long after a finger leaves the glass mouse moves are still assumed to be
// echoes of that touch rather than someone reaching for the mouse.
constexpr DWORD kTouchMouseTakeoverMs = 1000;

// Mouse messages Windows synthesizes from a finger or a pen carry this
// signature in the extra info; a real mouse doesn't.
static bool IsMouseMessageFromTouch() {
    constexpr ULONG_PTR kSignatureMask = 0xFFFFFF00;
    constexpr ULONG_PTR kPenOrTouchSignature = 0xFF515700;
    auto extra = (ULONG_PTR)GetMessageExtraInfo();
    return (extra & kSignatureMask) == kPenOrTouchSignature;
}

static Str TouchSelHandleName(TouchSelHandle h) {
    switch (h) {
        case TouchSelHandle::Start:
            return StrL("start");
        case TouchSelHandle::End:
            return StrL("end");
        default:
            return StrL("none");
    }
}

// Dragging a touch selection handle: the other end stays put and the selection
// is extended from it to wherever the finger is now.
static void DragTouchSelHandle(MainWindow* win, int x, int y) {
    DisplayModel* dm = win->AsFixed();
    if (!dm || !dm->textSelection) {
        return;
    }
    // aim at the text the handle belongs to, not at the fingertip below it
    int handleDy = DpiScale(win->hwndCanvas, 8);
    Point pt(x, y - handleDy);
    int pageNo = dm->GetPageNoByPoint(pt);
    if (!win->ctrl->ValidPageNo(pageNo)) {
        logf("touch: DragTouchSelHandle at %d,%d: no page there\n", x, y);
        return;
    }
    int fromPage, fromGlyph, toPage, toGlyph;
    dm->textSelection->GetGlyphRange(&fromPage, &fromGlyph, &toPage, &toGlyph);
    // anchor on the end that isn't moving
    if (win->selection.touchSelDragging == TouchSelHandle::Start) {
        dm->textSelection->StartAt(toPage, toGlyph);
    } else {
        dm->textSelection->StartAt(fromPage, fromGlyph);
    }
    PointF ptf = dm->CvtFromScreen(pt, pageNo);
    dm->textSelection->SelectUpTo(dm->VirtualToPhysical(pageNo), ptf.x, ptf.y);

    DeleteOldSelectionInfo(win, false);
    WindowTab* tab = win->CurrentTab();
    tab->selectionOnPage = SelectionOnPage::FromTextSelect(&dm->textSelection->result);
    win->selection.showSelection = tab->selectionOnPage != nullptr;
    ScheduleRepaint(win, 0);
}

// A long press over a word selects it and puts a drag handle under each end.
// Returns true when it handled the press, i.e. the context menu should not
// open. x, y are canvas coordinates.
static bool OnTouchLongPress(MainWindow* win, int x, int y) {
    DisplayModel* dm = win->AsFixed();
    logf("touch: long press at %d,%d, dm=%d\n", x, y, (int)(dm != nullptr));
    if (!dm || !dm->textSelection) {
        return false;
    }
    Point pt(x, y);
    int pageNo = dm->GetPageNoByPoint(pt);
    logf("touch: long press overText=%d pageNo=%d\n", (int)dm->IsOverText(pt), pageNo);
    if (!win->ctrl->ValidPageNo(pageNo)) {
        return false;
    }
    // a long press replaces whatever a stray drag may have started
    if (win->mouseAction != MouseAction::None) {
        logf("touch: long press cancelling mouseAction=%d\n", (int)win->mouseAction);
        win->mouseAction = MouseAction::None;
        win->dragStartPending = false;
        win->selection.selectingByWord = false;
        if (GetCapture() == win->hwndCanvas) {
            ReleaseCapture();
        }
        KillTimer(win->hwndCanvas, SMOOTHSCROLL_TIMER_ID);
    }

    PointF ptf = dm->CvtFromScreen(pt, pageNo);
    dm->textSelection->SelectWordAt(dm->VirtualToPhysical(pageNo), ptf.x, ptf.y);

    DeleteOldSelectionInfo(win, false);
    WindowTab* tab = win->CurrentTab();
    tab->selectionOnPage = SelectionOnPage::FromTextSelect(&dm->textSelection->result);
    int nRects = tab->selectionOnPage ? len(*tab->selectionOnPage) : 0;
    logf("touch: long press selected %d rect(s)\n", nRects);
    if (nRects == 0) {
        return false;
    }
    // SelectWordAt() snaps to the nearest glyph, which is what a fingertip
    // needs -- it is far bigger than a letter and IsOverText() rejects most
    // presses that plainly meant a word. The nearest word can be anywhere on
    // the page though, so it only counts if the press landed near it.
    Rect wordRc = (*tab->selectionOnPage)[0].GetRect(dm);
    for (SelectionOnPage& s : *tab->selectionOnPage) {
        wordRc = wordRc.Union(s.GetRect(dm));
    }
    int maxDist = DpiScale(win->hwndCanvas, kTouchLongPressMaxDistDip);
    Rect nearRc = wordRc;
    nearRc.Inflate(maxDist, maxDist);
    if (!nearRc.Contains(pt)) {
        logf("touch: nearest word at %d,%d %dx%d is too far from %d,%d, ignoring\n", wordRc.x, wordRc.y, wordRc.dx,
             wordRc.dy, x, y);
        DeleteOldSelectionInfo(win, true);
        return false;
    }
    win->selection.showSelection = true;
    win->selection.touchSelHandles = true;
    win->selection.touchSelDragging = TouchSelHandle::None;
    ScheduleRepaint(win, 0);
    return true;
}

// Arch Tools: snap screen point to vector segments
static PointF ArchSnapScreenPoint(MainWindow* win, DisplayModel* dm, int pageNo, Point screenPt) {
    if (!win->archTools.snap) {
        return dm->CvtFromScreen(screenPt, pageNo);
    }
    ArchSnapResult snap = ArchSnapToVector(dm, pageNo, (float)screenPt.x, (float)screenPt.y, 8.0f);
    if (snap.snapped) {
        return PointF{snap.pageX, snap.pageY};
    }
    return dm->CvtFromScreen(screenPt, pageNo);
}

// Screen-space info about one page's two draggable trim config lines (top/
// bottom margin): the line y positions plus the page origin, zoom, mediabox
// size and active trim-top reference used to derive them. Shared by the drag
// hit-test, the drag move and the paint overlay so the copies of the math can
// never drift apart.
struct TrimLineInfo {
    int topLineY = 0;
    int bottomLineY = 0;
    Point tl{};
    float zoom = 0;
    float mbDx = 0;
    float mbDy = 0;
    int tRef = 0;
};

// One visible, grabbable red line: which margin it is, its screen y and the
// virtual page (plus that page's geometry) it belongs to.
struct TrimLineCand {
    int kind = 0;  // 1 = top margin line, 2 = bottom margin line
    int y = 0;     // screen y of the line
    int vPage = 0; // virtual page the line belongs to
    TrimLineInfo info{};
};

static void TrimComputeLineInfoForPage(MainWindow* win, DisplayModel* dm, int pageNo, TrimLineInfo* out) {
    RectF mb = dm->GetEngine()->PageMediabox(dm->VirtualToPhysical(pageNo));
    float zoom = dm->GetZoomReal(pageNo);
    Point tl = dm->CvtToScreen(pageNo, PointF(0, 0));
    int tRef = dm->marginTrimEnabled ? dm->trimTop : 0;
    out->tl = tl;
    out->zoom = zoom;
    out->mbDx = mb.dx;
    out->mbDy = mb.dy;
    out->tRef = tRef;
    out->topLineY = tl.y + (int)(((float)win->trimConfigTop - (float)tRef) * zoom);
    out->bottomLineY = tl.y + (int)((mb.dy - (float)win->trimConfigBottom - (float)tRef) * zoom);
}

// Collect the trim lines that are visible in the viewport, for the current
// page and (in continuous modes) its neighbors. A line is collected when its
// screen y falls inside the viewport, which is exactly the user's context
// rule: near the current page's top, the previous page's bottom line shows
// next to the current top line; near the bottom, the next page's top line
// shows next to the current bottom line; a fully visible page shows its own
// two lines.
static int TrimCollectVisibleLines(MainWindow* win, DisplayModel* dm, TrimLineCand* out, int maxOut) {
    int vh = dm->GetViewPort().dy;
    bool continuous = IsContinuous(dm->GetDisplayMode());
    int cur = dm->CurrentPageNo();
    int n = 0;
    for (int off = -2; off <= 2; off++) {
        int pageNo = cur + off;
        if (!dm->ValidPageNo(pageNo)) {
            continue;
        }
        if (off != 0 && !continuous) {
            continue; // neighbors can't be on screen in single-page modes
        }
        TrimLineInfo ti;
        TrimComputeLineInfoForPage(win, dm, pageNo, &ti);
        if (ti.topLineY >= 0 && ti.topLineY <= vh && n < maxOut) {
            out[n].kind = 1;
            out[n].y = ti.topLineY;
            out[n].vPage = pageNo;
            out[n].info = ti;
            n++;
        }
        if (ti.bottomLineY >= 0 && ti.bottomLineY <= vh && n < maxOut) {
            out[n].kind = 2;
            out[n].y = ti.bottomLineY;
            out[n].vPage = pageNo;
            out[n].info = ti;
            n++;
        }
    }
    return n;
}

static void OnMouseMove(MainWindow* win, int x, int y, WPARAM key) {
    // Track mouse position for erase mode overlay
    win->archTools.mousePos = Point{x, y};
    // TUMATRA-FORK(s64-R9f): align owns clicks on scanned pages — while Crop Align is
    // active, image-drag/capture/trim drags started before it was toggled must not
    // hijack the move stream.
    const bool alignMode = gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 5;
    // TUMATRA-FORK(s64-R9i): crop owns the move stream on scanned pages too (toolMode==6)
    const bool cropMode = gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 6;

    // Capture tool: live-update the drag rect in PAGE coords while dragging,
    // so the preview survives pan/zoom (point1/point2 arch semantics).
    if (!alignMode && !cropMode && win->captureTool.on && win->mouseAction == MouseAction::Dragging && win->AsFixed()) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = win->captureTool.pageNo; // rect belongs to the page it started on
        if (!dm->ValidPageNo(pageNo)) pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo)) {
            PointF p1page = dm->CvtFromScreen(win->captureTool.dragStart, pageNo);
            PointF p2page = dm->CvtFromScreen(Point{x, y}, pageNo);
            float x0 = std::min(p1page.x, p2page.x);
            float y0 = std::min(p1page.y, p2page.y);
            float x1 = std::max(p1page.x, p2page.x);
            float y1 = std::max(p1page.y, p2page.y);
            win->captureTool.pageRect = RectF{x0, y0, x1 - x0, y1 - y0};
            ScheduleRepaint(win, 0);
            return;
        }
    }

    // Edit mode: live bbox drag on the selected image
    if (!alignMode && !cropMode && win->editTools.dragEditIdx >= 0) {
        EditToolsImageDragMove(win, x, y);
        return;
    }

    if (!alignMode && !cropMode && win->trimDragging) {
        auto* dm = win->AsFixed();
        if (dm) {
            // the dragged line may belong to a neighbor page (context-aware
            // lines): compute the geometry of the page it lives on
            int dragPage = dm->ValidPageNo(win->trimDragPageNo) ? win->trimDragPageNo : dm->CurrentPageNo();
            TrimLineInfo ti;
            TrimComputeLineInfoForPage(win, dm, dragPage, &ti);
            if (win->trimConfigDragLine == 1) {
                int minY = ti.tl.y - (int)((float)ti.tRef * ti.zoom);
                int lineY = y < minY ? minY : (y > ti.bottomLineY ? ti.bottomLineY : y);
                win->trimConfigTop = (int)((float)(lineY - ti.tl.y) / ti.zoom + (float)ti.tRef);
                if (win->trimConfigTop < 0) {
                    win->trimConfigTop = 0;
                }
            } else if (win->trimConfigDragLine == 2) {
                int maxY = ti.tl.y + (int)((ti.mbDy - (float)ti.tRef) * ti.zoom);
                int lineY = y < ti.topLineY ? ti.topLineY : (y > maxY ? maxY : y);
                win->trimConfigBottom = (int)((ti.mbDy - (float)ti.tRef) - (float)(lineY - ti.tl.y) / ti.zoom);
                if (win->trimConfigBottom < 0) {
                    win->trimConfigBottom = 0;
                }
            }
            TrimConfigDialogSyncEdits();
            ScheduleRepaint(win, 0);
        }
        return;
    }

    // item 4 (blue lag line): live O update while dragging. Drag UP (smaller row) = LARGER
    // O: O = vpDy - y, clamped [0, vpDy-1]. Raw write — every reader clamps through
    // AutorollerCycleStep (same pattern as the TrimConfigDialog edit). Mutually exclusive
    // with the trim drag (the DOWN gates never set both); the tick keeps running and reads
    // O fresh, so the redraw is live.
    if (win->autoScroll.autorollerLagDragging) {
        auto* dmLag = win->AsFixed();
        if (dmLag) {
            int vpDy = dmLag->GetViewPort().dy;
            int lag = vpDy - y;
            if (lag < 0) {
                lag = 0;
            }
            if (lag > vpDy - 1) {
                lag = vpDy - 1;
            }
            gGlobalPrefs->autorollerContinuationOffset = lag;
            ScheduleRepaint(win, 0);
        }
        return;
    }

    // Arch Tools: handle scale/measure mouse move (drag preview). A
    // right-button drag pans the page instead (see OnMouseRightButtonDown) -
    // those moves must reach the drag-scroll handler, not be swallowed here.
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode != 0 && win->archTools.dragLine == 1 &&
        win->AsFixed() && !(key & MK_RBUTTON)) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo)) {
            Point screenPt{x, y};
            PointF pagePt = ArchSnapScreenPoint(win, dm, pageNo, screenPt);
            // Shift constraint: snap to horizontal or vertical (point1 is in
            // page coords already, so the preview survives pan/zoom)
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                PointF p1page = win->archTools.point1;
                float dx = pagePt.x - p1page.x;
                float dy = pagePt.y - p1page.y;
                if (fabsf(dx) > fabsf(dy)) {
                    pagePt.y = p1page.y;
                } else {
                    pagePt.x = p1page.x;
                }
            }
            win->archTools.point2 = pagePt;
            // Track drag distance for click-click vs click-drag detection.
            // Only LEFT-button movement counts: panning with the right button
            // (allowed while a point is pinned) must not turn the next click
            // into a "drag" finalize.
            if ((key & MK_LBUTTON) && !win->archTools.dragMoved) {
                int dx = x - win->archTools.dragStartPos.x;
                int dy = y - win->archTools.dragStartPos.y;
                if (dx * dx + dy * dy > 16) { // ~4px threshold
                    win->archTools.dragMoved = true;
                    LogInfo("[arch +%llums] OnMouseMove: drag threshold crossed, moved=true (mode=%d)",
                            (unsigned long long)ArchElapsedMs(), win->archTools.toolMode);
                }
            }
            ScheduleRepaint(win, 0);
            return;
        }
    }

    // Arch align: live preview while dragging between the two points
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 5 && win->archTools.dragLine == 1 &&
        win->AsFixed() && !(key & MK_RBUTTON)) {
        win->archTools.alignCanvasInteractMs = (u64)GetTickCount64();
        LogInfo("[arch +%llums] Align: canvas drag (toolMode=5, draw state survives)",
                (unsigned long long)ArchElapsedMs());
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo)) {
            Point screenPt{x, y};
            PointF pagePt = ArchSnapScreenPoint(win, dm, pageNo, screenPt);
            // Shift constraint: snap to horizontal or vertical
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                PointF p1page = win->archTools.point1;
                float dx = pagePt.x - p1page.x;
                float dy = pagePt.y - p1page.y;
                if (fabsf(dx) > fabsf(dy)) {
                    pagePt.y = p1page.y;
                } else {
                    pagePt.x = p1page.x;
                }
            }
            win->archTools.point2 = pagePt;
            // Track drag distance for click-click vs click-drag detection.
            if ((key & MK_LBUTTON) && !win->archTools.dragMoved) {
                int dx = x - win->archTools.dragStartPos.x;
                int dy = y - win->archTools.dragStartPos.y;
                if (dx * dx + dy * dy > 16) { // ~4px threshold
                    win->archTools.dragMoved = true;
                }
            }
            ScheduleRepaint(win, 0);
            return;
        }
    }

    // Arch page-crop: live resize/move of the page bounding box (toolMode 6).
    // Box + handles are drawn in screen space; drag deltas are applied in page
    // space so both operands stay in the same space.
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 6 && win->AsFixed() && !(key & MK_RBUTTON) &&
        win->archTools.cropBboxDefined) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo)) {
            if (win->archTools.cropDragState == 1) {
                if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
                    // ESC cancels the drag: revert box + reset angle.
                    win->archTools.cropBboxPage = win->archTools.cropBboxStartPage;
                    win->archTools.cropAngle = 0.0f;
                    if (GetCapture() == win->hwndCanvas) {
                        ReleaseCapture();
                    }
                    win->mouseAction = MouseAction::None;
                    win->archTools.cropDragState = 0;
                    win->archTools.cropResizeHandle = 0;
                    win->archTools.cropRotating = false;
                    ScheduleRepaint(win, 0);
                    return;
                }
                if (win->archTools.cropRotating) {
                    // Rotate drag: cropAngle = startAngle + (cur angle - start angle) about center.
                    Rect screenPt{x, y, 1, 1};
                    RectF pagePt = dm->CvtFromScreen(screenPt, pageNo);
                    float cx = win->archTools.cropBboxPage.x + win->archTools.cropBboxPage.dx * 0.5f;
                    float cy = win->archTools.cropBboxPage.y + win->archTools.cropBboxPage.dy * 0.5f;
                    const float PI = 3.14159265358979323846f;
                    float curAng = atan2f(pagePt.y - cy, pagePt.x - cx) * 180.0f / PI;
                    float startAng = atan2f(win->dragStart.y - cy, win->dragStart.x - cx) * 180.0f / PI;
                    // dragStart is screen; convert to page for consistent center. Recompute start page.
                    Rect startScreen{win->dragStart.x, win->dragStart.y, 1, 1};
                    RectF startPage = dm->CvtFromScreen(startScreen, pageNo);
                    startAng = atan2f(startPage.y - cy, startPage.x - cx) * 180.0f / PI;
                    float newAngle = win->archTools.cropRotateStartAngle + (curAng - startAng);
                    // Wrap to [-180, 180] so UI/paint never sees absurd angles
                    newAngle = fmodf(newAngle + 540.0f, 360.0f) - 180.0f;
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                        newAngle = roundf(newAngle / 22.5f) * 22.5f;
                    }
                    win->archTools.cropAngle = newAngle;
                    LogInfo("[crop] rotate: angle=%.1f (start box angle=%.1f, delta=%.1f)\n", newAngle,
                            win->archTools.cropRotateStartAngle, curAng - startAng);
                    win->dragPrevPos = Point{x, y};
                    ScheduleRepaint(win, 0);
                    return;
                }
                win->archTools.cropBboxPage = CalculateCropResizedRect(win, x, y);
                win->dragPrevPos = Point{x, y};
                ScheduleRepaint(win, 0);
                return;
            }
            // Hover: resize cursor over a handle, crosshair over the rotate grip, else arrow.
            ResizeHandle h = GetCropResizeHandleAt(win, Point{x, y}, win->archTools.cropBboxPage, pageNo);
            if (h != ResizeHandle::None) {
                SetCursor(LoadCursor(nullptr, GetCursorForResizeHandle(h)));
            } else if (CropRotateGripHit(win, Point{x, y}, win->archTools.cropBboxPage, pageNo)) {
                SetCursor(LoadCursor(nullptr, IDC_CROSS));
            } else {
                SetCursor(LoadCursor(nullptr, IDC_ARROW));
            }
        }
    }

    // Arch radius: between clicks 2 and 3 the arc follows the cursor (no
    // button held) — track the bulge point (page coords) for the live preview
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 3 && win->archTools.dragLine == 2 &&
        win->AsFixed() && !(key & MK_RBUTTON)) {
        DisplayModel* dmA = win->AsFixed();
        int pageNo = dmA->CurrentPageNo();
        if (dmA->ValidPageNo(pageNo)) {
            win->archTools.point3 = ArchSnapScreenPoint(win, dmA, pageNo, Point{x, y});
            ScheduleRepaint(win, 0);
            return;
        }
    }

    DisplayModel* dm = win->AsFixed();
    // ReportIf(!dm); // can happen if reload fails, we delete DisplayModel
    if (!dm) return;

    if (win->selection.touchSelDragging != TouchSelHandle::None) {
        DragTouchSelHandle(win, x, y);
        return;
    }
    if (win->selection.lastInputWasTouch) {
        // a finger that wanders isn't holding still, so it isn't a long press
        int slop = DpiScale(win->hwndCanvas, 10);
        if (abs(x - win->selection.touchDownPos.x) > slop || abs(y - win->selection.touchDownPos.y) > slop) {
            KillTimer(win->hwndCanvas, kTouchLongPressTimerID);
        }
    }
    if (win->selection.touchSelHandles && !IsMouseMessageFromTouch()) {
        // A real mouse takes the handles away -- they're finger furniture --
        // while leaving the selection alone (issue #538). Windows also
        // synthesizes moves around a touch, untagged and sometimes carrying a
        // stale position, so anything arriving while a finger is on the glass
        // or has only just left doesn't count as the mouse taking over.
        DWORD sinceTouch = (DWORD)GetTickCount64() - win->selection.touchLastActivityTime;
        if (win->selection.touchPointerId >= 0 || sinceTouch < kTouchMouseTakeoverMs) {
            return;
        }
        logf("touch: mouse moved to %d,%d (%dms after touch), hiding selection handles\n", x, y, (int)sinceTouch);
        HideTouchSelHandles(win);
    }

    if (win->InPresentation()) {
        if (PM_BLACK_SCREEN == win->presentation || PM_WHITE_SCREEN == win->presentation) {
            // logf("OnMouseMove: hiding cursor because black screen or white screen\n");
            SetCursor((HCURSOR) nullptr);
            return;
        }

        bool showingCursor = (GetCursor() != nullptr);
        bool sameAsLastPos = win->dragPrevPos.Eq(x, y);
        // logf("OnMouseMove(): win->InPresentation() (%d, %d) showingCursor: %d, same as last pos: %d\n", x,
        // y,
        //     (int)showingCursor, (int)sameAsLastPos);
        if (!sameAsLastPos) {
            // shortly display the cursor if the mouse has moved and the cursor is hidden
            if (!showingCursor) {
                // logf("OnMouseMove: temporary showing cursor\n");
                if (win->mouseAction == MouseAction::None) {
                    SetCanvasCursor(win, IDC_ARROW);
                } else {
                    SendMessageW(win->hwndCanvas, WM_SETCURSOR, 0, 0);
                }
            }
            if (win->dragPrevPos.Eq(-2, -3)) {
                // hack: hide cursor immediately. see EnterFullScreen
                SetTimer(win->hwndCanvas, kHideCursorTimerID, 1, nullptr);
            } else {
                // logf("OnMouseMove: starting kHideCursorTimerID\n");
                SetTimer(win->hwndCanvas, kHideCursorTimerID, kHideCursorDelayInMs, nullptr);
            }
        }
    }

    Point pos{x, y};
    int pageNo = dm->GetPageNoByPoint(pos);
    if (dm->ValidPageNo(pageNo)) {
        // two column v2: pageNo is VIRTUAL but the engine is physical - route
        // it (else half the hovers hit pageNo > pageCount and the other half
        // spawn text-extraction threads for the WRONG page on every mouse move)
        dm->GetEngine()->RequestTextExtraction(dm->VirtualToPhysical(pageNo));
    }

    NotificationWnd* cursorPosNotif = GetNotificationForGroup(win->hwndCanvas, kNotifCursorPos);

    if (win->textDragPending) {
        if (!IsDragDistance(x, win->dragStart.x, y, win->dragStart.y)) {
            return;
        }
        // threshold met: initiate OLE drag-drop of selected text
        win->textDragPending = false;
        win->dragStartPending = false;
        if (GetCapture() == win->hwndCanvas) {
            ReleaseCapture();
        }
        StartTextDragDrop(win);
        return;
    }

    if (win->imageDragPending) {
        if (!IsDragDistance(x, win->dragStart.x, y, win->dragStart.y)) {
            return;
        }
        win->imageDragPending = false;
        win->dragStartPending = false;
        if (GetCapture() == win->hwndCanvas) {
            ReleaseCapture();
        }
        StartImageDragDrop(win);
        win->imageDragElement = nullptr;
        win->imageDragPageNo = -1;
        return;
    }

    if (win->dragStartPending) {
        if (!IsDragDistance(x, win->dragStart.x, y, win->dragStart.y)) {
            return;
        }
        win->dragStartPending = false;
        win->linkOnLastButtonDown = nullptr;
    }

    Point prevPos = win->dragPrevPos;
    switch (win->mouseAction) {
        case MouseAction::None: {
            Annotation* annot = dm->GetAnnotationAtPos(pos, nullptr);
            Annotation* prev = win->annotationUnderCursor;
            int srcPageNo = -1;
            IPageElement* el = dm->GetElementAtPos(pos, &srcPageNo);
            // the annotation notification below is suppressed in favor of
            // the citation hover popup, but only when that feature is on
            int hoverDelayMs = gGlobalPrefs->citationHoverDelay;
            bool citationHoverEnabled = hoverDelayMs >= 0;
            bool hasInternalLink = citationHoverEnabled && RefHoverIsInternalLink(el, dm);
            if (annot != prev) {
#if 0
                Str name = annot ? AnnotationReadableNameTemp(annot->type) : StrL("none");
                Str prevName = prev ? AnnotationReadableNameTemp(prev->type) : StrL("none");
                logf("different annot under cursor. prev: %s, new: %s\n", prevName, name);
#endif
                if (gGlobalPrefs->showAnnotationNotification && !hasInternalLink) {
                    if (annot) {
                        // auto r = annot->bounds;
                        // logf("new pos: %d-%d, size: %d-%d\n", (int)r.x, (int)r.y, (int)r.dx, (int)r.dy);
                        RemoveNotificationsForGroup(win->hwndCanvas, kNotifAnnotation);
                        NotificationCreateArgs args;
                        args.hwndParent = win->hwndCanvas;
                        args.groupId = kNotifAnnotation;
                        args.timeoutMs = 3000;
                        args.delayInMs = 1000;
                        args.noClose = true;
                        Str name = annot ? AnnotationReadableNameTemp(annot->type) : StrL("none");
                        Str fmtStr = _TRA("%s annotation. Ctrl+click to edit.");
                        args.msg = fmt(fmtStr.s, name);
                        ShowNotification(args);
                    }
                }
            }
            if (!annot || hasInternalLink || !gGlobalPrefs->showAnnotationNotification) {
                RemoveNotificationsForGroup(win->hwndCanvas, kNotifAnnotation);
            }
            win->annotationUnderCursor = annot;

            RefHoverOnCanvasMouseMove(win->refHover, win->hwndCanvas, win->ctrl, win->linkHandler, dm, x, y, el,
                                      srcPageNo, hoverDelayMs);
            break;
        }

        case MouseAction::Scrolling: {
            win->annotationUnderCursor = nullptr;
            win->yScrollSpeed = (float)(y - win->dragStart.y) / SMOOTHSCROLL_SLOW_DOWN_FACTOR;
            win->xScrollSpeed = (float)(x - win->dragStart.x) / SMOOTHSCROLL_SLOW_DOWN_FACTOR;
            break;
        }
        case MouseAction::SelectingText:
            if (GetCursor()) {
                SetCursorCached(IDC_IBEAM);
            }
            [[fallthrough]];
        case MouseAction::Selecting: {
            win->annotationUnderCursor = nullptr;
            if (win->selection.selectionDragEdge != SelectionDragEdge::None) {
                // move / resize existing rectangular selection
                UpdateRectangularSelectionEdit(win, x, y);
                SetCursorCached(CursorIdForSelectionEdge(win->selection.selectionDragEdge));
            } else {
                // creating a new selection from the start corner
                win->selection.selectionRect.dx = x - win->selection.selectionRect.x;
                win->selection.selectionRect.dy = y - win->selection.selectionRect.y;
                win->selection.selectionMeasure = dm->CvtFromScreen(win->selection.selectionRect).Size();
            }
            OnSelectionEdgeAutoscroll(win, x, y);
            ScheduleRepaint(win, 0);
            break;
        }
        case MouseAction::Dragging: {
            Annotation* annot = win->annotationBeingDragged;
            if (annot) {
                if (win->annotationBeingResized) {
                    // During resize, calculate and apply new rectangle in real-time
                    win->dragPrevPos = pos;
                    // Keep the resize cursor active during resize
                    SetCursorCached(GetCursorForResizeHandle((ResizeHandle)win->resizeHandle));

                    // Calculate and apply the new rectangle based on current mouse position
                    RectF newRect = CalculateResizedRect(win, x, y);
                    SetRect(annot, newRect);

                    MainWindowRerender(win);
                } else {
                    Size size = win->annotationBeingMovedSize;
                    DrawMovePattern(win, prevPos, size);
                    DrawMovePattern(win, pos, size);
                }
            } else {
                win->MoveDocBy(win->dragPrevPos.x - x, win->dragPrevPos.y - y);
            }
            break;
        }
    }
    win->dragPrevPos = pos;

    if (cursorPosNotif) {
        UpdateCursorPositionHelper(win, pos, cursorPosNotif);
    }
}

static void StartAnnotationDrag(MainWindow* win, Annotation* annot, Point& pt) {
    win->annotationBeingDragged = annot;
    DisplayModel* dm = win->AsFixed();
    CreateMovePatternLazy(win);
    RectF r = GetRect(annot);
    int pageNo = PageNo(annot);
    Rect rScreen = dm->CvtToScreen(pageNo, r);
    win->annotationBeingMovedSize = {rScreen.dx, rScreen.dy};
    int offsetX = rScreen.x - pt.x;
    int offsetY = rScreen.y - pt.y;
    win->annotationBeingMovedOffset = Point{offsetX, offsetY};
    DrawMovePattern(win, pt, win->annotationBeingMovedSize);
}

// Helper function to calculate new rectangle during resize
static RectF CalculateResizedRect(MainWindow* win, int x, int y) {
    DisplayModel* dm = win->AsFixed();
    Annotation* annot = win->annotationBeingDragged;
    int pageNo = PageNo(annot);

    // Convert screen coordinates to page coordinates
    Rect screenPt{x, y, 1, 1};
    RectF pagePt = dm->CvtFromScreen(screenPt, pageNo);

    RectF orig = win->annotationOriginalRect;
    RectF r = orig;

    Point startPt = win->dragStart;
    Rect startScreen{startPt.x, startPt.y, 1, 1};
    RectF startPage = dm->CvtFromScreen(startScreen, pageNo);

    float deltaX = pagePt.x - startPage.x;
    float deltaY = pagePt.y - startPage.y;

    const float minSize = 10.0F;
    auto handle = (ResizeHandle)win->resizeHandle;

    bool moveLeft =
        handle == ResizeHandle::TopLeft || handle == ResizeHandle::Left || handle == ResizeHandle::BottomLeft;
    bool moveRight =
        handle == ResizeHandle::TopRight || handle == ResizeHandle::Right || handle == ResizeHandle::BottomRight;
    bool moveTop = handle == ResizeHandle::TopLeft || handle == ResizeHandle::Top || handle == ResizeHandle::TopRight;
    bool moveBottom =
        handle == ResizeHandle::BottomLeft || handle == ResizeHandle::Bottom || handle == ResizeHandle::BottomRight;

    if (moveLeft) {
        r.x = orig.x + deltaX;
        r.dx = orig.dx - deltaX;
        if (r.dx < minSize) {
            r.x = orig.x + orig.dx - minSize;
            r.dx = minSize;
        }
    }
    if (moveRight) {
        r.dx = orig.dx + deltaX;
        r.dx = std::max(r.dx, minSize);
    }
    if (moveTop) {
        r.y = orig.y + deltaY;
        r.dy = orig.dy - deltaY;
        if (r.dy < minSize) {
            r.y = orig.y + orig.dy - minSize;
            r.dy = minSize;
        }
    }
    if (moveBottom) {
        r.dy = orig.dy + deltaY;
        r.dy = std::max(r.dy, minSize);
    }

    return r;
}

static void StartAnnotationResize(MainWindow* win, Annotation* annot, Point& pt, ResizeHandle handle) {
    win->annotationBeingDragged = annot;
    win->annotationBeingResized = true;
    win->resizeHandle = (int)handle;
    win->dragStart = pt;
    RectF r = GetRect(annot);
    win->annotationOriginalRect = r;
    SetCapture(win->hwndCanvas);
    win->mouseAction = MouseAction::Dragging;
    win->dragPrevPos = pt;
}

static bool StopAnnotationResize(MainWindow* win, bool aborted) {
    if (!win->annotationBeingResized) {
        return false;
    }

    Annotation* annot = win->annotationBeingDragged;
    win->annotationBeingResized = false;
    win->annotationBeingDragged = nullptr;

    // Release mouse capture and reset cursor
    if (GetCapture() == win->hwndCanvas) {
        ReleaseCapture();
    }
    SetCanvasCursor(win, IDC_ARROW);

    if (aborted || !annot) {
        return true;
    }

    // The annotation has already been updated during mouse move,
    // just notify and update toolbar
    NotifyAnnotationsChanged(win->CurrentTab()->editAnnotsWindow);
    MainWindowRerender(win);
    ToolbarUpdateStateForWindow(win, true);

    return true;
}

// Windows has no triple-click message, so we detect it ourselves: a left button
// down shortly after (and near) the double-click that selected a word (#694)
static DWORD gLastWordSelectTime = 0;
static Point gLastWordSelectPos;

static bool IsTripleClick(int x, int y) {
    if ((DWORD)GetMessageTime() - gLastWordSelectTime > GetDoubleClickTime()) {
        return false;
    }
    int dx = abs(x - gLastWordSelectPos.x);
    int dy = abs(y - gLastWordSelectPos.y);
    return dx <= GetSystemMetrics(SM_CXDOUBLECLK) && dy <= GetSystemMetrics(SM_CYDOUBLECLK);
}

// a full-page image (e.g. a scanned page) shouldn't start an image drag-out:
// there click-and-drag is expected to pan the page (issue #5754). detect it by
// comparing the image's area to the page's, and — more robustly — by the page
// having no extractable text at all: a text-less PDF page is a scan/poster,
// so every image on it is page background, whatever its exact size (scans
// often have margins or tiles that defeat the area ratio; user 2026-10-25:
// "clicar no fundo e arrastar deveria arrastar a página, mesmo que eu clique
// em cima de alguma imagem"). HasTextForPage caches in the engine, so this
// is cheap after the first click on a page.
static bool IsFullPageImage(DisplayModel* dm, IPageElement* el, int pageNo) {
    // in image documents every page is a full-page image and dragging
    // it out to another app is the expected behavior
    Kind k = dm->GetEngine()->kind;
    if (k == kindEngineImage || k == kindEngineImageDir || k == kindEngineComicBooks) {
        return false;
    }
    if (!dm->ValidPageNo(pageNo)) {
        return false;
    }
    bool hasText;
    int physPage = dm->VirtualToPhysical(pageNo);
    EngineBase* engine = dm->GetEngine();
    if (TextExtractionState::Finished == engine->GetTextExtractionState(physPage)) {
        hasText = engine->HasTextForPage(physPage);
    } else {
        // text not extracted yet (the mouse-move primer hasn't run for this
        // page — e.g. a touch tap): request it async and let the AREA rule
        // alone decide this click; the next click gets the cached truth.
        // Treating unknown as "scan" would pan on every first click on a
        // text page's figure.
        engine->RequestTextExtraction(physPage);
        hasText = true;
    }
    RectF pageRc = engine->PageMediabox(physPage);
    float pageArea = pageRc.dx * pageRc.dy;
    RectF imgRc = el->GetRect();
    float imgArea = imgRc.dx * imgRc.dy;
    bool areaRule = pageArea > 0 && imgArea >= 0.8f * pageArea;
    // Tiled scans (user 2026-12-16, "Introduccion a La Psiquiatria ... _ocr.pdf"
    // pages 302-309): OCR'd scans are often sliced into strips — 12 bands x 7.5%
    // + a footer = ~92% coverage — so no single band reaches the 0.8 ratio and
    // the area rule alone fails, arming an image drag-out on page background.
    // Sum the page's IMAGE element rects: if they cover the page, the click is
    // on background. TryGetElements is non-blocking (fails while a render thread
    // holds the page lock -> the area rule alone decides this click, as before);
    // elements stay owned by the engine. Overlapping tiles double-count a little,
    // which only biases toward "background" — the safe direction for scans.
    float sumImgArea = 0.f;
    if (physPage >= 1) {
        Vec<IPageElement*> els;
        if (engine->TryGetElements(physPage, &els)) {
            for (IPageElement* e : els) {
                if (e->Is(kindPageElementImage)) {
                    RectF r = e->GetRect();
                    sumImgArea += r.dx * r.dy;
                }
            }
        }
    }
    bool tiledRule = pageArea > 0 && sumImgArea >= 0.8f * pageArea;
    bool res = !hasText || areaRule || tiledRule;
    logf(
        "[drag] IsFullPageImage(page %d): hasText=%d imgArea=%.0f pageArea=%.0f areaRule=%d sumImgArea=%.0f "
        "tiledRule=%d -> %d\n",
        pageNo, hasText ? 1 : 0, imgArea, pageArea, areaRule ? 1 : 0, sumImgArea, tiledRule ? 1 : 0, res ? 1 : 0);
    return res;
}

// Helper: distance from point to line segment (page coords)
static float ArchPointSegDist(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / len2 : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float cx = ax + t * dx, cy = ay + t * dy;
    float ex = px - cx, ey = py - cy;
    return sqrtf(ex * ex + ey * ey);
}

static void OnMouseLeftButtonDown(MainWindow* win, int x, int y, WPARAM key) {
    // lf("Left button clicked on %d %d", x, y);
    logf("OnMouseLeftButtonDown: wp=0x%x at (%d,%d)\n", (int)key, x, y);
    // TUMATRA-FORK(s64-R9f): align owns clicks on scanned pages — when Crop Align is
    // active, clicks must reach the align handler (or be dropped), never editTools /
    // selection / annotation consumers. A scanned page is a full-page image, so the
    // editTools image branch matches every click there.
    const bool alignMode = gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 5;
    // TUMATRA-FORK(s64-R9i): crop owns clicks on scanned pages — same rule for Page Crop
    // (toolMode==6). The editTools image branch matches every click on a full-page
    // background image, so it must yield to the crop handler; clicks the crop handler
    // does not consume are dropped before the annotation/link/selection consumers below.
    const bool cropMode = gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 6;
    if (!alignMode && !cropMode && win->trimConfigMode != 0) {
        auto* dm = win->AsFixed();
        if (dm) {
            TrimLineCand cands[10];
            int nCands = TrimCollectVisibleLines(win, dm, cands, 10);
            int tol = DpiScale(win->hwndFrame, 8);
            int best = -1;
            int bestDist = 1 << 30;
            for (int i = 0; i < nCands; i++) {
                int dist = abs(y - cands[i].y);
                if (dist <= tol && dist < bestDist) {
                    bestDist = dist;
                    best = i;
                }
            }
            if (best >= 0) {
                win->trimConfigDragLine = cands[best].kind;
                win->trimDragPageNo = cands[best].vPage;
                // StrL only takes literals: wrap each branch separately, else
                // the ternary inside the call degrades to const char* (C2280)
                logf("[trim] drag start: %s line of vPage %d at y=%d\n",
                     cands[best].kind == 1 ? StrL("top") : StrL("bottom"), cands[best].vPage, y);
                SetCapture(win->hwndCanvas);
                win->mouseAction = MouseAction::Dragging;
                win->trimDragging = true;
                win->dragPrevPos = Point(x, y);
                return;
            }
        }
    }

    // item 4 (blue lag line): drag the lag line to change the overlap O live. followup 134:
    // the blue line is the TRIM-TIME handle for O — draggable ONLY while the Trim Config
    // dialog is open (mirror of the paint gate). The dialog PAUSES the autoroller, so the
    // active test mirrors the paint gate's (active || autoPausedByTrimConfig) — a bare
    // `trimConfigMode != 0` flip would never fire while paused. The trim branch above still
    // runs first (red lines win clicks within tolerance). Row = vpDy - O (client), tolerance
    // DPI-scaled (trim precedent). The hit CONSUMES the click.
    if (!alignMode && !cropMode && win->trimConfigMode != 0 && win->autoScroll.autorollerMode &&
        (win->autoScroll.active || win->autoScroll.autoPausedByTrimConfig)) {
        auto* dmLag = win->AsFixed();
        if (dmLag) {
            int lagRow = AutorollerCycleStep(win);
            int tol = DpiScale(win->hwndFrame, 8);
            if (abs(y - lagRow) <= tol) {
                SetCapture(win->hwndCanvas);
                win->mouseAction = MouseAction::Dragging;
                win->autoScroll.autorollerLagDragging = true;
                win->dragPrevPos = Point(x, y);
                return;
            }
        }
    }

    // Capture tool: start a region drag in PAGE coords when capture mode is on.
    // page coords (survive pan/zoom) are cloned from arch tools; converting
    // screen->page here (not screen->screen) avoids the pan/zoom rect bug.
    if (!alignMode && !cropMode && win->captureTool.on && win->AsFixed()) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo)) {
            win->captureTool.pageNo = pageNo; // remember the page the rect is on
            Point screenPt{x, y};
            PointF pagePt = dm->CvtFromScreen(screenPt, pageNo);
            win->captureTool.dragStart = Point{x, y};
            win->captureTool.pageRect = RectF{pagePt.x, pagePt.y, 0, 0};
            SetCapture(win->hwndCanvas);
            win->mouseAction = MouseAction::Dragging;
            SetCanvasCursor(win, IDC_CROSS);
            ScheduleRepaint(win, 0);
            return;
        }
    }

    // Edit mode: an armed clipboard image is placed by the next left-click
    // on a page (click-to-place; +Img or Ctrl+V arms it)
    if (!alignMode && !cropMode && win->editTools.on && win->editTools.pendingImage) {
        if (EditToolsPlacePendingImage(win, x, y)) {
            return; // consumed by edit mode placement
        }
    }

    // Edit mode: in-page image bbox editing — click an image to select it,
    // or start dragging a handle of the selected bbox (crop/resize/move)
    if (!alignMode && !cropMode && win->editTools.on && !win->editTools.pendingImage) {
        if (EditToolsImageMouseDown(win, x, y)) {
            if (win->editTools.dragEditIdx >= 0) {
                SetCapture(win->hwndCanvas);
                win->mouseAction = MouseAction::Dragging;
            }
            return; // consumed by edit mode image selection
        }
    }

    // Arch Tools: erase mode — works whenever Arch Tools is ON, regardless of draw mode
    // TUMATRA-FORK(s64-R9f): skipped in align mode — align owns the click
    // TUMATRA-FORK(s64-R9i): skipped in crop mode too
    if (!alignMode && !cropMode && gGlobalPrefs->archToolsEnabled && win->archTools.on && win->AsFixed()) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo) && (GetAsyncKeyState('E') & 0x8000)) {
            win->archTools.eraseMode = true;
            Point screenPt{x, y};
            // Raw conversion, NO snap — compare against stored lines directly
            PointF pagePt = dm->CvtFromScreen(screenPt, pageNo);
            float zoom = dm->GetZoomReal(pageNo);
            if (zoom <= 0) zoom = 1.0f;
            float thresholdPage = 8.0f / zoom;
            bool removed = false;

            // Check measurements
            for (int i = 0; i < win->archTools.measurements.len; ++i) {
                ArchMeasurement& m = win->archTools.measurements[i];
                if (ArchPointSegDist(pagePt.x, pagePt.y, m.p1x, m.p1y, m.p2x, m.p2y) < thresholdPage) {
                    win->archTools.measurements[i] = win->archTools.measurements[win->archTools.measurements.len - 1];
                    win->archTools.measurements.len--;
                    removed = true;
                    LogInfo("[arch +%llums] erase: removed measurement at index %d",
                            (unsigned long long)ArchElapsedMs(), i);
                    break;
                }
            }

            // Check scale line
            if (!removed) {
                auto& ps = win->archTools.GetScaleForPage(pageNo);
                if (ps.scaleSet && ArchPointSegDist(pagePt.x, pagePt.y, ps.scaleLineP1x, ps.scaleLineP1y,
                                                    ps.scaleLineP2x, ps.scaleLineP2y) < thresholdPage) {
                    ps.scaleSet = false;
                    ps.scaleLineDefined = false;
                    ps.scaleFactor = 0.0f;
                    ps.scaleLineP1x = ps.scaleLineP1y = 0.0f;
                    ps.scaleLineP2x = ps.scaleLineP2y = 0.0f;
                    removed = true;
                    LogInfo("[arch +%llums] erase: removed scale line on page %d", (unsigned long long)ArchElapsedMs(),
                            pageNo);
                }
            }

            ScheduleRepaint(win, 0);
            return; // consume the click, do not start draw
        }
    }

    // Arch Tools: handle scale/measure mouse interaction (click-click + click-drag)
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode != 0 && win->AsFixed()) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo)) {
            Point screenPt{x, y};
            PointF pagePt = ArchSnapScreenPoint(win, dm, pageNo, screenPt);
            LogInfo("[arch +%llums] OnMouseLeftButtonDown: mode=%d dragLine=%d pagePt=(%.2f,%.2f) moved=%d",
                    (unsigned long long)ArchElapsedMs(), win->archTools.toolMode, win->archTools.dragLine, pagePt.x,
                    pagePt.y, win->archTools.dragMoved);

            if (win->archTools.toolMode == 1) { // Scale mode
                if (win->archTools.dragLine == 0) {
                    // First click: start drawing a new line (click or drag)
                    // No auto-select of existing PDF vector segments
                    // point1 in PAGE coords: the user may pan/zoom with the
                    // right button / keys before the second click
                    win->archTools.point1 = pagePt;
                    win->archTools.dragLine = 1;
                    win->archTools.dragStartPos = Point{x, y};
                    win->archTools.dragMoved = false;
                    SetCapture(win->hwndCanvas);
                    win->mouseAction = MouseAction::Dragging;
                    LogInfo("[arch +%llums] Scale: first point placed, waiting for 2nd click or drag",
                            (unsigned long long)ArchElapsedMs());
                    return;
                } else if (win->archTools.dragLine == 1 && !win->archTools.dragMoved) {
                    // Second click (not a drag): finalize the line
                    // Shift constraint: snap to horizontal or vertical
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                        float dx = pagePt.x - win->archTools.point1.x;
                        float dy = pagePt.y - win->archTools.point1.y;
                        if (fabsf(dx) > fabsf(dy)) {
                            pagePt.y = win->archTools.point1.y;
                        } else {
                            pagePt.x = win->archTools.point1.x;
                        }
                    }
                    win->archTools.point2 = pagePt;
                    win->archTools.dragLine = 2;
                    // Store in page coords
                    PointF p1page = win->archTools.point1;
                    PointF p2page = win->archTools.point2;
                    auto& ps = win->archTools.GetScaleForPage(pageNo);
                    // OnOk validates the PER-PAGE flag; the win-level legacy
                    // scaleLineDefined is never read anywhere
                    ps.scaleLineDefined = true;
                    ps.scaleLineP1x = p1page.x;
                    ps.scaleLineP1y = p1page.y;
                    ps.scaleLineP2x = p2page.x;
                    ps.scaleLineP2y = p2page.y;
                    ReleaseCapture();
                    win->mouseAction = MouseAction::None;
                    LogInfo("[arch +%llums] Scale: line finalized by 2nd click p1=(%.2f,%.2f) p2=(%.2f,%.2f)",
                            (unsigned long long)ArchElapsedMs(), p1page.x, p1page.y, p2page.x, p2page.y);
                    ScheduleRepaint(win, 0);
                    return;
                }
            } else if (win->archTools.toolMode == 2) { // Measure mode
                if (win->archTools.dragLine == 0) {
                    // First click: start measuring
                    win->archTools.point1 = pagePt;
                    win->archTools.dragLine = 1;
                    win->archTools.dragStartPos = Point{x, y};
                    win->archTools.dragMoved = false;
                    SetCapture(win->hwndCanvas);
                    win->mouseAction = MouseAction::Dragging;
                    LogInfo("[arch +%llums] Measure: first point placed, waiting for 2nd click or drag",
                            (unsigned long long)ArchElapsedMs());
                    return;
                } else if (win->archTools.dragLine == 1 && !win->archTools.dragMoved) {
                    // Second click (not a drag): finalize measurement
                    // Shift constraint: snap to horizontal or vertical
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                        float dx = pagePt.x - win->archTools.point1.x;
                        float dy = pagePt.y - win->archTools.point1.y;
                        if (fabsf(dx) > fabsf(dy)) {
                            pagePt.y = win->archTools.point1.y;
                        } else {
                            pagePt.x = win->archTools.point1.x;
                        }
                    }
                    win->archTools.point2 = pagePt;
                    win->archTools.dragLine = 2;
                    ReleaseCapture();
                    win->mouseAction = MouseAction::None;
                    LogInfo("[arch +%llums] Measure: line finalized by 2nd click, finalizing measurement",
                            (unsigned long long)ArchElapsedMs());
                    // Finalize measurement
                    FinalizeArchMeasurement(win, dm, pageNo);
                    return;
                }
            } else if (win->archTools.toolMode == 3) {
                // Radius measure: 3 clicks — chord start, chord end, arc bulge
                if (win->archTools.dragLine == 0) {
                    win->archTools.point1 = pagePt;
                    win->archTools.dragLine = 1;
                    win->archTools.dragStartPos = Point{x, y};
                    win->archTools.dragMoved = false;
                    SetCapture(win->hwndCanvas);
                    win->mouseAction = MouseAction::Dragging;
                    LogInfo("[arch +%llums] Radius: chord start placed, waiting for chord end",
                            (unsigned long long)ArchElapsedMs());
                    ScheduleRepaint(win, 0);
                    return;
                } else if (win->archTools.dragLine == 1 && !win->archTools.dragMoved) {
                    win->archTools.point2 = pagePt;
                    win->archTools.dragLine = 2; // await the arc bulge point
                    win->archTools.dragMoved = false;
                    ReleaseCapture();
                    win->mouseAction = MouseAction::None;
                    LogInfo("[arch] Radius: chord set, waiting for arc bulge point");
                    ScheduleRepaint(win, 0);
                    return;
                } else if (win->archTools.dragLine == 2 && !win->archTools.dragMoved) {
                    win->archTools.point3 = pagePt;
                    FinalizeArchRadius(win, pageNo);
                    return;
                }
            } else if (win->archTools.toolMode == 4) {
                // Reference line: 2 clicks — infinite guide through both points
                if (win->archTools.dragLine == 0) {
                    win->archTools.point1 = pagePt;
                    win->archTools.dragLine = 1;
                    win->archTools.dragStartPos = Point{x, y};
                    win->archTools.dragMoved = false;
                    SetCapture(win->hwndCanvas);
                    win->mouseAction = MouseAction::Dragging;
                    LogInfo("[arch +%llums] RefLine: first point placed, waiting for 2nd",
                            (unsigned long long)ArchElapsedMs());
                    ScheduleRepaint(win, 0);
                    return;
                } else if (win->archTools.dragLine == 1 && !win->archTools.dragMoved) {
                    win->archTools.point2 = pagePt;
                    win->archTools.dragLine = 0;
                    ReleaseCapture();
                    win->mouseAction = MouseAction::None;
                    FinalizeArchReferenceLine(win, pageNo);
                    return;
                }
            } else if (win->archTools.toolMode == 5) {
                // Align mode: ONE line per session — draw line → apply (absolute angle,
                // from pristine, single Fm0). After a preview is applied, further line
                // drawing on this page is IGNORED until the user discards via ESC or
                // toggles Crop Align OFF (reset to pristine), then they may draw again.
                if (win->archTools.dragLine == 0) {
                    // First click: start drawing. Ignore if this page already has an
                    // active align preview; the user must ESC / toggle-off to reset first.
                    EngineMupdf* em = AsEngineMupdf(dm->GetEngine());
                    bool previewActive = em && em->hasPreviewGeomEdit && em->previewGeomEdit.pageNo == pageNo;
                    if (previewActive) {
                        LogInfo(
                            "[arch +%llums] Align: ignoring draw — page %d already has a preview applied "
                            "(discard via ESC / toggle-off first)",
                            (unsigned long long)ArchElapsedMs(), pageNo);
                        return; // no drag start; wait for user to discard/reset
                    }
                    win->archTools.point1 = pagePt;
                    win->archTools.point2 = pagePt; // avoid a garbage line on the down-paint
                    win->archTools.dragLine = 1;
                    win->archTools.dragStartPos = Point{x, y};
                    win->archTools.dragMoved = false;
                    win->archTools.alignCanvasInteractMs = (u64)GetTickCount64();
                    SetCapture(win->hwndCanvas);
                    win->mouseAction = MouseAction::Dragging;
                    LogInfo("[arch] Align: first point placed, waiting for 2nd click or drag (canvas interact)");
                    ScheduleRepaint(win, 0);
                    return;
                } else if (win->archTools.dragLine == 1 && !win->archTools.dragMoved) {
                    // Second click (not a drag): finalize
                    // Shift constraint: snap to horizontal or vertical
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                        float dx = pagePt.x - win->archTools.point1.x;
                        float dy = pagePt.y - win->archTools.point1.y;
                        if (fabsf(dx) > fabsf(dy)) {
                            pagePt.y = win->archTools.point1.y;
                        } else {
                            pagePt.x = win->archTools.point1.x;
                        }
                    }
                    win->archTools.point2 = pagePt;
                    win->archTools.dragLine = 2;
                    ReleaseCapture();
                    win->mouseAction = MouseAction::None;
                    LogInfo("[arch +%llums] Align: line finalized by 2nd click", (unsigned long long)ArchElapsedMs());
                    FinalizeAlign(win, dm, pageNo);
                    return;
                }
            }
        }
    }

    // TUMATRA-FORK(s64-R9f): align owns clicks on scanned pages — a click the align
    // handler didn't consume (page invalid, or dragLine==2 after a finalize) is dropped
    // here instead of falling through to annotation/link/selection handling.
    if (alignMode) {
        return;
    }

    // Arch page-crop: start resizing/moving the page bounding box (toolMode 6).
    // The box is created on activation (full page); here we just begin the drag.
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 6 && win->AsFixed() && !(key & MK_RBUTTON)) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo) && win->archTools.cropBboxDefined) {
            RectF box = win->archTools.cropBboxPage;
            ResizeHandle handle = GetCropResizeHandleAt(win, Point{x, y}, box, pageNo);
            win->archTools.cropResizeHandle = (int)handle;
            // Hit-test order: (a) resize handles, (b) rotate grip circle, (c) inside poly = move,
            // (d) outside = nothing. Rotation lives ONLY on the dedicated grip now (s64-R9e) —
            // outside-poly clicks no longer rotate (they used to snap cropAngle to the absolute
            // cursor angle = the "jump" bug).
            const float PI = 3.14159265358979323846f;
            Rect screenPt{x, y, 1, 1};
            RectF pagePt = dm->CvtFromScreen(screenPt, pageNo);
            float cx = box.x + box.dx * 0.5f, cy = box.y + box.dy * 0.5f;
            float rad = win->archTools.cropAngle * PI / 180.0f;
            float cosA = cosf(rad), sinA = sinf(rad);
            float dx = pagePt.x - cx, dy = pagePt.y - cy;
            float lx = cx + cosA * dx + sinA * dy;
            float ly = cy - sinA * dx + cosA * dy;
            bool inside = (lx >= box.x && lx <= box.x + box.dx && ly >= box.y && ly <= box.y + box.dy);
            bool grip = (handle == ResizeHandle::None) && CropRotateGripHit(win, Point{x, y}, box, pageNo);
            if (handle != ResizeHandle::None) {
                // resize (existing R8 path). Handles always win over rotate:
                // never leave a stale rotate flag set from a previous gesture.
                win->archTools.cropRotating = false;
            } else if (grip) {
                // Rotate drag on the grip. Store the box angle at press; the move handler adds
                // (curAng - startAng) as a RELATIVE delta — cropAngle is never overwritten
                // absolutely (s64-R9e jump fix).
                win->archTools.cropRotating = true;
                win->archTools.cropRotateStartAngle = win->archTools.cropAngle;
            } else if (inside) {
                win->archTools.cropRotating = false; // move interior
            } else {
                // Outside the box and not on the grip: nothing.
                LogInfo("[crop] mouse-down: outside box, no action (toolMode=6)");
                return;
            }
            LogInfo("[crop] mouse-down: cropResizeHandle=%d grip=%d inside=%d -> rotating=%d (toolMode=6)",
                    win->archTools.cropResizeHandle, grip ? 1 : 0, inside ? 1 : 0, win->archTools.cropRotating ? 1 : 0);
            win->archTools.cropDragState = 1;
            win->dragStart = Point{x, y};
            win->dragPrevPos = Point{x, y};
            win->archTools.cropBboxStartPage = win->archTools.cropBboxPage;
            SetCapture(win->hwndCanvas);
            win->mouseAction = MouseAction::Dragging;
            ScheduleRepaint(win, 0);
            return;
        }
    }

    // TUMATRA-FORK(s64-R9i): crop owns clicks on scanned pages — a click the crop
    // handler didn't consume (outside the box, or no crop drag started) is dropped
    // here instead of falling through to annotation/link/selection handling.
    if (cropMode) {
        return;
    }

    if (IsRightDragging(win)) {
        return;
    }

    RefHoverOnCanvasLeftButtonDown(win->refHover, win->hwndCanvas);

    if (MouseAction::Scrolling == win->mouseAction) {
        win->mouseAction = MouseAction::None;
        return;
    }

    if (win->mouseAction != MouseAction::None) {
        // this can be MouseAction::SelectingText (4)
        // can't reproduce it so far
        logf("OnMouseLeftButtonDown: win->mouseAction=%d\n", (int)win->mouseAction);
        // ReportIf(win->mouseAction != MouseAction::Idle);
        win->mouseAction = MouseAction::None;
        return;
    }

    HwndSetFocus(win->hwndFrame);
    DisplayModel* dm = win->AsFixed();
    ReportIf(!dm);
    if (!dm) {
        return;
    }
    Point pt{x, y};

    // remember how this sequence started: WM_CONTEXTMENU, which a long press
    // turns into, doesn't say whether a finger or a mouse produced it
    win->selection.lastInputWasTouch = IsMouseMessageFromTouch();
    win->selection.touchDownPos = pt;
    win->selection.touchDownTime = (DWORD)GetMessageTime();
    if (win->selection.lastInputWasTouch) {
        logf("touch: down at %d,%d, handles=%d, mouseAction=%d\n", x, y, (int)win->selection.touchSelHandles,
             (int)win->mouseAction);
        // when touch arrives as mouse messages rather than gestures, this is
        // what turns a held finger into a long press (issue #538)
        SetTimer(win->hwndCanvas, kTouchLongPressTimerID, kTouchLongPressMs, nullptr);
    }

    // grabbing a touch selection handle drags that end of the selection rather
    // than starting a new one (issue #538)
    TouchSelHandle handle = HitTestTouchSelHandle(win, x, y);
    if (handle != TouchSelHandle::None) {
        logf("touch: grabbed %s handle at %d,%d\n", TouchSelHandleName(handle), x, y);
        win->selection.touchSelDragging = handle;
        win->mouseAction = MouseAction::None;
        SetCapture(win->hwndCanvas);
        return;
    }

    WindowTab* tab = win->CurrentTab();
    // PDF form filling: clicking a checkbox / radio-button toggles it; clicking a
    // text or choice field starts in-place editing. Widgets are hit-tested on
    // their own list (GetWidgetAtPos), separate from markup annotations. Consume
    // the click in either case so it doesn't start a drag/selection.
    Annotation* widget = dm->GetWidgetAtPos(pt);
    if (ToggleFormButton(widget)) {
        MainWindowRerender(win);
        win->mouseAction = MouseAction::None;
        return;
    }
    if (StartFormFieldEdit(win, widget)) {
        win->mouseAction = MouseAction::None;
        return;
    }

    // Resize handles sit outside the selected annotation's rect. Check them
    // before hit-testing other annotations: otherwise an overlapping annot
    // steals the click, selection jumps, and we resize the wrong one (#5818).
    ResizeHandle resizeHandle = ResizeHandle::None;
    if (tab->selectedAnnotation && AnnotationCanBeResized(tab->selectedAnnotation->type)) {
        resizeHandle = GetResizeHandleAt(win, pt, tab->selectedAnnotation);
    }
    if (resizeHandle != ResizeHandle::None) {
        StartAnnotationResize(win, tab->selectedAnnotation, pt, resizeHandle);
        win->dragStartPending = true;
        win->dragStart = pt;
        win->textDragPending = false;
        return;
    }

    Annotation* annot = dm->GetAnnotationAtPos(pt, tab->selectedAnnotation);
    bool isMoveableAnnot = annot && AnnotationCanBeMoved(annot->type);
    if (isMoveableAnnot) {
        if (annot == tab->selectedAnnotation) {
            // dragging the selected annotation. do nothing here, just start dragging in mouse move
        } else if (tab->editAnnotsWindow || tab->selectedAnnotation) {
            // clicking on a different annotation while edit annotations window is open. or
            // other annotation is selected, select the clicked annotation and start dragging yet
            SetSelectedAnnotation(tab, annot);
        } else {
            isMoveableAnnot = false;
        }
    }

    if (isMoveableAnnot) {
        StartAnnotationDrag(win, annot, pt);
    } else {
        ReportIf(win->linkOnLastButtonDown);
        IPageElement* pageEl = dm->GetElementAtPos(pt, nullptr);
        if (pageEl) {
            if (pageEl->Is(kindPageElementDest)) {
                win->linkOnLastButtonDown = pageEl;
            }
        }
    }

    win->dragStartPending = true;
    win->dragStart = pt;
    win->textDragPending = false;

    // - without modifiers, clicking on text starts a text selection
    //   and clicking somewhere else starts a drag
    // - pressing Shift forces dragging
    // - pressing Ctrl forces a rectangular selection
    // - pressing Ctrl+Shift forces text selection
    // - not having CopySelection permission forces dragging
    bool isShift = IsShiftPressed();
    bool isCtrl = IsCtrlPressed();
    bool canCopy = HasPermission(Perm::CopySelection);
    bool isOverText = win->AsFixed()->IsOverText(pt);

    // triple-click selects the whole line (issue #694). Must come before the
    // "already selected text" check below, because the 3rd click lands inside
    // the word that the 2nd click (double-click) just selected.
    if (canCopy && !isShift && !isCtrl && isOverText && IsTripleClick(x, y)) {
        int pageNo = dm->GetPageNoByPoint(pt);
        if (win->ctrl->ValidPageNo(pageNo)) {
            PointF ptf = dm->CvtFromScreen(pt, pageNo);
            dm->textSelection->SelectLineAt(pageNo, ptf.x, ptf.y);
            UpdateTextSelection(win, false);
            win->selection.selectingByWord = false; // a drag now extends by glyph, not word
            win->selection.showSelection = true;
            win->selection.selectionRect = Rect(x, y, 0, 0);
            win->mouseAction = MouseAction::SelectingText;
            win->dragStartPending = false;
            SetCapture(win->hwndCanvas);
            SetTimer(win->hwndCanvas, SMOOTHSCROLL_TIMER_ID, SMOOTHSCROLL_DELAY_IN_MS, nullptr);
            ScheduleRepaint(win, 0);
            gLastWordSelectTime = 0; // so a 4th click doesn't re-trigger
        }
        return;
    }

    // Move / resize an existing rectangular (Ctrl+drag) selection, like the crop
    // rectangle in the save-crop-resize image dialog. Before the drag-out check
    // below: a rectangle is usually drawn over text, and that check would claim
    // every press inside it, so the rectangle could never be moved or resized.
    // Dragging out has nothing to offer here anyway -- a rectangular selection
    // holds no glyphs (that is what IsRectangularSelection tests).
    if (canCopy && !isShift && !isCtrl && IsRectangularSelection(win)) {
        SelectionDragEdge edge = HitTestRectangularSelection(win, x, y);
        if (edge != SelectionDragEdge::None) {
            if (StartRectangularSelectionEdit(win, x, y, edge)) {
                return;
            }
        }
    }

    // if clicking on already selected text, prepare for drag-out instead of new selection
    if (canCopy && !isShift && !isCtrl && isOverText && win->selection.showSelection && IsPointInSelection(win, pt)) {
        win->textDragPending = true;
        win->linkOnLastButtonDown = nullptr;
        SetCapture(win->hwndCanvas);
        return;
    }

    // if clicking on an image, prepare for image drag-out. skip full-page
    // images (e.g. scanned pages), where click-and-drag should pan instead.
    if (canCopy && !isShift && !isCtrl && !isOverText) {
        int elPageNo = -1;
        IPageElement* pageEl = dm->GetElementAtPos(pt, &elPageNo);
        if (pageEl && pageEl->Is(kindPageElementImage)) {
            if (!IsFullPageImage(dm, pageEl, elPageNo)) {
                logf("[drag] image drag-out prepared (page %d)\n", elPageNo);
                win->imageDragPending = true;
                win->imageDragElement = pageEl;
                win->imageDragPageNo = elPageNo;
                win->linkOnLastButtonDown = nullptr;
                SetCapture(win->hwndCanvas);
                return;
            }
            logf("[drag] image at pos skipped as full-page (page %d)\n", elPageNo);
        }
    }

    // A finger doesn't rubber-band: dragging pans the page and a long press
    // selects, so letting touch start a selection here only flashes a
    // rectangle before the gesture takes over (issue #538).
    bool startDrag = resizeHandle != ResizeHandle::None || isMoveableAnnot || !canCopy ||
                     win->selection.lastInputWasTouch || (isShift || !isOverText) && !isCtrl;
    if (startDrag) {
        StartMouseDrag(win, x, y);
    } else {
        OnSelectionStart(win, x, y, key);
    }
}

static void FinalizeArchMeasurement(MainWindow* win, DisplayModel* /*dm*/, int pageNo) {
    // point1/point2 are stored in page coords (survive pan/zoom)
    PointF pagePt1 = win->archTools.point1;
    PointF pagePt2 = win->archTools.point2;
    float dxPage = fabsf(pagePt2.x - pagePt1.x);
    float dyPage = fabsf(pagePt2.y - pagePt1.y);
    float lenPage = sqrtf(dxPage * dxPage + dyPage * dyPage);

    ArchMeasurement meas;
    meas.pageNo = pageNo;
    meas.p1x = pagePt1.x;
    meas.p1y = pagePt1.y;
    meas.p2x = pagePt2.x;
    meas.p2y = pagePt2.y;
    meas.unit = win->archTools.unit; // stored but not used for display anymore

    auto& ps = win->archTools.GetScaleForPage(pageNo);
    if (ps.scaleSet && ps.scaleFactor > 0.0f) {
        // archScaleFactor is now page units per METER (canonical)
        // Result is in METERS
        meas.x = dxPage / ps.scaleFactor;
        meas.y = dyPage / ps.scaleFactor;
        meas.len = lenPage / ps.scaleFactor;
        meas.scaled = true;
    } else {
        // No scale defined: store page units, mark as unscaled
        meas.x = dxPage;
        meas.y = dyPage;
        meas.len = lenPage;
        meas.scaled = false;
    }

    int idx = win->archTools.measurements.Append(meas);

    const WCHAR* unitNames[] = {L"mm", L"cm", L"m", L"in", L"ft"};
    LogInfo(
        "[arch] FinalizeArchMeasurement: idx=%d p1=(%.2f,%.2f) p2=(%.2f,%.2f) dx=%.2f dy=%.2f len=%.2f scaled=%d "
        "factor=%.4f unit=%s",
        idx, pagePt1.x, pagePt1.y, pagePt2.x, pagePt2.y, meas.x, meas.y, meas.len, meas.scaled, ps.scaleFactor,
        unitNames[win->archTools.unit]);

    win->archTools.dragLine = 0; // ready for next measurement
    ScheduleRepaint(win, 0);
}

// FinalizeAlign — compute angle vs nearer axis, rotation to axis-align the line,
// and the page crop rect (mediabox rotated so the line is axis-aligned, mediabox
// W:H preserved). Ephemeral result stored in win->archTools.alignLine.
static void FinalizeAlign(MainWindow* win, DisplayModel* dm, int pageNo) {
    PointF p1 = win->archTools.point1;
    PointF p2 = win->archTools.point2;
    float dx = p2.x - p1.x;
    float dy = p2.y - p1.y;
    float len = sqrtf(dx * dx + dy * dy);

    MainWindow::AlignLine& al = win->archTools.alignLine;
    al = MainWindow::AlignLine{};
    al.pageNo = pageNo;
    al.p1 = p1;
    al.p2 = p2;
    al.defined = (len > 1.0f);

    if (!al.defined) {
        win->archTools.dragLine = 0;
        ScheduleRepaint(win, 0);
        return;
    }

    // Angle of the line vs vertical axis (0° = vertical) and vs horizontal axis.
    // Screen Y grows downward, so atan2f(dx, dy) = deviation from vertical.
    const float kDegPerRad = 180.0f / 3.141592653589793f;
    float angleToVertical = atan2f(dx, dy) * kDegPerRad;
    float angleToHorizontal = atan2f(dy, dx) * kDegPerRad;
    // Normalize to [-90, 90] (a line is un-oriented: 100° == -80°)
    auto normDeg = [](float a) {
        while (a > 90.0f) a -= 180.0f;
        while (a < -90.0f) a += 180.0f;
        return a;
    };
    angleToVertical = normDeg(angleToVertical);
    angleToHorizontal = normDeg(angleToHorizontal);

    // Nearer axis: whichever deviation is smaller. measuredAngleDeg = deviation.
    if (fabsf(angleToVertical) <= fabsf(angleToHorizontal)) {
        al.axis = 0; // vertical
        al.measuredAngleDeg = angleToVertical;
    } else {
        al.axis = 1; // horizontal
        al.measuredAngleDeg = angleToHorizontal;
    }

    // Rotation (degrees, + = CCW) to bring the line onto the chosen axis.
    // R7: single absolute angle from pristine (no delta-sum accumulation).
    // s64-R9h sign chain: screen-CW angle theta = -phi (PDF rotation phi). The horizontal branch
    // needs phi = +angleToHorizontal (theta = -beta zeroes the final polar beta'), so its residual
    // is +angleToHorizontal; the vertical branch was already exact with -angleToVertical.
    float residual = al.axis == 0 ? -angleToVertical : +angleToHorizontal;
    float totalAngle = residual;
    float rad = totalAngle * 3.141592653589793f / 180.0f;
    float c = cosf(rad), s = sinf(rad);

    // Crop rect: mediabox rotated by `rad` about page center → axis-aligned bbox,
    // clamped to mediabox, then scaled to preserve mediabox W:H.
    // Crop rect must be derived from the ORIGINAL page mediabox so the bbox
    // never compounds across fine-tunes (s64-R6). After an R3 apply,
    // PageMediabox() returns the grown rotated box; use pristine state when
    // captured, else the live mediabox (pre-first-apply). cropRectPage stays in
    // ORIGINAL page coords (EngineMupdf.cpp:6869/7242).
    EngineBase* engine = dm->GetEngine();
    EngineMupdf* em = AsEngineMupdf(dm->GetEngine());
    RectF origMediabox{};
    if (em) {
        for (const auto& ps : em->pristinePageStates) {
            if (ps.pageNo == pageNo && ps.hasState) {
                origMediabox = RectF{ps.mediaBox.x0, ps.mediaBox.y0, ps.mediaBox.x1 - ps.mediaBox.x0,
                                     ps.mediaBox.y1 - ps.mediaBox.y0};
                break;
            }
        }
    }
    if (origMediabox.dx <= 0.0f || origMediabox.dy <= 0.0f) {
        origMediabox = engine->PageMediabox(pageNo);
    }
    RectF mediabox = origMediabox;
    PointF center{(mediabox.x + mediabox.Right()) / 2.0f, (mediabox.y + mediabox.Bottom()) / 2.0f};
    PointF corners[4] = {
        PointF{mediabox.x, mediabox.y},
        PointF{mediabox.Right(), mediabox.y},
        PointF{mediabox.Right(), mediabox.Bottom()},
        PointF{mediabox.x, mediabox.Bottom()},
    };
    float minX = corners[0].x, minY = corners[0].y, maxX = corners[0].x, maxY = corners[0].y;
    for (int i = 0; i < 4; i++) {
        float cx = corners[i].x - center.x;
        float cy = corners[i].y - center.y;
        float rx = cx * c - cy * s;
        float ry = cx * s + cy * c;
        float wx = rx + center.x;
        float wy = ry + center.y;
        if (wx < minX) minX = wx;
        if (wy < minY) minY = wy;
        if (wx > maxX) maxX = wx;
        if (wy > maxY) maxY = wy;
    }
    RectF bbox{minX, minY, maxX - minX, maxY - minY};
    // Clamp to mediabox
    if (bbox.x < mediabox.x) bbox.x = mediabox.x;
    if (bbox.y < mediabox.y) bbox.y = mediabox.y;
    if (bbox.Right() > mediabox.Right()) bbox.x = mediabox.Right() - bbox.dx;
    if (bbox.Bottom() > mediabox.Bottom()) bbox.y = mediabox.Bottom() - bbox.dy;
    // Preserve mediabox W:H aspect
    float mbAspect = mediabox.dx / mediabox.dy;
    if (bbox.dx > 0.0f && bbox.dy > 0.0f) {
        float bboxAspect = bbox.dx / bbox.dy;
        if (bboxAspect > mbAspect) {
            bbox.dy = bbox.dx / mbAspect;
        } else {
            bbox.dx = bbox.dy * mbAspect;
        }
    }
    al.cropRectPage = bbox;
    al.defined = true;

    // Preview gating (s64-R2): apply in-memory for visual preview only.
    // Does NOT add to pendingGeomEdits (committed edits for save).
    // Preview is promoted on Apply button click, discarded on panel close/tool switch.
    if (dm && dm->GetEngine()) {
        if (em && em->ApplyPreviewGeometry(pageNo, totalAngle, bbox, dm)) {
            // Preview applied successfully - visual deskew active.
            // Note: modifiedPageGeometry NOT set (not committed for save).
            ToolbarUpdateStateForWindow(win, false);
        } else {
            // Page has engine annotations (flashcard/highlight) — reject silently
            // to avoid annotation coordinate drift. Show UI notification.
            FzPageInfo* pageInfo = nullptr;
            // Quick check: try to get page info from engine
            if (pageNo >= 1 && pageNo <= em->pageCount) {
                pageInfo = em->pages[pageNo - 1];
            }
            if (pageInfo && (pageInfo->annotsLoaded)) {
                bool hasAnnot = false;
                for (auto* annot : pageInfo->annotations) {
                    if (annot && annot->pdfannot) {
                        hasAnnot = true;
                        break;
                    }
                }
                for (auto* widget : pageInfo->widgets) {
                    if (widget && widget->pdfannot) {
                        hasAnnot = true;
                        break;
                    }
                }
                if (hasAnnot) {
                    NotificationCreateArgs nargs;
                    nargs.hwndParent = win->hwndCanvas;
                    nargs.groupId = kNotifActionResponse;
                    nargs.warning = true;
                    nargs.timeoutMs = 5000;
                    nargs.delayInMs = 500;
                    nargs.noClose = true;
                    Str fmtStr = _TRA("Crop Align: page has annotations and cannot be realigned");
                    nargs.msg = fmt(fmtStr.s);
                    ShowNotification(nargs);
                }
            }
        }
    }

    win->archTools.dragLine = 0; // ready for next align (after discard/reset)
    LogInfo(
        "[arch +%llums] FinalizeAlign: page=%d p1=(%.2f,%.2f) p2=(%.2f,%.2f) angle=%.1f° axis=%d "
        "crop=(%.2f,%.2f,%.2f,%.2f)",
        (unsigned long long)ArchElapsedMs(), pageNo, p1.x, p1.y, p2.x, p2.y, al.measuredAngleDeg, al.axis,
        al.cropRectPage.x, al.cropRectPage.y, al.cropRectPage.dx, al.cropRectPage.dy);
    // R7: after a single apply the align line disappears; the page content is
    // deskewed in place. The user draws a new line only after ESC / toggle-off reset.
    win->archTools.alignLine = MainWindow::AlignLine{};
    ScheduleRepaint(win, 0);
}

static void OnMouseLeftButtonUp(MainWindow* win, int x, int y, WPARAM key) {
    // TUMATRA-FORK(s64-R9f): align owns clicks on scanned pages — see OnMouseLeftButtonDown
    const bool alignMode = gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 5;
    // TUMATRA-FORK(s64-R9i): crop owns the up stream on scanned pages too (toolMode==6)
    const bool cropMode = gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 6;
    // Capture tool: finish a region drag -> copy to clipboard at doc DPI,
    // then auto-exit capture mode.
    if (!alignMode && !cropMode && win->captureTool.on && win->mouseAction == MouseAction::Dragging && win->AsFixed() &&
        GetCapture() == win->hwndCanvas) {
        ReleaseCapture();
        win->mouseAction = MouseAction::None;
        if (IsDragDistance(x, win->captureTool.dragStart.x, y, win->captureTool.dragStart.y)) {
            CaptureToolExecute(win); // renders + copies + auto-exits + repaints
        } else {
            // click-like: no capture, just exit mode
            win->captureTool.on = false;
            win->captureTool.pageRect = RectF{};
            SetCanvasCursor(win, IDC_ARROW);
            ScheduleRepaint(win, 0);
        }
        return;
    }

    // Edit mode: finish the image bbox drag
    if (!alignMode && !cropMode && win->editTools.dragEditIdx >= 0) {
        if (GetCapture() == win->hwndCanvas) {
            ReleaseCapture();
        }
        EditToolsImageDragEnd(win);
        win->mouseAction = MouseAction::None;
        HwndInvalidate(win->hwndCanvas);
        return;
    }

    // item 4 (blue lag line): drag end — release the capture + the flag (the pref keeps the
    // last O; every reader clamps it)
    if (win->autoScroll.autorollerLagDragging) {
        if (GetCapture() == win->hwndCanvas) ReleaseCapture();
        win->autoScroll.autorollerLagDragging = false;
        win->mouseAction = MouseAction::None;
        return;
    }

    if (!alignMode && !cropMode && win->trimDragging) {
        if (GetCapture() == win->hwndCanvas) ReleaseCapture();
        win->trimDragging = false;
        win->trimConfigDragLine = 0;
        win->trimDragPageNo = 0;
        win->mouseAction = MouseAction::None;
        return;
    }

    // Arch Tools: handle scale/measure mouse up (drag case)
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode != 0 && win->archTools.dragLine == 1 &&
        win->AsFixed()) {
        DisplayModel* dm = win->AsFixed();
        int pageNo = dm->CurrentPageNo();
        if (dm->ValidPageNo(pageNo)) {
            if (GetCapture() == win->hwndCanvas) ReleaseCapture();
            win->mouseAction = MouseAction::None;

            if (win->archTools.dragMoved) {
                // Drag case: finalize the line (point1/point2 already page coords)
                if (win->archTools.toolMode == 1) { // Scale mode
                    // Re-apply Shift constraint at release for correctness
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                        PointF p1page = win->archTools.point1;
                        float dx = win->archTools.point2.x - p1page.x;
                        float dy = win->archTools.point2.y - p1page.y;
                        if (fabsf(dx) > fabsf(dy)) {
                            win->archTools.point2.y = p1page.y;
                        } else {
                            win->archTools.point2.x = p1page.x;
                        }
                    }
                    win->archTools.dragLine = 2;
                    PointF p1page = win->archTools.point1;
                    PointF p2page = win->archTools.point2;
                    auto& ps = win->archTools.GetScaleForPage(pageNo);
                    // per-page flag is what OnOk validates (see click path above)
                    ps.scaleLineDefined = true;
                    ps.scaleLineP1x = p1page.x;
                    ps.scaleLineP1y = p1page.y;
                    ps.scaleLineP2x = p2page.x;
                    ps.scaleLineP2y = p2page.y;
                    LogInfo("[arch] OnMouseLeftButtonUp: drag finalized mode=scale p1=(%.2f,%.2f) p2=(%.2f,%.2f)",
                            p1page.x, p1page.y, p2page.x, p2page.y);
                    ScheduleRepaint(win, 0);
                } else if (win->archTools.toolMode == 2) { // Measure mode
                    // Re-apply Shift constraint at release for correctness
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                        PointF p1page = win->archTools.point1;
                        float dx = win->archTools.point2.x - p1page.x;
                        float dy = win->archTools.point2.y - p1page.y;
                        if (fabsf(dx) > fabsf(dy)) {
                            win->archTools.point2.y = p1page.y;
                        } else {
                            win->archTools.point2.x = p1page.x;
                        }
                    }
                    LogInfo("[arch] OnMouseLeftButtonUp: drag finalized mode=measure, finalizing measurement");
                    FinalizeArchMeasurement(win, dm, pageNo);
                } else if (win->archTools.toolMode == 3) {
                    // Radius mode: the drag drew the chord — next click drops
                    // the arc bulge point
                    win->archTools.dragLine = 2;
                    win->archTools.dragMoved = false;
                    win->archTools.dragStartPos = Point{x, y};
                    LogInfo("[arch] Radius: chord dragged, waiting for arc bulge point");
                    ScheduleRepaint(win, 0);
                } else if (win->archTools.toolMode == 4) {
                    // Reference line: a drag finalizes the guide immediately
                    win->archTools.dragLine = 0;
                    FinalizeArchReferenceLine(win, pageNo);
                } else if (win->archTools.toolMode == 5) {
                    // Align mode: drag finalized → compute angle/axis/cropRectPage
                    // Re-apply Shift constraint at release for correctness
                    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                        PointF p1page = win->archTools.point1;
                        float dx = win->archTools.point2.x - p1page.x;
                        float dy = win->archTools.point2.y - p1page.y;
                        if (fabsf(dx) > fabsf(dy)) {
                            win->archTools.point2.y = p1page.y;
                        } else {
                            win->archTools.point2.x = p1page.x;
                        }
                    }
                    LogInfo("[arch] OnMouseLeftButtonUp: drag finalized mode=align, finalizing align");
                    FinalizeAlign(win, dm, pageNo);
                }
            } else {
                // Click case: keep archDragLine=1, wait for second click
                // (handled in OnMouseLeftButtonDown)
                LogInfo("[arch] OnMouseLeftButtonUp: click (no drag), waiting for 2nd click (mode=%d)",
                        win->archTools.toolMode);
            }
            return;
        }
    }

    // Arch page-crop: end the drag (toolMode 6). The box stays on the canvas until
    // Apply commits it or a tool switch / ESC discards it.
    if (gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 6 && win->archTools.cropDragState == 1 &&
        GetCapture() == win->hwndCanvas) {
        ReleaseCapture();
        win->mouseAction = MouseAction::None;
        win->archTools.cropDragState = 0;
        win->archTools.cropResizeHandle = 0;
        win->archTools.cropRotating = false;
        ScheduleRepaint(win, 0);
    }

    // TUMATRA-FORK(s64-R9i): crop owns the up stream — a release the crop drag
    // didn't consume is dropped here so selection/annotation consumers below
    // never fire while the crop tool is active.
    if (cropMode) {
        return;
    }

    DisplayModel* dm = win->AsFixed();
    ReportIf(!dm);
    if (!dm) {
        return;
    }

    if (win->selection.lastInputWasTouch) {
        DWORD heldMs = (DWORD)GetMessageTime() - win->selection.touchDownTime;
        logf("touch: up at %d,%d after %dms, dragging=%s, mouseAction=%d\n", x, y, (int)heldMs,
             TouchSelHandleName(win->selection.touchSelDragging), (int)win->mouseAction);
    }
    KillTimer(win->hwndCanvas, kTouchLongPressTimerID);
    // let go of a touch selection handle; the handles stay up so the selection
    // can be adjusted again (issue #538)
    if (win->selection.touchSelDragging != TouchSelHandle::None) {
        win->selection.touchSelDragging = TouchSelHandle::None;
        if (GetCapture() == win->hwndCanvas) {
            ReleaseCapture();
        }
        return;
    }

    // click on selected text without dragging: clear selection
    if (win->textDragPending) {
        win->textDragPending = false;
        win->dragStartPending = false;
        if (GetCapture() == win->hwndCanvas) {
            ReleaseCapture();
        }
        DeleteOldSelectionInfo(win, true);
        return;
    }

    // click on image without dragging: just cancel
    if (win->imageDragPending) {
        win->imageDragPending = false;
        win->imageDragElement = nullptr;
        win->imageDragPageNo = -1;
        win->dragStartPending = false;
        if (GetCapture() == win->hwndCanvas) {
            ReleaseCapture();
        }
        return;
    }

    auto ma = win->mouseAction;
    if (MouseAction::None == ma || IsRightDragging(win)) {
        return;
    }

    // Left-up during middle-click / CmdStartAutoScroll mode stops auto-scroll.
    // Also covers the crash-report case of a left-up after the down was lost
    // (different hwnd, focus change, etc.) — just reset cleanly.
    if (MouseAction::Scrolling == ma) {
        win->mouseAction = MouseAction::None;
        win->xScrollSpeed = 0;
        win->yScrollSpeed = 0;
        win->xScrollAccum = 0;
        win->yScrollAccum = 0;
        KillTimer(win->hwndCanvas, kAutoScrollTimerID);
        SetCanvasCursor(win, IDC_ARROW);
        return;
    }

    // Click without move: dragStartPending is still true, so this is a click not a drag.
    bool didDragMouse = !win->dragStartPending || IsDragDistance(x, win->dragStart.x, y, win->dragStart.y);
    if (MouseAction::Dragging == ma) {
        if (win->annotationBeingResized) {
            StopAnnotationResize(win, !didDragMouse);
            // Trigger cursor update after resize
            SendMessageW(win->hwndCanvas, WM_SETCURSOR, 0, 0);
        } else {
            StopMouseDrag(win, x, y, !didDragMouse);
        }
    } else {
        OnSelectionStop(win, x, y, !didDragMouse);
        if (MouseAction::Selecting == ma && win->selection.showSelection) {
            win->selection.selectionMeasure = dm->CvtFromScreen(win->selection.selectionRect).Size();
        }
    }

    win->mouseAction = MouseAction::None;

    Point pt(x, y);
    int pageNo = dm->GetPageNoByPoint(pt);
    PointF ptPage = dm->CvtFromScreen(pt, pageNo);

    // TODO: win->linkHandler->GotoLink might spin the event loop
    IPageElement* link = win->linkOnLastButtonDown;
    win->linkOnLastButtonDown = nullptr;

    WindowTab* tab = win->CurrentTab();
    if (didDragMouse) {
        // no-op
        return;
    }

    if (PM_BLACK_SCREEN == win->presentation || PM_WHITE_SCREEN == win->presentation) {
        /* return from white/black screens in presentation mode */
        win->ChangePresentationMode(PM_ENABLED);
        return;
    }

    if (IsCtrlPressed() && win->annotationUnderCursor) {
        // a flashcard highlight is not a plain annotation: ctrl+click routes
        // to the flashcard Lista panel instead of the annotation editor
        // (user spec, 2026-10-10)
        Annotation* annotUnderCursor = win->annotationUnderCursor;
        if (str::StartsWith(Author(annotUnderCursor), StrL("TumatraPDF-Flashcard"))) {
            logf("[fc] ctrl+click on flashcard highlight - opening Lista panel\n");
            if (!win->flashcard.on) {
                // the panel only exists in flashcard mode; turn it on first
                HwndSendCommand(win->hwndFrame, CmdFlashcardToggle);
            }
            FlashcardSidebarShow(win);

            // Identify the clicked card by matching the annotation's page + bounds
            // to a flashcard's key (same algorithm as FlashcardLoadFromDocument)
            int annotPageNo = annotUnderCursor->pageNo;
            RectF annotBounds = annotUnderCursor->bounds;
            u64 cardKey = FlashcardKey(annotPageNo, annotBounds);

            WindowTab* curTab = win->CurrentTab();
            if (curTab && curTab->flashcard.cardsLoaded) {
                for (int i = 0; i < len(curTab->flashcard.cards); i++) {
                    if (curTab->flashcard.cards[i].key == cardKey) {
                        logf("[fc] ctrl+click matched card idx=%d key=%llu\n", i, cardKey);
                        FlashcardSidebarSelectAndScrollToCard(win, i);
                        break;
                    }
                }
            } else {
                logf("[fc] ctrl+click - cards not loaded yet, cannot select\n");
            }
            return;
        }
        ShowEditAnnotationsWindow(tab, win->annotationUnderCursor);
        return;
    }

    if (win->annotationUnderCursor && (tab->selectedAnnotation || tab->editAnnotsWindow)) {
        SetSelectedAnnotation(tab, win->annotationUnderCursor);
        return;
    }

    if (link && link->GetRect().Contains(ptPage)) {
        /* follow an active link */
        IPageDestination* dest = link->AsLink();
        // highlight the clicked link (as a reminder of the last action once the user returns)
        Kind kind = nullptr;
        if (dest) {
            kind = dest->GetKind();
        }
        if ((kindDestinationLaunchURL == kind || kindDestinationLaunchFile == kind)) {
            DeleteOldSelectionInfo(win, true);
            tab->selectionOnPage = SelectionOnPage::FromRectangle(dm, dm->CvtToScreen(pageNo, link->GetRect()));
            win->selection.showSelection = tab->selectionOnPage != nullptr;
            ScheduleRepaint(win, 0);
        }
        SetCanvasCursor(win, IDC_ARROW);

        // Ctrl+click on internal link: open in new tab and navigate there
        bool isInternal = (kindDestinationLaunchURL != kind && kindDestinationLaunchFile != kind);
        if (IsCtrlPressed() && dest && isInternal && tab->filePath) {
            LoadArgs args(tab->filePath, win);
            args.showWin = true;
            args.noPlaceWindow = true;
            args.forceReuse = false;
            MainWindow* newWin = LoadDocument(&args);
            if (newWin && newWin->IsDocLoaded()) {
                newWin->linkHandler->ScrollTo(dest);
            }
            return;
        }

        win->ctrl->HandleLink(dest, win->linkHandler);
        // win->linkHandler->GotoLink(dest);
        return;
    }

    if (win->selection.showSelection) {
        // A click that wasn't a drag, on empty space (clicking text starts a new
        // selection instead): drop the selection, like every other text UI does.
        // This used to go through ClearSearchResult(), which cleared the
        // selection as a side effect until #5737 made find highlights and the
        // selection independent -- leaving Esc as the only way out (issue #5881)
        DeleteOldSelectionInfo(win, true);
        ScheduleRepaint(win, 0);
        return;
    }

    if (win->fwdSearchMark.show && gGlobalPrefs->forwardSearch.highlightPermanent) {
        /* if there's a permanent forward search mark, hide it */
        win->fwdSearchMark.show = false;
        ScheduleRepaint(win, 0);
        return;
    }

    if (PM_ENABLED == win->presentation) {
        /* in presentation mode, change pages on left/right-clicks */
        if ((key & MK_SHIFT)) {
            tab->ctrl->GoToPrevPage();
        } else {
            tab->ctrl->GoToNextPage();
        }
        ReadAloudOnUserViewChanged(win);
        return;
    }
}

bool gDisableInteractiveInverseSearch = false;

static void OnMouseLeftButtonDblClk(MainWindow* win, int x, int y, WPARAM key) {
    // lf("Left button clicked on %d %d", x, y);
    auto isLeft = bit::IsMaskSet(key, (WPARAM)MK_LBUTTON);
    if (gGlobalPrefs->enableTeXEnhancements && !gDisableInteractiveInverseSearch && isLeft) {
        bool dontSelect = OnInverseSearch(win, x, y);
        if (dontSelect) {
            return;
        }
    }

    DisplayModel* dm = win->AsFixed();
    // note: before 3.5 double-click used to turn 2 pages
    // OnMouseLeftButtonDown(win, x, y, key);
    Point mousePos = Point(x, y);
    bool isOverText = dm->IsOverText(mousePos);

    if (isLeft && (win->presentation || win->isFullScreen)) {
        // in fullscreen we allow to exit by tapping in upper right corner
        constexpr int kCornerSize = 64;
        Rect r = HwndClientRect(win->hwndCanvas);
        if (!isOverText && (x >= (r.dx - kCornerSize)) && (y < kCornerSize)) {
            ExitFullScreen(win);
            return;
        }
    }

    int elementPageNo = -1;
    IPageElement* pageEl = dm->GetElementAtPos(mousePos, &elementPageNo);
    if (isOverText) {
        int pageNo = dm->GetPageNoByPoint(mousePos);
        if (win->ctrl->ValidPageNo(pageNo)) {
            PointF pt = dm->CvtFromScreen(mousePos, pageNo);
            dm->textSelection->SelectWordAt(dm->VirtualToPhysical(pageNo), pt.x, pt.y);
            UpdateTextSelection(win, false);
            // remember this double-click so a quick 3rd click nearby is detected
            // as a triple-click (line selection, issue #694)
            gLastWordSelectTime = (DWORD)GetMessageTime();
            gLastWordSelectPos = Point(x, y);
            // keep the gesture active so dragging after the double-click extends
            // the selection a word at a time (issue #4761). dragStartPending is
            // cleared so that releasing without dragging keeps the whole word.
            win->selection.selectingByWord = true;
            win->selection.showSelection = true;
            win->selection.selectionRect = Rect(x, y, 0, 0);
            win->mouseAction = MouseAction::SelectingText;
            win->dragStartPending = false;
            SetCapture(win->hwndCanvas);
            SetTimer(win->hwndCanvas, SMOOTHSCROLL_TIMER_ID, SMOOTHSCROLL_DELAY_IN_MS, nullptr);
            ScheduleRepaint(win, 0);
        }
        return;
    }

    if (!pageEl) {
        return;
    }
    if (pageEl->Is(kindPageElementDest)) {
        // speed up navigation in a file where navigation links are in a fixed position
        OnMouseLeftButtonDown(win, x, y, key);
    } else if (pageEl->Is(kindPageElementImage)) {
        // select an image that could be copied to the clipboard
        Rect rc = dm->CvtToScreen(elementPageNo, pageEl->GetRect());

        DeleteOldSelectionInfo(win, true);
        win->CurrentTab()->selectionOnPage = SelectionOnPage::FromRectangle(dm, rc);
        win->selection.showSelection = win->CurrentTab()->selectionOnPage != nullptr;
        ScheduleRepaint(win, 0);
    }
}

static void OnMouseMiddleButtonDown(MainWindow* win, int x, int y, WPARAM /*key*/) {
    // Handle message by recording placement then moving document as mouse moves.

    if (win->mouseAction == MouseAction::None) {
        win->mouseAction = MouseAction::Scrolling;

        win->dragStartPending = true;
        // record current mouse position, the farther the mouse is moved
        // from this position, the faster we scroll the document
        win->dragStart = Point(x, y);
        SetCanvasCursor(win, IDC_SIZEALL);
    } else if (win->mouseAction == MouseAction::Scrolling) {
        win->mouseAction = MouseAction::None;
    }
}

// Begin (or, if already active, end) middle-click-style auto-scroll anchored at
// canvas client point (x, y). Shared by the middle mouse button and by
// CmdStartAutoScroll, so auto-scroll can be triggered without a middle button.
static void ToggleAutoScroll(MainWindow* win, int x, int y) {
    win->xScrollAccum = 0;
    win->yScrollAccum = 0;
    SetTimer(win->hwndCanvas, kAutoScrollTimerID, USER_TIMER_MINIMUM, nullptr);
    OnMouseMiddleButtonDown(win, x, y, 0);
}

static void OnMouseMiddleButtonUp(MainWindow* win, WPARAM /*key*/) {
    // a middle-click that started auto-scrolling and then moved is a drag, and
    // releasing it ends the scroll; releasing without moving leaves auto-scroll
    // latched on, which is what dragStartPending still being set means
    if (win->mouseAction == MouseAction::Scrolling && !win->dragStartPending) {
        win->mouseAction = MouseAction::None;
        SetCanvasCursor(win, IDC_ARROW);
    }
}

static void OnMouseRightButtonDown(MainWindow* win, int x, int y) {
    // lf("Right button clicked on %d %d", x, y);
    if (MouseAction::Scrolling == win->mouseAction) {
        win->mouseAction = MouseAction::None;
    } else if (win->mouseAction != MouseAction::None) {
        // Arch draw armed: the first click holds Dragging; allow a right-drag
        // to pan the page so the second point can be placed far away. The
        // pinned first point lives in page coords and stays put while panning.
        bool archArmed = gGlobalPrefs->archToolsEnabled && win->archTools.on && win->archTools.toolMode != 0;
        if (!archArmed) {
            return;
        }
    }
    ReportIf(!win->AsFixed());

    HwndSetFocus(win->hwndFrame);

    win->dragStartPending = true;
    win->dragStart = Point(x, y);

    StartMouseDrag(win, x, y, true);
}

static void OnMouseRightButtonUp(MainWindow* win, int x, int y, WPARAM key) {
    ReportIf(!win->AsFixed());
    logf("touch: right button up at %d,%d, fromTouch=%d, suppressMenu=%d, rightDragging=%d\n", x, y,
         (int)IsMouseMessageFromTouch(), (int)win->selection.touchSuppressContextMenu, (int)IsRightDragging(win));
    // A held finger is delivered as a right-click, which would open the context
    // menu on top of the word the hold just selected (issue #538)
    if (win->selection.touchSuppressContextMenu) {
        win->selection.touchSuppressContextMenu = false;
        logf("touch: swallowing the right-click that followed the long press\n");
        if (IsRightDragging(win)) {
            StopMouseDrag(win, x, y, true);
            win->mouseAction = MouseAction::None;
        }
        return;
    }
    if (!IsRightDragging(win)) {
        return;
    }

    int isDragXOrY = IsDragDistance(x, win->dragStart.x, y, win->dragStart.y);
    bool didDragMouse = !win->dragStartPending || isDragXOrY;
    StopMouseDrag(win, x, y, !didDragMouse);

    win->mouseAction = MouseAction::None;

    if (didDragMouse) {
        /* pass */;
    } else if (PM_ENABLED == win->presentation) {
        if ((key & MK_CONTROL)) {
            OnWindowContextMenu(win, x, y);
        } else if ((key & MK_SHIFT)) {
            win->ctrl->GoToNextPage();
        } else {
            win->ctrl->GoToPrevPage();
        }
        ReadAloudOnUserViewChanged(win);
    }
    /* return from white/black screens in presentation mode */
    else if (PM_BLACK_SCREEN == win->presentation || PM_WHITE_SCREEN == win->presentation) {
        win->ChangePresentationMode(PM_ENABLED);
    } else {
        OnWindowContextMenu(win, x, y);
    }
}

static void OnMouseRightButtonDblClick(MainWindow* win, int x, int y, WPARAM key) {
    if (win->presentation && !(key & ~MK_RBUTTON)) {
        // in presentation mode, right clicks turn the page,
        // make two quick right clicks (AKA one double-click) turn two pages
        OnMouseRightButtonDown(win, x, y);
        return;
    }
}

#ifdef DRAW_PAGE_SHADOWS
#define BORDER_SIZE 1
#define SHADOW_OFFSET 4
static void PaintPageFrameAndShadow(HDC hdc, Rect& bounds, Rect& pageRect, bool presentation, COLORREF /*bgCol*/) {
    // Frame info
    Rect frame = bounds;
    frame.Inflate(BORDER_SIZE, BORDER_SIZE);

    // Shadow info
    Rect shadow = frame;
    shadow.Offset(SHADOW_OFFSET, SHADOW_OFFSET);
    if (frame.x < 0) {
        // the left of the page isn't visible, so start the shadow at the left
        int diff = std::min(-pageRect.x, SHADOW_OFFSET);
        shadow.x -= diff;
        shadow.dx += diff;
    }
    if (frame.y < 0) {
        // the top of the page isn't visible, so start the shadow at the top
        int diff = std::min(-pageRect.y, SHADOW_OFFSET);
        shadow.y -= diff;
        shadow.dy += diff;
    }

    // Draw shadow
    if (!presentation) {
        AutoDeleteBrush brush = CreateSolidBrush(COL_PAGE_SHADOW);
        HdcFillRect(hdc, shadow, brush);
    }

    // Draw frame
    ScopedGdiObj<HPEN> pe(CreatePen(PS_SOLID, 1, presentation ? TRANSPARENT : COL_PAGE_FRAME));
    AutoDeleteBrush brush = CreateSolidBrush(gCurrentTheme->window.backgroundColor);
    SelectObject(hdc, pe);
    SelectObject(hdc, brush);
    Rectangle(hdc, frame.x, frame.y, frame.x + frame.dx, frame.y + frame.dy);
}
#else
static void PaintPageFrameAndShadow(HDC hdc, Rect& bounds, Rect& /*pageRect*/, bool /*presentation*/, COLORREF bgCol) {
    AutoDeletePen pen(CreatePen(PS_NULL, 0, 0));
    AutoDeleteBrush brush(CreateSolidBrush(bgCol));
    ScopedSelectPen restorePen(hdc, pen);
    ScopedSelectObject restoreBrush(hdc, brush);
    Rectangle(hdc, bounds.x, bounds.y, bounds.x + bounds.dx + 1, bounds.y + bounds.dy + 1);
}
#endif

// CmdToggleImages. Like showLinks this is a debug aid (both live in the debug
// menu, so both are debug / pre-release only), and like it the outlines are
// only drawn, never saved - see CmdToggleImages in FrameOnCommand
static bool gShowImages = false;

// CmdToggleImages: outline images the way showLinks outlines links (debug aid)
bool ShowImageOutlines() {
    return gShowImages;
}

void ToggleShowImageOutlines() {
    gShowImages = !gShowImages;
}

/* debug code to visualize links and images (can block while rendering) */
static void DebugOutlinePageElements(DisplayModel* dm, HDC hdc, bool images) {
    Rect viewPortRect(Point(), dm->GetViewPort().Size());

    // blue for links, green for images, so both can be on at once
    DsAccents ac = DsAccentsGet();
    COLORREF col = images ? ac.accentGreen : ac.accentBlue;
    ScopedSelectObject autoPen(hdc, CreatePen(PS_SOLID, 1, col), true);

    for (int pageNo = dm->PageCount(); pageNo >= 1; --pageNo) {
        PageInfo* pi = dm->GetPageInfo(pageNo);
        if (!pi || !pi->isShown || 0.0 == pi->visibleRatio) {
            continue;
        }

        // don't block the paint (and the whole UI) behind a busy render thread
        // just to outline links; they get drawn on the next repaint
        Vec<IPageElement*> els;
        dm->GetEngine()->TryGetElements(pageNo, &els);

        for (auto& el : els) {
            if (el->Is(kindPageElementImage) != images) {
                continue;
            }
            Rect rect = dm->CvtToScreen(pageNo, el->GetRect());
            Rect isect = viewPortRect.Intersect(rect);
            if (!isect.IsEmpty()) {
                isect.Inflate(2, 2);
                HdcDrawRect(hdc, isect);
            }
        }
    }
}

static void DebugShowLinks(DisplayModel* dm, HDC hdc) {
    if (gShowImages) {
        DebugOutlinePageElements(dm, hdc, true);
    }
    if (!gGlobalPrefs->showLinks) {
        return;
    }
    DebugOutlinePageElements(dm, hdc, false);
}

// CmdDebugShowFitContentArea. Like gShowImages, a debug-only visualization that
// is drawn but never saved to settings
static bool gShowFitContentArea = false;

void ToggleShowFitContentArea() {
    gShowFitContentArea = !gShowFitContentArea;
}

bool ShowFitContentArea() {
    return gShowFitContentArea;
}

/* debug code to visualize the area "Fit Content" zoom would fit to, without
   actually switching the zoom. When no content box is detected we outline the
   whole page, which is the same fallback PageSizeAfterRotation() uses */
static void DebugShowFitContentArea(DisplayModel* dm, HDC hdc) {
    if (!gShowFitContentArea) {
        return;
    }
    Rect viewPortRect(Point(), dm->GetViewPort().Size());
    DsAccents ac = DsAccentsGet();
    ScopedSelectObject autoPen(hdc, CreatePen(PS_SOLID, 2, ac.accentRed), true);

    for (int pageNo = dm->PageCount(); pageNo >= 1; --pageNo) {
        PageInfo* pi = dm->GetPageInfo(pageNo);
        if (!pi || !pi->isShown || 0.0 == pi->visibleRatio) {
            continue;
        }
        // same cache DisplayModel uses for kZoomFitContent, so we don't
        // re-analyze the page on every repaint
        if (pi->contentBox.IsEmpty()) {
            pi->contentBox = dm->GetEngine()->PageContentBox(pageNo);
        }
        RectF box = pi->contentBox;
        if (box.IsEmpty()) {
            box = dm->PageMediaBox(pageNo);
        }
        Rect rect = dm->CvtToScreen(pageNo, box);
        if (!viewPortRect.Intersect(rect).IsEmpty()) {
            HdcDrawRect(hdc, rect);
        }
    }
}

// cf. https://web.archive.org/web/20140201011540/http://forums.fofou.org/sumatrapdf/topic?id=3183580&comments=15
static void GetGradientColor(COLORREF a, COLORREF b, float perc, TRIVERTEX* tv) {
    u8 ar, ag, ab;
    u8 br, bg, bb;
    UnpackColor(a, ar, ag, ab);
    UnpackColor(b, br, bg, bb);

    tv->Red = (COLOR16)(((float)ar + (perc * (float)(br - ar))) * 256);
    tv->Green = (COLOR16)(((float)ag + (perc * (float)(bg - ag))) * 256);
    tv->Blue = (COLOR16)(((float)ab + (perc * (float)(bb - ab))) * 256);
}

// Draw a border around selected annotation
static bool gDrawOldStyleAnnotationRect = false;

// s64-R9k: while the flashcard secondary toolbar is visible and study is OFF,
// paint the reading-mode marker at 2x alpha so cards are easier to spot
// ("transparencia de 20%" = 0.2; normal marker is ~0.1-ish). TEMPORARY visual
// aid: goes back to normal as soon as the toolbar is hidden or study starts.
// Per-window: only windows whose rebar is actually visible get the boost
// (covers Home/Markdown hiding via RelayoutFrame's hideSecondaryToolbars).
// State transitions already repaint (CmdFlashcardToggle / CmdFlashcardStudy /
// HandleFlashcardRate end / session-timer expiry all call MainWindowRerender).
static bool FlashcardHighlightBoost(MainWindow* win) {
    return win->flashcard.hwndReBarFlashcard && IsWindowVisible(win->flashcard.hwndReBarFlashcard) &&
           !win->flashcard.studyMode;
}

// Paint flashcard highlights (cloze occlusion masks over existing PDF text).
// Render matrix (never cover text at the wrong moment):
//   reading            (on, !study)              -> translucent marker, all cards
//   studying           (on, study, !reveal)      -> opaque mask ONLY on current card
//   studying + reveal  (on, study,  reveal)      -> no opaque mask (original text shows)
// Extracted from the main canvas paint chain (was an inline block).
// NOTE: card.pageNo is a PHYSICAL page; under TC2 the display uses virtual
// pages, so every rect routes through PhysicalToVirtualForRect before
// CvtToScreen (vPage below).
static void PaintFlashcardMasks(MainWindow* win, DisplayModel* dm, HDC hdc) {
    if (!win->flashcard.on) {
        return;
    }
    // Cards live per-tab: paint only the CURRENT tab's cards (masks from
    // another book must never appear over this document)
    WindowTab* fcTab = win->CurrentTab();
    Vec<Flashcard>* cards = fcTab ? &fcTab->flashcard.cards : nullptr;
    // Index (into the current tab's cards) of the card currently being
    // studied, -1 if none. In a cross-document session the current card
    // may belong to another tab — its mask is only painted when that tab
    // is the one on screen.
    int studyCardIdx = -1;
    if (cards && win->flashcard.studyMode && win->flashcard.currentCardIdx >= 0 &&
        win->flashcard.currentCardIdx < len(win->flashcard.studyOrder)) {
        const FlashcardQueueEntry& e = win->flashcard.studyOrder[win->flashcard.currentCardIdx];
        if (e.tab == fcTab) {
            studyCardIdx = e.cardIdx;
        }
    }
    // Lista-selected card index (for highlighting), -1 if none or different tab.
    int listCardIdx = -1;
    if (win->flashcard.activeListCardTab == fcTab) {
        listCardIdx = win->flashcard.activeListCardIdx;
    }
    if (!cards || len(*cards) == 0) {
        return;
    }
    // paint-time stats, gated to one line every 240 paints: enough to read the
    // overlay cost during autoscroll (~64 paints/s) without flooding the log
    LARGE_INTEGER qpcFreq, qpcStart, qpcEnd;
    QueryPerformanceFrequency(&qpcFreq);
    QueryPerformanceCounter(&qpcStart);
    int paintedRects = 0;

    // CvtToScreen returns coords relative to the visible area, so the clip rect
    // is anchored at the origin (same idiom as PaintContentBox)
    Rect viewPortRect(Point(), dm->GetViewPort().Size());
    COLORREF colActiveTb = DsAccentsGet().flashcardActive;
    // GDI+ objects live for the whole paint, not per quad: constructing a
    // SolidBrush/Pen for every rect made this O(cards x rects) allocations per
    // paint, which is what made masks expensive while autoscrolling (PA1).
    Gdiplus::Graphics gs(hdc);
    // Use the flashcard marker alpha setting for subtle highlighting
    // Default alpha 10 makes the gray very transparent; user can adjust 0-255
    u8 markerAlpha = (u8)gGlobalPrefs->flashcardSettings.flashcardMarkerAlpha;
    // s64-R9k: boost the translucent marker 2x while toolbar visible && !study
    // (see FlashcardHighlightBoost); normal state stays byte-identical to before
    u8 markerBoost = FlashcardHighlightBoost(win) ? 2 : 1;
    Gdiplus::SolidBrush markerBrush(Gdiplus::Color((BYTE)(20 * markerBoost), 128, 128, markerAlpha));
    Gdiplus::SolidBrush opaqueGrayBrush(Gdiplus::Color(255, 100, 100, 100));
    Gdiplus::SolidBrush opaqueAccentBrush(GdiRgbFromCOLORREF(colActiveTb));
    Gdiplus::Pen edgePen(GdiRgbFromCOLORREF(colActiveTb), (Gdiplus::REAL)DpiScale(win->hwndCanvas, 2));

    // --- Perf: build set of visible PHYSICAL pages from the layout ---
    // dm->pagesInfo is indexed by VIRTUAL page (1..VirtualPageCount()).
    // Each PageInfo has physicalPageNo and cropColumn (TC2 v2).
    // A physical page is a paint candidate if ANY of its virtual pages has
    // visibleRatio > 0. We also always include the active card's page and
    // the Lista-selected card's page (they may be off-screen, e.g. after rating).
    Vec<int> visiblePhysPages;
    int vPageCount = dm->PageCount(); // VirtualPageCount()
    if (vPageCount > 0 && dm->pagesInfo) {
        // Use a small fixed array to track seen physical pages (max ~2000 phys pages).
        // Since physical page numbers are 1..N, we can use a bit vector or simple array.
        // For simplicity and correctness, use a Vec<bool> sized to max physical page.
        int maxPhysPage = 0;
        // First pass: find max physical page number from the layout
        for (int vPage = 1; vPage <= vPageCount; vPage++) {
            const PageInfo* pi = dm->GetPageInfo(vPage);
            if (pi && pi->physicalPageNo > maxPhysPage) {
                maxPhysPage = pi->physicalPageNo;
            }
        }
        if (maxPhysPage > 0) {
            Vec<char> physPageVisible;
            physPageVisible.AppendBlanks(maxPhysPage + 1);
            // Mark all physical pages that have at least one visible virtual page
            for (int vPage = 1; vPage <= vPageCount; vPage++) {
                const PageInfo* pi = dm->GetPageInfo(vPage);
                if (pi && pi->visibleRatio > 0.0f && pi->physicalPageNo >= 1) {
                    physPageVisible[pi->physicalPageNo] = 1;
                }
            }
            // Always include the active card's primary page (if valid)
            if (studyCardIdx >= 0 && studyCardIdx < len(*cards)) {
                int p = (*cards)[studyCardIdx].pageNo;
                if (p >= 1 && p <= maxPhysPage) physPageVisible[p] = 1;
                // And its extraPages
                const Flashcard& activeCard = (*cards)[studyCardIdx];
                for (int g = 0; g < len(activeCard.extraPages); g++) {
                    int ep = activeCard.extraPages[g].pageNo;
                    if (ep >= 1 && ep <= maxPhysPage) physPageVisible[ep] = 1;
                }
            }
            // Always include the Lista-selected card's primary page (if valid)
            if (listCardIdx >= 0 && listCardIdx < len(*cards)) {
                int p = (*cards)[listCardIdx].pageNo;
                if (p >= 1 && p <= maxPhysPage) physPageVisible[p] = 1;
                const Flashcard& listCard = (*cards)[listCardIdx];
                for (int g = 0; g < len(listCard.extraPages); g++) {
                    int ep = listCard.extraPages[g].pageNo;
                    if (ep >= 1 && ep <= maxPhysPage) physPageVisible[ep] = 1;
                }
            }
            // Collect visible physical pages
            for (int p = 1; p <= maxPhysPage; p++) {
                if (physPageVisible[p]) {
                    visiblePhysPages.Append(p);
                }
            }
        }
    }

    // --- Iterate only cards on visible physical pages using the per-tab index ---
    // The index maps physical page -> list of card indices (primary + extraPages).
    // If the index is empty (not built yet), fall back to iterating all cards.
    auto paintPage = [&](int pageNo, const Vec<RectF>& rects, bool isActiveCard, bool listActiveHere, bool opaque) {
        if (pageNo < 1) {
            return;
        }
        for (int rIdx = 0; rIdx < len(rects); rIdx++) {
            RectF vr;
            int vPage = dm->PhysicalToVirtualForRect(pageNo, rects[rIdx], &vr);
            if (!dm->ValidPageNo(vPage)) {
                continue;
            }
            // Skip pages with zero/negative zoom (transient state upstream #2014):
            // getZoomSafe in CvtToScreen reports FATAL in dbg builds when zoomReal <= 0.
            const PageInfo* pi = dm->GetPageInfo(vPage);
            if (!pi || pi->zoomReal <= 0) {
                continue;
            }
            Rect rc = dm->CvtToScreen(vPage, vr);
            // cull rects outside the visible viewport: during autoscroll
            // almost every card is off-screen and drawing it is pure waste
            // (Rect::Intersect returns a NEW rect - it does not mutate)
            if (rc.Intersect(viewPortRect).IsEmpty()) {
                continue;
            }
            paintedRects++;
            if (opaque) {
                // Studying this card: opaque mask hides the cloze text ([_____]).
                // The ACTIVE card uses the Peru/orange accent so it stands out
                // from the inactive gray markers.
                gs.FillRectangle(isActiveCard ? &opaqueAccentBrush : &opaqueGrayBrush, rc.x, rc.y, rc.dx, rc.dy);
            } else {
                // Reading / reveal / non-current card: subtle translucent marker
                // (text stays visible; on reveal the current card shows its original text)
                // alpha 20/255 (40/255 when FlashcardHighlightBoost is on, s64-R9k) — lighter than the old 30 so
                // the gray reads as a hint instead of a block over the text (user 2026-10-22)
                gs.FillRectangle(&markerBrush, rc.x, rc.y, rc.dx, rc.dy);
            }
            if (isActiveCard) {
                // Marks the studied card in EVERY state. While the answer is
                // hidden the rectangle is outlined; on reveal the text is
                // visible again, so only a bottom underline marks the card
                // (a full outline clutters the text) — user 2026-10-22.
                if (win->flashcard.revealMode) {
                    Gdiplus::REAL yLine = (Gdiplus::REAL)(rc.y + rc.dy - 1);
                    gs.DrawLine(&edgePen, (Gdiplus::REAL)rc.x, yLine, (Gdiplus::REAL)(rc.x + rc.dx), yLine);
                } else {
                    gs.DrawRectangle(&edgePen, rc.x, rc.y, rc.dx - 1, rc.dy - 1);
                }
            } else if (listActiveHere) {
                // Lista-selected card: full Peru outline always (not underline)
                gs.DrawRectangle(&edgePen, rc.x, rc.y, rc.dx - 1, rc.dy - 1);
            }
        }
    };

    // Fast path: use per-page index if available
    Vec<Vec<int>>* pageIndex = fcTab ? &fcTab->flashcard.cardIndicesByPage : nullptr;
    if (pageIndex && len(*pageIndex) > 0) {
        // Iterate only visible physical pages
        for (int pi = 0; pi < len(visiblePhysPages); pi++) {
            int physPage = visiblePhysPages[pi];
            if (physPage < len(*pageIndex)) {
                const Vec<int>& cardIndices = (*pageIndex)[physPage];
                for (int ci = 0; ci < len(cardIndices); ci++) {
                    int cardIdx = cardIndices[ci];
                    if (cardIdx < 0 || cardIdx >= len(*cards)) continue;
                    const Flashcard& card = (*cards)[cardIdx];
                    bool isActiveCard = (cardIdx == studyCardIdx);
                    bool listActiveHere = (cardIdx == listCardIdx);
                    bool opaque = (isActiveCard && !win->flashcard.revealMode);
                    // The card may appear in multiple page buckets (primary + extraPages).
                    // We must paint only the rects for THIS physical page.
                    // The index was built with: primary page -> cardIdx, extraPages -> cardIdx.
                    // So we need to check which page this cardIdx is being painted for.
                    // Simple approach: paint primary if it matches, paint extraPages if they match.
                    if (card.pageNo == physPage) {
                        paintPage(card.pageNo, card.rects, isActiveCard, listActiveHere, opaque);
                    }
                    for (int g = 0; g < len(card.extraPages); g++) {
                        if (card.extraPages[g].pageNo == physPage) {
                            paintPage(card.extraPages[g].pageNo, card.extraPages[g].rects, isActiveCard, listActiveHere,
                                      opaque);
                        }
                    }
                }
            }
        }
    } else {
        // Fallback: iterate all cards (index not built yet)
        for (int i = 0; i < len(*cards); i++) {
            const Flashcard& card = (*cards)[i];
            bool isActiveCard = (i == studyCardIdx);
            bool listActiveHere = (i == listCardIdx);
            bool opaque = (isActiveCard && !win->flashcard.revealMode);
            paintPage(card.pageNo, card.rects, isActiveCard, listActiveHere, opaque);
            for (int g = 0; g < len(card.extraPages); g++) {
                paintPage(card.extraPages[g].pageNo, card.extraPages[g].rects, isActiveCard, listActiveHere, opaque);
            }
        }
    }

    QueryPerformanceCounter(&qpcEnd);
    static i64 fcPaintCount = 0;
    static i64 fcPaintTicks = 0;
    static int fcLastDrawn = 0;
    fcPaintCount++;
    fcPaintTicks += qpcEnd.QuadPart - qpcStart.QuadPart;
    // Log on a visibility flip (proves the culling: drawn rects appear and
    // disappear with the viewport) and otherwise once per 240 paints, so this
    // stays quiet during autoscroll while still reporting the average cost.
    bool visibilityChanged = (paintedRects == 0) != (fcLastDrawn == 0);
    fcLastDrawn = paintedRects;
    if (visibilityChanged || fcPaintCount >= 240) {
        double msAvg = (double)fcPaintTicks * 1000.0 / ((double)qpcFreq.QuadPart * (double)fcPaintCount);
        logf("[fc] paint: %d cards, %d rects drawn, %.3f ms/paint avg (%d paints)\n", len(*cards), paintedRects, msAvg,
             (int)fcPaintCount);
        fcPaintTicks = 0;
        fcPaintCount = 0;
    }

    // Keypress->paint probe (arm/consume). Measures elapsed time from the rating
    // keypress (win->flashcard.lastRateTick set in HandleFlashcardRate /
    // CmdFlashcardDeleteActive, with win->flashcard.rateProbePending = true)
    // to the FIRST paint where the ACTIVE card's page is rendered from a
    // CACHED tile (i.e. the user sees the new card without waiting for a
    // first-touch render). The probe is armed by the rating paths and consumed
    // exactly once here: when rateProbePending is true, we measure, log, and
    // clear the flag. This guarantees ONE measurement per rating. The
    // deltaMs <= 5000 cap is a sanity guard; if exceeded we still clear the
    // flag (an armed probe that never fires is worse than none) and log an
    // outlier marker. Uses PhysicalToVirtualForRect (same as Navigate path) so
    // the probe measures the correct virtual page under Two Columns v2 (right
    // column cards route through the rect). The cached check uses
    // gRenderCache->Exists at the current zoom/rotation (same convention as
    // FlashcardNavigateToEntryInner).
    if (win->flashcard.rateProbePending && win->flashcard.lastRateTick != 0 && win->flashcard.studyMode && cards &&
        studyCardIdx >= 0 && studyCardIdx < len(*cards) && gRenderCache) {
        u64 nowMs = GetTickCount64();
        u64 deltaMs = nowMs - win->flashcard.lastRateTick;
        const Flashcard& activeCard = (*cards)[studyCardIdx];
        RectF vr;
        int vPage = dm->PhysicalToVirtualForRect(activeCard.pageNo, activeCard.bounds, &vr);
        if (dm->ValidPageNo(vPage)) {
            float zoom = dm->GetZoomReal(vPage);
            if (zoom > 0) {
                bool cached = gRenderCache->Exists(dm, vPage, dm->GetRotation(), zoom);
                if (deltaMs <= 5000) {
                    logf("[fc][perf] paint: keypress->paint=%dms card=%d page=%d cached=%d\n", (int)deltaMs,
                         studyCardIdx, activeCard.pageNo, (int)cached);
                } else {
                    logf("[fc][perf] paint: keypress->paint=OUTLIER(%dms) card=%d page=%d cached=%d\n", (int)deltaMs,
                         studyCardIdx, activeCard.pageNo, (int)cached);
                }
            }
        }
        win->flashcard.rateProbePending = false; // consume: exactly one measurement per rating
    }
}

NO_INLINE static void PaintCurrentEditAnnotationMark(WindowTab* tab, HDC hdc, DisplayModel* dm) {
    if (!tab) {
        return;
    }
    Annotation* annot = tab->selectedAnnotation;
    if (!annot) {
        return;
    }
    int pageNo = annot->pageNo;
    if (!dm->PageVisible(pageNo)) {
        // CvtToScreen() might not work if page is not visible because
        // it might not have zoom etc. calculated yet
        return;
    }
    bool canResize = AnnotationCanBeResized(annot->type);

    Rect rect = dm->CvtToScreen(pageNo, GetRect(annot));
    if (!tab->didScrollToSelectedAnnotation) {
        dm->ScrollScreenToRect(pageNo, rect);
        tab->didScrollToSelectedAnnotation = true;
    }
    rect.Inflate(4, 4);

    Gdiplus::Graphics gs(hdc);

    if (gDrawOldStyleAnnotationRect) {
        Gdiplus::Color col = GdiRgbFromCOLORREF(0xff3333); // blue
        Gdiplus::Color colHatch2((Gdiplus::ARGB)Gdiplus::Color::Yellow);
        Gdiplus::HatchBrush br(Gdiplus::HatchStyleCross, colHatch2, col);
        Gdiplus::Pen pen(&br, 4);
        gs.DrawRectangle(&pen, rect.x, rect.y, rect.dx, rect.dy);
    } else {
        Gdiplus::Color blue(255, 0, 80, 200);
        Gdiplus::Pen pen(blue, 2);
        pen.SetDashStyle(Gdiplus::DashStyleDot);
        gs.DrawRectangle(&pen, rect.x, rect.y, rect.dx, rect.dy);
    }

    if (!canResize) {
        return;
    }

    // Draw resize handles
    Gdiplus::SolidBrush handleBrush(Gdiplus::Color(255, 255, 255, 255)); // White
    Gdiplus::Pen handlePen(Gdiplus::Color(255, 0, 0, 0), 1);             // Black
    int hs = 6;                                                          // handle size
    int hh = hs / 2;                                                     // half handle

    int left = rect.x - hh;
    int midX = rect.x + (rect.dx / 2) - hh;
    int right = rect.x + rect.dx - hh;
    int top = rect.y - hh;
    int midY = rect.y + (rect.dy / 2) - hh;
    int bottom = rect.y + rect.dy - hh;

    auto drawHandle = [&](int x, int y) {
        gs.FillRectangle(&handleBrush, x, y, hs, hs);
        gs.DrawRectangle(&handlePen, x, y, hs, hs);
    };

    // corners
    drawHandle(left, top);
    drawHandle(right, top);
    drawHandle(right, bottom);
    drawHandle(left, bottom);
    // edges
    drawHandle(midX, top);
    drawHandle(right, midY);
    drawHandle(midX, bottom);
    drawHandle(left, midY);
}

static bool DrawDocument(MainWindow* win, HDC hdc, Rect rcArea) {
    ReportIf(!win->AsFixed());
    if (!win->AsFixed()) {
        return false;
    }
    DisplayModel* dm = win->AsFixed();
    // logf("DrawDocument RenderCache:\n");

    auto* engine = dm->GetEngine();
    bool isImage = engine->IsImageCollection();
    // draw comic books and single images on a black background
    // (without frame and shadow)
    bool paintOnBlackWithoutShadow = win->presentation || isImage;
    bool isEbook = engine->kind == kindEngineMupdf && !str::EqI(engine->defaultExt, StrL(".pdf"));
    bool isPdf = engine->kind == kindEngineMupdf && str::EqI(engine->defaultExt, StrL(".pdf"));
    COLORREF colDocBg;
    COLORREF colDocTxt = ThemeDocumentColors(colDocBg);
    if (isImage) {
        colDocBg = 0x0;
        colDocTxt = 0xffffff;
        // allow ComicBookUI/ImageUI WindowBgCol to override the default black
        ParsedColor* bgOverride = nullptr;
        if (engine->kind == kindEngineComicBooks) {
            bgOverride = GetPrefsColor(gGlobalPrefs->comicBookUI.windowBgCol);
        } else {
            bgOverride = GetPrefsColor(gGlobalPrefs->imageUI.windowBgCol);
        }
        if (bgOverride->parsedOk) {
            colDocBg = bgOverride->col;
        }
    } else if (isEbook) {
        ParsedColor* bgOverride = GetPrefsColor(gGlobalPrefs->eBookUI.windowBgCol);
        if (bgOverride->parsedOk) {
            colDocBg = bgOverride->col;
        }
    } else if (isPdf) {
        ParsedColor* bgOverride = GetPrefsColor(gGlobalPrefs->fixedPageUI.windowBgCol);
        if (bgOverride->parsedOk) {
            colDocBg = bgOverride->col;
        }
    }

    // per-document background color from FileState overrides everything
    WindowTab* curTab = win->CurrentTab();
    if (curTab && curTab->bgColorCheckered) {
        colDocBg = kColorUnset;
    } else if (curTab && curTab->bgColor != kColorUnset) {
        colDocBg = curTab->bgColor;
    }

    // placeholder painted where a page's bitmap isn't rendered yet; normally
    // the page render background so an incoming page doesn't flash a
    // different color
    COLORREF colPlaceholder;
    ThemeDocumentColors(colPlaceholder);
    // until the first page of this tab has been painted, use the theme's
    // window background instead: e.g. restoring a session into a maximized
    // window can take a while to render the first page and a white
    // placeholder (+ white doc background) flashes in dark themes
    bool firstDocPaint = curTab && !curTab->everPaintedPage && !isImage;
    if (firstDocPaint) {
        colDocBg = ThemeMainWindowBackgroundColor();
        colDocTxt = ThemeWindowTextColor();
        colPlaceholder = colDocBg;
    }

    bool shouldPaint = false;
    auto* gcols = gGlobalPrefs->fixedPageUI.gradientColors;
    auto nGCols = len(*gcols);
    auto paintBgOrCheckerboard = [&](COLORREF col, Rect rc) {
        if (col == kColorUnset) {
            HdcPaintCheckerboard(hdc, rc.x, rc.y, rc.dx, rc.dy);
        } else {
            AutoDeleteBrush brush = CreateSolidBrush(col);
            HdcFillRect(hdc, rc, brush);
        }
    };

    if (paintOnBlackWithoutShadow || colDocBg == kColorUnset) {
        paintBgOrCheckerboard(colDocBg, rcArea);
    } else if (0 == nGCols) {
        AutoDeleteBrush brush = CreateSolidBrush(colDocBg);
        HdcFillRect(hdc, rcArea, brush);
    } else {
        COLORREF colors[3];
        colors[0] = ParseColor((*gcols)[0], WIN_COL_WHITE);
        if (nGCols == 1) {
            colors[1] = colors[2] = colors[0];
        } else if (nGCols == 2) {
            colors[2] = ParseColor((*gcols)[1], WIN_COL_WHITE);
            colors[1] =
                RGB((GetRed(colors[0]) + GetRed(colors[2])) / 2, (GetGreen(colors[0]) + GetGreen(colors[2])) / 2,
                    (GetBlue(colors[0]) + GetBlue(colors[2])) / 2);
        } else {
            colors[1] = ParseColor((*gcols)[1], WIN_COL_WHITE);
            colors[2] = ParseColor((*gcols)[2], WIN_COL_WHITE);
        }
        Size size = dm->GetCanvasSize();
        float percTop = 1.0F * (float)dm->GetViewPort().y / (float)size.dy;
        float percBot = 1.0F * (float)dm->GetViewPort().BR().y / (float)size.dy;
        if (!IsContinuous(dm->GetDisplayMode())) {
            percTop += (float)dm->CurrentPageNo() - 1;
            percTop /= (float)dm->PageCount();
            percBot += (float)dm->CurrentPageNo() - 1;
            percBot /= (float)dm->PageCount();
        }
        Size vp = dm->GetViewPort().Size();
        TRIVERTEX tv[4] = {{0, 0}, {vp.dx, vp.dy / 2}, {0, vp.dy / 2}, {vp.dx, vp.dy}};
        GRADIENT_RECT gr[2] = {{0, 1}, {2, 3}};

        COLORREF col0 = colors[0];
        COLORREF col1 = colors[1];
        COLORREF col2 = colors[2];
        if (percTop < 0.5F) {
            GetGradientColor(col0, col1, 2 * percTop, &tv[0]);
        } else {
            GetGradientColor(col1, col2, 2 * (percTop - 0.5F), &tv[0]);
        }

        if (percBot < 0.5f) {
            GetGradientColor(col0, col1, 2 * percBot, &tv[3]);
        } else {
            GetGradientColor(col1, col2, 2 * (percBot - 0.5F), &tv[3]);
        }

        bool needCenter = percTop < 0.5F && percBot > 0.5F;
        if (needCenter) {
            GetGradientColor(col1, col1, 0, &tv[1]);
            GetGradientColor(col1, col1, 0, &tv[2]);
            tv[1].y = tv[2].y = (LONG)((0.5F - percTop) / (percBot - percTop) * (float)vp.dy);
        } else {
            gr[0].LowerRight = 3;
        }
        // TODO: disable for less than about two screen heights?
        ULONG nMesh = 1;
        if (needCenter) {
            nMesh = 2;
        }
        GradientFill(hdc, tv, dimof(tv), gr, nMesh, GRADIENT_FILL_RECT_V);
    }

    bool rendering = false;
    Rect screen(Point(), dm->GetViewPort().Size());

    // Iterate only the pages that can intersect the viewport. In continuous
    // modes pageOnScreen.y is non-decreasing with pageNo (rows are laid out
    // in order), so binary-search the [firstPage, lastPage] window and keep
    // a small slack; the visibleRatio/isShown guards inside the loop still
    // do the exact filtering. Non-continuous modes and small docs keep the
    // full loop (non-continuous only positions the current page, so geometry
    // is not a valid bound there; all-zero geometry degrades to full range).
    int nPages = dm->PageCount();
    int firstPage = 1;
    int lastPage = nPages;
    if (IsContinuous(dm->GetDisplayMode()) && nPages > 64) {
        int lo = 1, hi = nPages + 1;
        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;
            PageInfo* pi = dm->GetPageInfo(mid);
            int top = pi ? pi->pageOnScreen.y : 0;
            if (top <= screen.BR().y) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        lastPage = lo - 1;
        lo = 1;
        hi = lastPage + 1;
        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;
            PageInfo* pi = dm->GetPageInfo(mid);
            int top = pi ? pi->pageOnScreen.y : 0;
            if (top < screen.y) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        firstPage = lo;
        // the page before the window may share the first visible row and
        // extend below the viewport top (taller row-mate in facing modes)
        while (firstPage > 1) {
            PageInfo* prev = dm->GetPageInfo(firstPage - 1);
            if (prev && prev->pageOnScreen.BR().y > screen.y) {
                --firstPage;
            } else {
                break;
            }
        }
        // slack is cheap and filtered by the in-loop guards
        firstPage = std::max(1, firstPage - 2);
        lastPage = std::min(nPages, lastPage + 2);
        if (firstPage > lastPage) {
            // degenerate probe (e.g. before the first layout) — fall back
            firstPage = 1;
            lastPage = nPages;
        }
    }

    bool isRtl = IsUIRtl();
    for (int pageNo = firstPage; pageNo <= lastPage; ++pageNo) {
        PageInfo* pi = dm->GetPageInfo(pageNo);
        if (!pi || 0.0F == pi->visibleRatio) {
            continue;
        }
        ReportIf(!pi->isShown);
        if (!pi->isShown) {
            continue;
        }

        Rect bounds = pi->pageOnScreen.Intersect(screen);
        // don't paint the frame background for images
        if (!dm->GetEngine()->IsImageCollection()) {
            Rect r = pi->pageOnScreen;
            auto presMode = win->presentation;
            PaintPageFrameAndShadow(hdc, bounds, r, presMode, colPlaceholder);
        }

        // check if this page is known to have failed rendering
        if (pi->failedToRender) {
            shouldPaint = true;
            HFONT fontRightTxt = HdcCreateSimpleFont(hdc, "MS Shell Dlg", 14);
            HGDIOBJ hPrevFont = SelectObject(hdc, fontRightTxt);
            auto prevCol = SetTextColor(hdc, colDocTxt);
            TempStr msg = fmt(_TRA("Couldn't render page %d").s, pageNo);
            HdcDrawCenteredText(hdc, bounds, msg, isRtl);
            SetTextColor(hdc, prevCol);
            SelectObject(hdc, hPrevFont);
            continue;
        }

        bool renderOutOfDateCue = false;
        int renderDelay = gRenderCache->Paint(hdc, bounds, dm, pageNo, pi, &renderOutOfDateCue);
        if (renderDelay == 0) {
            shouldPaint = true;
            if (curTab) {
                curTab->everPaintedPage = true;
            }
        }

        if (renderDelay != 0) {
            HFONT fontRightTxt = HdcCreateSimpleFont(hdc, "MS Shell Dlg", 14);
            HGDIOBJ hPrevFont = SelectObject(hdc, fontRightTxt);
            if (renderDelay != RENDER_DELAY_FAILED) {
                if (renderDelay < kRenderDelayShowNotif) {
                    ScheduleRepaint(win, kRenderDelayShowNotif - renderDelay);
                } else {
                    // the page is taking a while to render: tell the user about it.
                    // Also force a buffer flush (shouldPaint) so the notification is
                    // actually shown. Without this, in non-continuous mode the stale
                    // previous page would keep showing because no rendered page would
                    // set shouldPaint and gNoFlickerRender skips flushing the buffer.
                    shouldPaint = true;
                    SetTextColor(hdc, colDocTxt);
                    TempStr msg = fmt(_TRA("Rendering page %d...").s, pageNo);
                    HdcDrawCenteredText(hdc, bounds, msg, isRtl);
                }
                rendering = true;
            } else {
                shouldPaint = true;
                auto prevCol = SetTextColor(hdc, colDocTxt);
                TempStr msg = fmt(_TRA("Couldn't render page %d").s, pageNo);
                HdcDrawCenteredText(hdc, bounds, msg, isRtl);
                SetTextColor(hdc, prevCol);
            }
            SelectObject(hdc, hPrevFont);
            continue;
        }

        // Draw subtle trim separator line between pages
        if (dm->marginTrimEnabled) {
            int sepY = pi->pageOnScreen.y + pi->pageOnScreen.dy;
            DsAccents ac = DsAccentsGet();
            HPEN hPen = CreatePen(PS_SOLID, 1, ac.separator);
            HPEN hOld = (HPEN)SelectObject(hdc, hPen);
            MoveToEx(hdc, pi->pageOnScreen.x, sepY, nullptr);
            LineTo(hdc, pi->pageOnScreen.x + pi->pageOnScreen.dx, sepY);
            SelectObject(hdc, hOld);
            DeleteObject(hPen);
        }
    }

    WindowTab* tab = win->CurrentTab();
    PaintCurrentEditAnnotationMark(tab, hdc, dm);

    // draw highlight rectangle around element under cursor during context menu
    if (win->contextMenuHighlightPageNo > 0 && dm->PageVisible(win->contextMenuHighlightPageNo)) {
        Rect rc = dm->CvtToScreen(win->contextMenuHighlightPageNo, win->contextMenuHighlightRect);
        Gdiplus::Graphics gs(hdc);
        Gdiplus::Color col(128, 0, 100, 255);
        Gdiplus::Pen pen(col, 2);
        gs.DrawRectangle(&pen, rc.x, rc.y, rc.dx, rc.dy);
    }

    // find-match highlighting and text selection are independent: paint both.
    // (when a find match is the current selection it's cleared in GoToFindMatch
    // so it isn't drawn twice; PaintAllFindMatches no-ops unless actively
    // searching). Using "else if" here hid the normal selection highlight
    // when all-match painting was on (issue #5737).
    PaintAllFindMatches(win, hdc);
    if (win->selection.showSelection) {
        PaintSelection(win, hdc);
    }
    // Paint flashcard highlights (cloze occlusion masks over existing PDF text)
    PaintFlashcardMasks(win, dm, hdc);
    // keep the floating selection toolbar aligned with the selection while
    // scrolling/zooming; hides itself when the selection is gone or off-screen
    UpdateSelectionToolbarPosition(win);

    PaintReadAloudHighlight(win, hdc);

    // Page Hold frame (border-only rect marking captured viewport)
    if (dm->AsFixed()) {
        dm->AsFixed()->PaintPageHoldFrame(hdc, win);
    }

    if (win->fwdSearchMark.show) {
        PaintForwardSearchMark(win, hdc);
    }

    PaintKeyboardLinkTargets(win, hdc);
    PaintKeyboardTextCaret(win, hdc);

    if (!rendering) {
        DebugShowLinks(dm, hdc);
        DebugShowFitContentArea(dm, hdc);
    }
    return shouldPaint;
}

// Document keyboard focus lives on hwndFrame: AdvanceFocus() includes the frame
// as the "document" tab target, and canvas clicks call HwndSetFocus(hwndFrame)
// so arrow keys reach the frame. Optional focus ring is gated by
// ShowDocumentFocusIndicator (default off; #4644).
static bool CanvasShouldShowKeyboardFocus(MainWindow* win) {
    if (!win || !win->hwndFrame || !win->hwndCanvas) {
        return false;
    }
    if (!gGlobalPrefs || !gGlobalPrefs->showDocumentFocusIndicator) {
        return false;
    }
    if (win->presentation || win->isFullScreen) {
        return false;
    }
    return GetFocus() == win->hwndFrame;
}

// Draw a keyboard-focus ring on the canvas when document focus is on the frame
// (AdvanceFocus tab target). Call after painting the canvas client area (#4644).
void DrawCanvasKeyboardFocusIfNeeded(MainWindow* win, HDC hdc) {
    if (!hdc || !CanvasShouldShowKeyboardFocus(win)) {
        return;
    }
    Rect rc = HwndClientRect(win->hwndCanvas);
    // inset so the dashed rect is fully inside the client area
    rc.Inflate(-1, -1);
    if (!rc.IsEmpty()) {
        RECT nativeRect = ToRECT(rc);
        DrawFocusRect(hdc, &nativeRect);
    }
}

// Invalidate the canvas so the focus ring is shown/hidden after focus changes.
void InvalidateCanvasKeyboardFocus(MainWindow* win) {
    if (!win || !win->hwndCanvas) {
        return;
    }
    // Still invalidate when the setting is on so the ring appears/disappears
    // with focus; when off, skip the repaint cost.
    if (!gGlobalPrefs || !gGlobalPrefs->showDocumentFocusIndicator) {
        return;
    }
    HwndInvalidate(win->hwndCanvas);
}

// ---- arch radius + reference line -------------------------------------------

// circumcircle through three points; false on a (near-)collinear set
static bool ArchCircumcircle3F(float ax, float ay, float bx, float by, float cx, float cy, float* ccxOut, float* ccyOut,
                               float* rOut) {
    float d = 2.0f * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
    if (fabsf(d) < 1e-9f) {
        return false;
    }
    float a2 = ax * ax + ay * ay;
    float b2 = bx * bx + by * by;
    float c2 = cx * cx + cy * cy;
    float ux = (a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d;
    float uy = (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d;
    float dx = ax - ux;
    float dy = ay - uy;
    *ccxOut = ux;
    *ccyOut = uy;
    *rOut = sqrtf(dx * dx + dy * dy);
    return *rOut > 0.0001f;
}

// sampled screen-space arc from a to b whose sweep passes through the bulge
// side; all arguments are PAGE points (circles stay circles: the display
// transform is uniform-scale + translation/rotation). Returns point count.
static int ArchArcScreenPoints(DisplayModel* dm, int pageNo, PointF a, PointF b, PointF bulge, Gdiplus::PointF* out,
                               int maxOut) {
    if (maxOut < 2) {
        return 0;
    }
    Point sa = dm->CvtToScreen(pageNo, a);
    Point sb = dm->CvtToScreen(pageNo, b);
    Point sc = dm->CvtToScreen(pageNo, bulge);
    float ccx = 0.0f, ccy = 0.0f, r = 0.0f;
    if (!ArchCircumcircle3F((float)sa.x, (float)sa.y, (float)sb.x, (float)sb.y, (float)sc.x, (float)sc.y, &ccx, &ccy,
                            &r)) {
        return 0;
    }
    float a1 = atan2f((float)sa.y - ccy, (float)sa.x - ccx);
    float a2 = atan2f((float)sb.y - ccy, (float)sb.x - ccx);
    const float twoPi = 6.2831853f;
    float sweep = a2 - a1;
    while (sweep > twoPi) {
        sweep -= twoPi;
    }
    while (sweep < -twoPi) {
        sweep += twoPi;
    }
    float sweepAlt = sweep - (sweep > 0 ? twoPi : -twoPi);
    // pick the sweep whose mid-angle point lands nearer the bulge point
    float m1 = a1 + sweep * 0.5f;
    float m2 = a1 + sweepAlt * 0.5f;
    float q1x = ccx + r * cosf(m1);
    float q1y = ccy + r * sinf(m1);
    float q2x = ccx + r * cosf(m2);
    float q2y = ccy + r * sinf(m2);
    float d1 = (q1x - (float)sc.x) * (q1x - (float)sc.x) + (q1y - (float)sc.y) * (q1y - (float)sc.y);
    float d2 = (q2x - (float)sc.x) * (q2x - (float)sc.x) + (q2y - (float)sc.y) * (q2y - (float)sc.y);
    float use = (d1 <= d2) ? sweep : sweepAlt;
    int n = 32;
    if (n > maxOut - 1) {
        n = maxOut - 1;
    }
    for (int i = 0; i <= n; i++) {
        float t = a1 + use * ((float)i / (float)n);
        out[i] = Gdiplus::PointF(ccx + r * cosf(t), ccy + r * sinf(t));
    }
    return n + 1;
}

// full-page guide line through two page points (thin, subtle gray)
static void PaintArchReferenceLine(DisplayModel* dm, int pageNo, PointF a, PointF b, Gdiplus::Graphics* gs) {
    static Gdiplus::Pen refPen(Gdiplus::Color(150, 130, 130, 130), 1.0f);
    if (!dm->ValidPageNo(pageNo)) {
        return;
    }
    Point sa = dm->CvtToScreen(pageNo, a);
    Point sb = dm->CvtToScreen(pageNo, b);
    float sax = (float)sa.x;
    float say = (float)sa.y;
    float dx = (float)(sb.x - sa.x);
    float dy = (float)(sb.y - sa.y);
    if (fabsf(dx) < 1e-4f && fabsf(dy) < 1e-4f) {
        return;
    }
    RectF mb = dm->GetEngine()->PageMediabox(pageNo);
    Point q0 = dm->CvtToScreen(pageNo, PointF{mb.x, mb.y});
    Point q1 = dm->CvtToScreen(pageNo, PointF{mb.x + mb.dx, mb.y + mb.dy});
    float x0 = std::min((float)q0.x, (float)q1.x);
    float x1 = std::max((float)q0.x, (float)q1.x);
    float y0 = std::min((float)q0.y, (float)q1.y);
    float y1 = std::max((float)q0.y, (float)q1.y);
    // slab clip: intersect the infinite line's t-range with the page rect
    float tLo = -1e18f;
    float tHi = 1e18f;
    if (fabsf(dx) > 1e-6f) {
        float ta = (x0 - sax) / dx;
        float tb = (x1 - sax) / dx;
        tLo = std::max(tLo, std::min(ta, tb));
        tHi = std::min(tHi, std::max(ta, tb));
    } else if (sax < x0 || sax > x1) {
        return;
    }
    if (fabsf(dy) > 1e-6f) {
        float ta = (y0 - say) / dy;
        float tb = (y1 - say) / dy;
        tLo = std::max(tLo, std::min(ta, tb));
        tHi = std::min(tHi, std::max(ta, tb));
    } else if (say < y0 || say > y1) {
        return;
    }
    if (tLo > tHi) {
        return;
    }
    gs->DrawLine(&refPen, (int)(sax + tLo * dx), (int)(say + tLo * dy), (int)(sax + tHi * dx), (int)(say + tHi * dy));
}

// saved radius measurement: dashed chord + teal arc + "r=" label at the bulge
static void PaintArchRadiusMeasurement(DisplayModel* dm, int pageNo, const ArchMeasurement& meas, int unit,
                                       Gdiplus::Graphics* gs) {
    static Gdiplus::Pen radiusPen(Gdiplus::Color(255, 0, 180, 160), 2.0f); // teal
    static Gdiplus::Pen chordPen(Gdiplus::Color(255, 0, 180, 160), 1.0f);
    static Gdiplus::SolidBrush radiusBrush(Gdiplus::Color(255, 0, 180, 160));
    static Gdiplus::Font labelFont(L"MS Shell Dlg", 9);
    static Gdiplus::SolidBrush labelTextBrush(Gdiplus::Color(255, 255, 255, 255)); // white label (legibility)
    static Gdiplus::SolidBrush labelBgBrush(Gdiplus::Color(180, 30, 30, 30));
    chordPen.SetDashStyle(Gdiplus::DashStyleDash);
    PointF a{meas.p1x, meas.p1y};
    PointF b{meas.p2x, meas.p2y};
    PointF bulge{meas.p3x, meas.p3y};
    Gdiplus::PointF pts[33];
    int n = ArchArcScreenPoints(dm, pageNo, a, b, bulge, pts, dimof(pts));
    if (n < 2) {
        return;
    }
    Point sa = dm->CvtToScreen(pageNo, a);
    Point sb = dm->CvtToScreen(pageNo, b);
    Point sc = dm->CvtToScreen(pageNo, bulge);
    gs->DrawLine(&chordPen, sa.x, sa.y, sb.x, sb.y);
    gs->DrawLines(&radiusPen, pts, n);
    int r = 3;
    gs->FillEllipse(&radiusBrush, sa.x - r, sa.y - r, 2 * r, 2 * r);
    gs->FillEllipse(&radiusBrush, sb.x - r, sb.y - r, 2 * r, 2 * r);
    gs->FillEllipse(&radiusBrush, sc.x - r, sc.y - r, 2 * r, 2 * r);
    const WCHAR* unitNames[] = {L"mm", L"cm", L"m", L"in", L"ft"};
    WCHAR label[128];
    float dispLen = meas.len / kMeterPerUnit[unit];
    swprintf_s(label, L"r=%.2f %s", dispLen, unitNames[unit]);
    if (gGlobalPrefs->archDecimalSeparator == 1) {
        for (WCHAR* p = label; *p; ++p) {
            if (*p == L'.') {
                *p = L',';
            }
        }
    }
    Gdiplus::RectF textSize;
    gs->MeasureString(label, -1, &labelFont, Gdiplus::PointF(0, 0), &textSize);
    Gdiplus::RectF bgRect((float)sc.x + 6, (float)sc.y - 16, textSize.Width + 8, textSize.Height + 4);
    gs->FillRectangle(&labelBgBrush, bgRect);
    gs->DrawString(label, -1, &labelFont, Gdiplus::PointF(bgRect.X + 4, bgRect.Y + 2), &labelTextBrush);
}

static void FinalizeArchRadius(MainWindow* win, int pageNo) {
    PointF p1 = win->archTools.point1;
    PointF p2 = win->archTools.point2;
    PointF p3 = win->archTools.point3;
    float ccx = 0.0f, ccy = 0.0f, rPage = 0.0f;
    if (!ArchCircumcircle3F(p1.x, p1.y, p2.x, p2.y, p3.x, p3.y, &ccx, &ccy, &rPage)) {
        LogInfo("[arch] Radius: degenerate 3-point set (collinear?) — nothing added");
        win->archTools.dragLine = 0;
        ScheduleRepaint(win, 0);
        return;
    }
    ArchMeasurement meas{};
    meas.pageNo = pageNo;
    meas.p1x = p1.x;
    meas.p1y = p1.y;
    meas.p2x = p2.x;
    meas.p2y = p2.y;
    meas.p3x = p3.x;
    meas.p3y = p3.y;
    meas.kind = 1;
    meas.unit = win->archTools.unit;
    auto& ps = win->archTools.GetScaleForPage(pageNo);
    if (ps.scaleSet && ps.scaleFactor > 0.0f) {
        // archScaleFactor is page units per METER (canonical)
        meas.x = ccx / ps.scaleFactor;
        meas.y = ccy / ps.scaleFactor;
        meas.len = rPage / ps.scaleFactor; // radius in meters
        meas.scaled = true;
    } else {
        meas.x = ccx;
        meas.y = ccy;
        meas.len = rPage;
        meas.scaled = false;
    }
    int idx = win->archTools.measurements.Append(meas);
    LogInfo("[arch] FinalizeArchRadius: idx=%d r=%.4g (page %.2f pt)", idx, meas.len, rPage);
    win->archTools.dragLine = 0;
    ScheduleRepaint(win, 0);
}

static void FinalizeArchReferenceLine(MainWindow* win, int pageNo) {
    PointF p1 = win->archTools.point1;
    PointF p2 = win->archTools.point2;
    float dx = p2.x - p1.x;
    float dy = p2.y - p1.y;
    if (dx * dx + dy * dy < 1e-4f) {
        LogInfo("[arch] RefLine: degenerate same-point click — nothing added");
        return;
    }
    ArchMeasurement meas{};
    meas.pageNo = pageNo;
    meas.p1x = p1.x;
    meas.p1y = p1.y;
    meas.p2x = p2.x;
    meas.p2y = p2.y;
    meas.kind = 2;
    meas.unit = win->archTools.unit;
    meas.scaled = false;
    int idx = win->archTools.measurements.Append(meas);
    LogInfo("[arch] RefLine: added idx=%d p1=(%.2f,%.2f) p2=(%.2f,%.2f)", idx, p1.x, p1.y, p2.x, p2.y);
    ScheduleRepaint(win, 0);
}

extern int gPageLayoutEpoch; // DisplayModel.cpp — bumped by every Relayout (#4 cache key)

static void OnPaintDocument(MainWindow* win) {
    auto t = TimeGet();
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(win->hwndCanvas, &ps);

    if (win->presentation == PM_BLACK_SCREEN) {
        HdcFillRect(hdc, ToRect(ps.rcPaint), GetStockBrush(BLACK_BRUSH));
    } else if (win->presentation == PM_WHITE_SCREEN) {
        HdcFillRect(hdc, ToRect(ps.rcPaint), GetStockBrush(WHITE_BRUSH));
    } else {
        Rect paintRc = ToRect(ps.rcPaint);
        bool shouldPaint = DrawDocument(win, win->buffer->GetDC(), paintRc);
        // Autoroller virtual sub-window: paint the NEXT VIEWPORT POSITION into the band above
        // the descending line by shifting the viewport one viewport ahead for a second
        // DrawDocument into the same buffer — every normal layer is duplicated (frames, trim,
        // TC2, selection, annotations, dark mode, placeholders). The band region was invalidated
        // by the tick, so paintRc covers it and the flush at :5439 brings it to the screen.
        // item 3 G2: keep the band preview visible while the trim-config dialog pauses the
        // autoroller (active OR paused-by-trim) — line + band stay in place, frozen
        if (win->autoScroll.autorollerMode && (win->autoScroll.active || win->autoScroll.autoPausedByTrimConfig)) {
            auto* dm = win->AsFixed();
            if (dm) {
                Rect vp = dm->GetViewPort(); // unshifted
                int lineY = (int)win->autoScroll.autorollerLineY;
                if (lineY > 0) {
                    HDC bufHdc = win->buffer->GetDC();
                    int saved = SaveDC(bufHdc);
                    // same clip as the hook's clipRect, in CLIENT space (buffer device coords):
                    // top = 0 (A2 overlap: the next-viewport content covers the current top strip
                    // from row 0 — no gap, no text cut at the seam), bottom = lineY
                    // = the line's own client row (one origin — posY must not enter here)
                    RECT band{0, 0, vp.dx, lineY};
                    IntersectClipRect(bufHdc, band.left, band.top, band.right, band.bottom);
                    // phase2-anchor: the preview anchor is ALWAYS the FORWARD neighbor (posY +
                    // cycle step) in BOTH directions — direction changes only the line motion +
                    // boundary actions, never the anchor. item 4: the shift is the cycle step
                    // (vpDy - O == the blue lag row): the band shows exactly the content the
                    // next advance lands on.
                    dm->paintViewPortOffsetY = AutorollerCycleStep(win);
                    // #4 cache shifted rects (perf): the shifted viewport (vp.y + cycleStep)
                    // changes only on a CYCLE ADVANCE / zoom / scroll / relayout — not every
                    // frame. HIT only when owner + viewport + anchor offset + page count +
                    // layout epoch ALL match; else recompute and store. The unshifted restore
                    // below always recomputes the real rects (authoritative for hit-testing).
                    {
                        auto& cache = win->autoScroll.previewRects;
                        const int step = (int)dm->paintViewPortOffsetY;
                        const int nPages = dm->PageCount();
                        const bool hit = cache.owner == dm && cache.vpX == vp.x && cache.vpY == vp.y &&
                                         cache.vpDx == vp.dx && cache.vpDy == vp.dy && cache.offset == step &&
                                         cache.pageCount == nPages && cache.epoch == gPageLayoutEpoch &&
                                         cache.pageOnScreen.len == nPages && cache.visibleRatio.len == nPages;
                        if (hit) {
                            for (int pageNo = 1; pageNo <= nPages; pageNo++) {
                                PageInfo* pi = dm->GetPageInfo(pageNo);
                                if (!pi) {
                                    continue;
                                }
                                pi->pageOnScreen = cache.pageOnScreen[pageNo - 1];
                                pi->visibleRatio = cache.visibleRatio[pageNo - 1];
                            }
                        } else {
                            dm->RecalcVisibleParts(); // page rects + visibility follow the shifted viewport
                            VecReserve(cache.pageOnScreen, nPages);
                            VecReserve(cache.visibleRatio, nPages);
                            cache.pageOnScreen.len = nPages;
                            cache.visibleRatio.len = nPages;
                            for (int pageNo = 1; pageNo <= nPages; pageNo++) {
                                PageInfo* pi = dm->GetPageInfo(pageNo);
                                cache.pageOnScreen[pageNo - 1] = pi ? pi->pageOnScreen : Rect(0, 0, 0, 0);
                                cache.visibleRatio[pageNo - 1] = pi ? pi->visibleRatio : 0.0f;
                            }
                            cache.owner = dm;
                            cache.vpX = vp.x;
                            cache.vpY = vp.y;
                            cache.vpDx = vp.dx;
                            cache.vpDy = vp.dy;
                            cache.offset = step;
                            cache.pageCount = nPages;
                            cache.epoch = gPageLayoutEpoch;
                        }
                    }
                    DrawDocument(win, bufHdc, paintRc);
                    dm->paintViewPortOffsetY = 0; // scoped to the preview paint only (mouse hits the real view)
                    dm->RecalcVisibleParts();     // restore the real page rects
                    if (saved) {
                        RestoreDC(bufHdc, saved);
                    }
                }
            }
        }
        // Flush when the focus ring is needed so DrawFocusRect is not XOR'd
        // on top of a stale frame that already had a ring.
        bool showFocus = CanvasShouldShowKeyboardFocus(win);
        // A partial (strip) paint must always flush: DrawDocument just repainted
        // that band into the buffer (background + whatever tiles are ready), and
        // skipping the blit leaves the previous frame's glyphs there — the
        // "duplicated / stretched letters" artifact on a fast drag. The
        // no-flicker skip only matters for a full repaint of an empty buffer.
        bool partialPaint = paintRc.dx < win->buffer->rect.dx || paintRc.dy < win->buffer->rect.dy;
        if (!gNoFlickerRender || shouldPaint || showFocus || partialPaint) {
            // Arch Tools: draw scale line, measurements, align line / drag preview,
            // and page-crop overlay INTO offscreen buffer BEFORE Flush to prevent
            // flicker. Align (toolMode 5) and page crop (toolMode 6) are activated
            // from the Edit bar without setting archTools.on, so they are gated by
            // toolMode too (not only by archTools.on).
            if (gGlobalPrefs->archToolsEnabled && win->AsFixed() &&
                (win->archTools.on || win->archTools.toolMode == 5 || win->archTools.toolMode == 6)) {
                auto* dm = win->AsFixed();
                int curPageNo = dm->CurrentPageNo();
                auto& scaleState = win->archTools.GetScaleForPage(curPageNo);

                bool hasMeasurementOnPage = false;
                for (const ArchMeasurement& meas : win->archTools.measurements) {
                    if (meas.pageNo == curPageNo) {
                        hasMeasurementOnPage = true;
                        break;
                    }
                }

                // early-out: idle paints (no scale line, no measurement on this
                // page, no in-progress line, no erase crosshair) skip Graphics
                // and all GDI+ object construction entirely
                bool nothingToDraw = !scaleState.scaleSet && !hasMeasurementOnPage && win->archTools.dragLine <= 0 &&
                                     !win->archTools.eraseMode && !win->captureTool.on &&
                                     !(win->archTools.toolMode == 5 && win->archTools.alignLine.defined) &&
                                     !win->archTools.cropBboxDefined;
                if (!nothingToDraw) {
                    HDC bufHdc = win->buffer->GetDC();
                    Gdiplus::Graphics gs(bufHdc);

                    // shared immutable GDI+ objects, constructed once (GDI+ is
                    // started at app init and never shut down, so statics are
                    // safe); reused across paints to avoid per-WM_PAINT churn
                    static Gdiplus::Pen scalePen(Gdiplus::Color(255, 0, 200, 0), 2); // green
                    static Gdiplus::SolidBrush scaleBrush(Gdiplus::Color(255, 0, 200, 0));
                    static Gdiplus::Font fontBold(L"MS Shell Dlg", 9, Gdiplus::FontStyleBold);
                    static Gdiplus::SolidBrush scaleTextBrush(Gdiplus::Color(255, 255, 255, 255)); // white on dark bg
                    static Gdiplus::SolidBrush bgBrush(Gdiplus::Color(180, 30, 30, 30));
                    static Gdiplus::Pen measurePen(Gdiplus::Color(255, 0, 100, 255), 2); // blue
                    static Gdiplus::SolidBrush measureBrush(Gdiplus::Color(255, 0, 100, 255));
                    static Gdiplus::Font fontReg(L"MS Shell Dlg", 9);
                    static Gdiplus::SolidBrush measureTextBrush(Gdiplus::Color(255, 200, 200, 200));
                    static Gdiplus::Pen dragPen(Gdiplus::Color(255, 255, 165, 0), 2); // orange
                    static Gdiplus::SolidBrush dragBrush(Gdiplus::Color(255, 255, 165, 0));
                    static Gdiplus::Pen erasePen(Gdiplus::Color(255, 255, 0, 0), 3); // red 3px

                    // Draw persistent scale line (green)
                    if (scaleState.scaleSet) {
                        if (dm->ValidPageNo(curPageNo)) {
                            Point p1 =
                                dm->CvtToScreen(curPageNo, PointF{scaleState.scaleLineP1x, scaleState.scaleLineP1y});
                            Point p2 =
                                dm->CvtToScreen(curPageNo, PointF{scaleState.scaleLineP2x, scaleState.scaleLineP2y});
                            gs.DrawLine(&scalePen, p1.x, p1.y, p2.x, p2.y);
                            // Endpoint circles
                            int r = 4;
                            gs.FillEllipse(&scaleBrush, p1.x - r, p1.y - r, 2 * r, 2 * r);
                            gs.FillEllipse(&scaleBrush, p2.x - r, p2.y - r, 2 * r, 2 * r);
                            // Label at midpoint showing real measure - theme-aware bg (semi-transparent dark)
                            const WCHAR* unitNames[] = {L"mm", L"cm", L"m", L"in", L"ft"};
                            float dx = scaleState.scaleLineP2x - scaleState.scaleLineP1x;
                            float dy = scaleState.scaleLineP2y - scaleState.scaleLineP1y;
                            float pageLenPt = sqrtf(dx * dx + dy * dy);
                            // archScaleFactor is now page units per METER (canonical)
                            // realLen in meters = pageLenPt / archScaleFactor
                            // Convert to current display unit
                            float realLenM = (scaleState.scaleFactor > 0) ? (pageLenPt / scaleState.scaleFactor) : 0.0f;
                            float displayLen = realLenM / kMeterPerUnit[scaleState.unit];
                            WCHAR label[128];
                            swprintf_s(label, L"%.2f %s", displayLen, unitNames[scaleState.unit]);
                            // Apply decimal separator preference
                            if (gGlobalPrefs->archDecimalSeparator == 1) {
                                for (WCHAR* p = label; *p; ++p) {
                                    if (*p == L'.') *p = L',';
                                }
                            }
                            int midX = (p1.x + p2.x) / 2;
                            int midY = (p1.y + p2.y) / 2;
                            // Semi-transparent dark background matching theme - measure text for proper size
                            Gdiplus::RectF textSize;
                            gs.MeasureString(label, -1, &fontBold, Gdiplus::PointF(0, 0), &textSize);
                            Gdiplus::RectF bgRect((float)midX + 6, (float)midY - 16, textSize.Width + 8,
                                                  textSize.Height + 4);
                            gs.FillRectangle(&bgBrush, bgRect);
                            gs.DrawString(label, -1, &fontBold, Gdiplus::PointF(bgRect.X + 4, bgRect.Y + 2),
                                          &scaleTextBrush);
                        }
                    }

                    // Draw saved measurements: segment (blue) / radius arc
                    // (teal, kind 1) / full-page reference line (kind 2)
                    for (const ArchMeasurement& meas : win->archTools.measurements) {
                        if (meas.pageNo != curPageNo) continue;
                        if (meas.kind == 2) {
                            PaintArchReferenceLine(dm, curPageNo, PointF{meas.p1x, meas.p1y},
                                                   PointF{meas.p2x, meas.p2y}, &gs);
                            continue;
                        }
                        if (meas.kind == 1) {
                            PaintArchRadiusMeasurement(dm, curPageNo, meas, scaleState.unit, &gs);
                            continue;
                        }
                        if (dm->ValidPageNo(curPageNo)) {
                            Point p1 = dm->CvtToScreen(curPageNo, PointF{meas.p1x, meas.p1y});
                            Point p2 = dm->CvtToScreen(curPageNo, PointF{meas.p2x, meas.p2y});
                            gs.DrawLine(&measurePen, p1.x, p1.y, p2.x, p2.y);
                            // Endpoint circles
                            int r = 3;
                            gs.FillEllipse(&measureBrush, p1.x - r, p1.y - r, 2 * r, 2 * r);
                            gs.FillEllipse(&measureBrush, p2.x - r, p2.y - r, 2 * r, 2 * r);
                            // Label at midpoint - theme-aware bg - measure text for proper size
                            const WCHAR* unitNames[] = {L"mm", L"cm", L"m", L"in", L"ft"};
                            WCHAR label[128];
                            // meas.x/y/len are now in METERS (canonical). Convert to current display unit.
                            float dispX = meas.x / kMeterPerUnit[scaleState.unit];
                            float dispY = meas.y / kMeterPerUnit[scaleState.unit];
                            float dispLen = meas.len / kMeterPerUnit[scaleState.unit];
                            swprintf_s(label, L"x=%.2f y=%.2f L=%.2f %s", dispX, dispY, dispLen,
                                       unitNames[scaleState.unit]);
                            // Apply decimal separator preference
                            if (gGlobalPrefs->archDecimalSeparator == 1) {
                                for (WCHAR* p = label; *p; ++p) {
                                    if (*p == L'.') *p = L',';
                                }
                            }
                            int midX = (p1.x + p2.x) / 2;
                            int midY = (p1.y + p2.y) / 2;
                            Gdiplus::RectF textSize;
                            gs.MeasureString(label, -1, &fontReg, Gdiplus::PointF(0, 0), &textSize);
                            Gdiplus::RectF bgRect((float)midX + 4, (float)midY - 14, textSize.Width + 8,
                                                  textSize.Height + 4);
                            gs.FillRectangle(&bgBrush, bgRect);
                            gs.DrawString(label, -1, &fontReg, Gdiplus::PointF(bgRect.X + 4, bgRect.Y + 2),
                                          &measureTextBrush);
                        }
                    }

                    // Draw in-progress line. point1/point2 are page coords, so
                    // the pinned line follows the page while the user
                    // pans/zooms between clicks. Mode 4 shows the final guide
                    // line directly; mode 3 (radius) previews the arc at the
                    // tracked bulge point after the chord is set.
                    // Mode 5 (align): live rubber-band line during drag (measure-style).
                    if (win->archTools.dragLine > 0 && dm->ValidPageNo(curPageNo)) {
                        int archMode = win->archTools.toolMode;
                        if (archMode == 4) {
                            PaintArchReferenceLine(dm, curPageNo, win->archTools.point1, win->archTools.point2, &gs);
                        } else {
                            Point p1 = dm->CvtToScreen(curPageNo, win->archTools.point1);
                            Point p2 = dm->CvtToScreen(curPageNo, win->archTools.point2);
                            if (archMode == 5) {
                                // Align mode: purple dashed line (matches finalized align preview color)
                                static Gdiplus::Pen alignDragPen(Gdiplus::Color(255, 170, 0, 255), 2.0f);
                                alignDragPen.SetDashStyle(Gdiplus::DashStyleDash);
                                gs.DrawLine(&alignDragPen, p1.x, p1.y, p2.x, p2.y);
                                int r = 4;
                                static Gdiplus::SolidBrush alignDragBrush(Gdiplus::Color(255, 170, 0, 255));
                                gs.FillEllipse(&alignDragBrush, p1.x - r, p1.y - r, 2 * r, 2 * r);
                                gs.FillEllipse(&alignDragBrush, p2.x - r, p2.y - r, 2 * r, 2 * r);
                            } else {
                                dragPen.SetDashStyle(Gdiplus::DashStyleDash); // idempotent; shared pen
                                gs.DrawLine(&dragPen, p1.x, p1.y, p2.x, p2.y);
                                // Endpoint circles
                                int r = 4;
                                gs.FillEllipse(&dragBrush, p1.x - r, p1.y - r, 2 * r, 2 * r);
                                gs.FillEllipse(&dragBrush, p2.x - r, p2.y - r, 2 * r, 2 * r);
                                if (archMode == 3 && win->archTools.dragLine == 2) {
                                    // chord is set: arc preview follows the cursor
                                    static Gdiplus::Pen arcPreviewPen(Gdiplus::Color(255, 0, 180, 160), 2.0f);
                                    Gdiplus::PointF arcPts[33];
                                    int nArc =
                                        ArchArcScreenPoints(dm, curPageNo, win->archTools.point1, win->archTools.point2,
                                                            win->archTools.point3, arcPts, dimof(arcPts));
                                    if (nArc >= 2) {
                                        gs.DrawLines(&arcPreviewPen, arcPts, nArc);
                                    }
                                }
                            }
                        }
                    }

                    // Page-crop overlay (toolMode 6): nomacs "Crop Image" parity.
                    // Rotated box: corners = center ± R(θ)·(±w/2, ±h/2). Overlay outside
                    // the rotated poly (clip-exclude), accent border + 8 rotated handles.
                    if (win->archTools.toolMode == 6 && win->archTools.cropBboxDefined && dm->ValidPageNo(curPageNo)) {
                        RectF box = win->archTools.cropBboxPage;
                        float halfW = box.dx * 0.5f, halfH = box.dy * 0.5f;
                        PointF centerPage{box.x + halfW, box.y + halfH};
                        Point center = dm->CvtToScreen(curPageNo, centerPage);
                        const float PI = 3.14159265358979323846f;
                        float rad = win->archTools.cropAngle * PI / 180.0f;
                        float cosA = cosf(rad), sinA = sinf(rad);
                        auto rot = [&](float lx, float ly) -> Gdiplus::Point {
                            float wx = cosA * lx - sinA * ly;
                            float wy = sinA * lx + cosA * ly;
                            Point p = dm->CvtToScreen(curPageNo, PointF{centerPage.x + wx, centerPage.y + wy});
                            return Gdiplus::Point(p.x, p.y);
                        };
                        // 4 corners screen space: TL, TR, BR, BL
                        Gdiplus::Point corners[4] = {
                            rot(-halfW, -halfH),
                            rot(halfW, -halfH),
                            rot(halfW, halfH),
                            rot(-halfW, halfH),
                        };
                        // Page bounds (overlay extents).
                        RectF mb = dm->GetEngine()->PageMediabox(curPageNo);
                        Point pageTL = dm->CvtToScreen(curPageNo, PointF{mb.x, mb.y});
                        Point pageBR = dm->CvtToScreen(curPageNo, PointF{mb.Right(), mb.Bottom()});

                        // Theme colors.
                        COLORREF colBg = ThemeWindowBackgroundColor();
                        COLORREF colEdge = ThemeEdgeColor();
                        COLORREF colTxt = ThemeWindowTextColor();
                        auto translucent = [](COLORREF c, BYTE alpha) {
                            return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
                        };
                        Gdiplus::Color overlayCol = translucent(colBg, 150); // dim outside region
                        Gdiplus::Color borderCol = translucent(colEdge, 255);
                        Gdiplus::Color handleFillCol = translucent(colTxt, 230);
                        Gdiplus::Color handleBorderCol = translucent(colEdge, 255);

                        // ---- Overlay OUTSIDE the rotated poly (clip-exclude) ----
                        Gdiplus::GraphicsPath boxPath;
                        boxPath.AddLine(corners[0], corners[1]);
                        boxPath.AddLine(corners[1], corners[2]);
                        boxPath.AddLine(corners[2], corners[3]);
                        boxPath.AddLine(corners[3], corners[0]);
                        boxPath.CloseFigure();
                        gs.SetClip(&boxPath, Gdiplus::CombineModeExclude);
                        Gdiplus::SolidBrush overlayBrush(overlayCol);
                        gs.FillRectangle(&overlayBrush, (float)pageTL.x, (float)pageTL.y, (float)(pageBR.x - pageTL.x),
                                         (float)(pageBR.y - pageTL.y));
                        gs.ResetClip();

                        // ---- Accent border (4 lines through rotated corners) ----
                        Gdiplus::Pen cropBoxPen(borderCol, 2.0f);
                        for (int i = 0; i < 4; i++) {
                            gs.DrawLine(&cropBoxPen, (float)corners[i].X, (float)corners[i].Y,
                                        (float)corners[(i + 1) % 4].X, (float)corners[(i + 1) % 4].Y);
                        }

                        // ---- 8 handles (4 corners + 4 edge midpoints, rotated) ----
                        int hs = kResizeHandleSize / 2;
                        Gdiplus::SolidBrush handleBrush(handleFillCol);
                        Gdiplus::Pen handlePen(handleBorderCol, 1.0f);
                        PointF mids[4] = {PointF{0, -halfH}, PointF{halfW, 0}, PointF{0, halfH}, PointF{-halfW, 0}};
                        Gdiplus::Point handlePts[8];
                        for (int i = 0; i < 4; i++) handlePts[i] = corners[i];
                        for (int i = 0; i < 4; i++) handlePts[4 + i] = rot(mids[i].x, mids[i].y);
                        for (int i = 0; i < 8; i++) {
                            gs.FillRectangle(&handleBrush, (float)handlePts[i].X - hs, (float)handlePts[i].Y - hs,
                                             (float)(hs * 2), (float)(hs * 2));
                            gs.DrawRectangle(&handlePen, (float)handlePts[i].X - hs, (float)handlePts[i].Y - hs,
                                             (float)(hs * 2), (float)(hs * 2));
                        }

                        // ---- Rotate grip: circle below the bottom-edge-midpoint handle ----
                        // PowerPoint-style grip; faint guide line from the bottom edge midpoint
                        // to the circle. Dragging it rotates the box (relative delta, no jump).
                        Gdiplus::Point botMid = rot(0, halfH);
                        Point gripPt = GetCropRotateGripScreen(win, box, curPageNo);
                        {
                            static Gdiplus::Pen guidePen(translucent(colEdge, 110), 1.0f);
                            gs.DrawLine(&guidePen, (float)botMid.X, (float)botMid.Y, (float)gripPt.x, (float)gripPt.y);
                            int gr = 6;
                            static Gdiplus::Pen gripPen(translucent(colEdge, 255), 2.0f);
                            gs.DrawEllipse(&gripPen, (float)gripPt.x - gr, (float)gripPt.y - gr, (float)gr * 2,
                                           (float)gr * 2);
                            static Gdiplus::Pen crossPen(translucent(colTxt, 200), 1.0f);
                            gs.DrawLine(&crossPen, (float)gripPt.x - 3, (float)gripPt.y, (float)gripPt.x + 3,
                                        (float)gripPt.y);
                            gs.DrawLine(&crossPen, (float)gripPt.x, (float)gripPt.y - 3, (float)gripPt.x,
                                        (float)gripPt.y + 3);
                        }
                    }

                    // Arch align preview: line + dashed translucent crop rect + "%.1f°" readout.
                    // Gated on toolMode==5 so ESC / mode switch hides the preview.
                    if (win->archTools.toolMode == 5 && win->archTools.alignLine.defined &&
                        win->archTools.alignLine.pageNo == curPageNo && dm->ValidPageNo(curPageNo)) {
                        MainWindow::AlignLine& al = win->archTools.alignLine;
                        // R7: align line drawn as-is (no post-apply rotation by total
                        // angle). After a single apply the line is cleared in
                        // FinalizeAlign, so this block only renders the live drag /
                        // pre-apply line.
                        PointF p1page = al.p1, p2page = al.p2;
                        Point p1s = dm->CvtToScreen(curPageNo, p1page);
                        Point p2s = dm->CvtToScreen(curPageNo, p2page);
                        static Gdiplus::Pen alignPen(Gdiplus::Color(255, 170, 0, 255), 2); // purple
                        static Gdiplus::SolidBrush alignBrush(Gdiplus::Color(255, 170, 0, 255));
                        int r = 4;
                        gs.DrawLine(&alignPen, p1s.x, p1s.y, p2s.x, p2s.y);
                        gs.FillEllipse(&alignBrush, p1s.x - r, p1s.y - r, 2 * r, 2 * r);
                        gs.FillEllipse(&alignBrush, p2s.x - r, p2s.y - r, 2 * r, 2 * r);
                        // Dashed translucent crop rect outline (page coords -> screen)
                        PointF cropTLf{al.cropRectPage.x, al.cropRectPage.y};
                        PointF cropBRf{al.cropRectPage.x + al.cropRectPage.dx, al.cropRectPage.y + al.cropRectPage.dy};
                        Point cropTL = dm->CvtToScreen(curPageNo, cropTLf);
                        Point cropBR = dm->CvtToScreen(curPageNo, cropBRf);
                        float cdx = (float)(cropBR.x - cropTL.x);
                        float cdy = (float)(cropBR.y - cropTL.y);
                        static Gdiplus::Pen cropPen(Gdiplus::Color(120, 170, 0, 255), 1); // translucent purple
                        cropPen.SetDashStyle(Gdiplus::DashStyleDash);
                        gs.DrawRectangle(&cropPen, (float)cropTL.x, (float)cropTL.y, cdx, cdy);
                        // Angle readout near p2
                        WCHAR label[64];
                        swprintf_s(label, L"%.1f°", al.measuredAngleDeg);
                        Gdiplus::RectF textSize;
                        gs.MeasureString(label, -1, &fontReg, Gdiplus::PointF(0, 0), &textSize);
                        Gdiplus::RectF bgRect((float)p2s.x + 4, (float)p2s.y - textSize.Height - 2, textSize.Width + 8,
                                              textSize.Height + 4);
                        gs.FillRectangle(&bgBrush, bgRect);
                        gs.DrawString(label, -1, &fontReg, Gdiplus::PointF(bgRect.X + 4, bgRect.Y + 2),
                                      &measureTextBrush);
                    }

                    // Arch align drag preview: live rubber-band line between point1 and
                    // point2 while the user drags. alignLine.defined is only set in
                    // FinalizeAlign (after release), so during drag (dragLine==1) we draw
                    // point1->point2 directly so the user sees the line being drawn
                    // (measure/scale-like). point2 is updated live in OnMouseMove, so each
                    // repaint extends the line to the cursor.
                    if (win->archTools.toolMode == 5 && win->archTools.dragLine == 1 && dm->ValidPageNo(curPageNo)) {
                        Point p1s = dm->CvtToScreen(curPageNo, win->archTools.point1);
                        Point p2s = dm->CvtToScreen(curPageNo, win->archTools.point2);
                        static Gdiplus::Pen alignDragPen(Gdiplus::Color(255, 170, 0, 255), 2); // purple
                        static Gdiplus::SolidBrush alignDragBrush(Gdiplus::Color(255, 170, 0, 255));
                        int r = 4;
                        gs.DrawLine(&alignDragPen, p1s.x, p1s.y, p2s.x, p2s.y);
                        gs.FillEllipse(&alignDragBrush, p1s.x - r, p1s.y - r, 2 * r, 2 * r);
                        gs.FillEllipse(&alignDragBrush, p2s.x - r, p2s.y - r, 2 * r, 2 * r);
                    }

                    // Erase mode: draw red "+" crosshair overlay at mouse position
                    if (win->archTools.eraseMode) {
                        int cx = win->archTools.mousePos.x;
                        int cy = win->archTools.mousePos.y;
                        int sz = 16;
                        gs.DrawLine(&erasePen, cx - sz, cy, cx + sz, cy);
                        gs.DrawLine(&erasePen, cx, cy - sz, cx, cy + sz);
                    }

                    // Capture tool: stroke the captured/in-progress rect (page coords -> screen coords),
                    // dashed 1px accent, only on the page it was captured on.
                    if (win->captureTool.on && win->captureTool.pageRect.dx > 0 && win->captureTool.pageRect.dy > 0 &&
                        dm->ValidPageNo(curPageNo) && curPageNo == win->captureTool.pageNo) {
                        Rect r = dm->CvtToScreen(curPageNo, win->captureTool.pageRect);
                        static Gdiplus::Pen capPen(Gdiplus::Color(255, 0, 120, 215), 1); // Win accent
                        capPen.SetDashStyle(Gdiplus::DashStyleDash);
                        gs.DrawRectangle(&capPen, (float)r.x, (float)r.y, (float)r.dx, (float)r.dy);
                    }
                }
            }

            // blit only the region DrawDocument just repainted: with the
            // strip-scroll path (PA2) WM_PAINT covers just the exposed rows,
            // and a full-buffer blit would copy stale pixels over the
            // ScrollWindowEx-preserved screen content
            win->buffer->Flush(hdc, paintRc);
        }
    }

    // Autoroller: paint continuation page content above the descending line
    // (item 3 G2: also while the trim-config dialog pauses the autoroller — the line stays visible)
    if (win->autoScroll.autorollerMode && (win->autoScroll.active || win->autoScroll.autoPausedByTrimConfig)) {
        AutorollerPaintContinuation(win, hdc);
    }

    // Edit mode: in-page image bbox overlays. Drawn on the screen DC after
    // the flush (trim-lines pattern) so they show up on pure overlay
    // repaints too — the offscreen buffer is only flushed when a tile
    // actually rendered.
    if (win->editTools.on && win->editTools.imageEdits.len > 0 && win->AsFixed()) {
        EditToolsPaintImageOverlays(win, win->AsFixed(), hdc);
    }

    // trim config: draw the context-aware draggable red lines on top of the
    // page (after Flush, on screen DC) — every margin line whose screen y is
    // inside the viewport, for the current page and its visible neighbors
    if (win->trimConfigMode != 0) {
        auto* dm = win->AsFixed();
        if (dm) {
            TrimLineCand cands[10];
            int nCands = TrimCollectVisibleLines(win, dm, cands, 10);
            Gdiplus::Graphics gs(hdc);
            Gdiplus::Pen pen(Gdiplus::Color(255, 255, 0, 0), 2); // red 2px
            for (int i = 0; i < nCands; i++) {
                int pageW = (int)(cands[i].info.mbDx * cands[i].info.zoom);
                gs.DrawLine(&pen, cands[i].info.tl.x, cands[i].y, cands[i].info.tl.x + pageW, cands[i].y);
            }
        }
    }

    DrawCanvasKeyboardFocusIfNeeded(win, hdc);

    // Flashcard chapter label: update the floating overlay when the page
    // changes (recomputed only when the physical page differs from last).
    UpdateChapterOverlayText(win);

    EndPaint(win->hwndCanvas, &ps);
    if (gShowFrameRate) {
        win->frameRateWnd->ShowFrameRateDur(TimeSinceInMs(t));
    }
}

static void SetTextOrArrorCursor(DisplayModel* dm, Point pt) {
    if (dm->IsOverText(pt)) {
        SetCursorCached(IDC_IBEAM);
    } else {
        SetCursorCached(IDC_ARROW);
    }
}

// TODO: this gets called way too often
static LRESULT OnSetCursorMouseNone(MainWindow* win, HWND hwnd) {
    DisplayModel* dm = win->AsFixed();
    Point pt = HwndGetCursorPos(hwnd);
    if (!dm || !GetCursor() || pt.IsEmpty()) {
        win->DeleteToolTip();
        return FALSE;
    }
    if (GetNotificationForGroup(win->hwndCanvas, kNotifCursorPos)) {
        SetCursorCached(IDC_CROSS);
        return TRUE;
    }

    WindowTab* tab = win->CurrentTab();
    Annotation* selected = tab->selectedAnnotation;

    // Check if hovering over resize handle of selected annotation
    if (selected && AnnotationCanBeResized(selected->type)) {
        ResizeHandle handle = GetResizeHandleAt(win, pt, selected);
        if (handle != ResizeHandle::None) {
            SetCursorCached(GetCursorForResizeHandle(handle));
            return TRUE;
        }
    }

    // PDF form fields: I-beam over text/choice, hand over checkbox/radio
    {
        WidgetCursorKind kind = GetWidgetCursorKind(dm->GetWidgetAtPos(pt));
        if (kind == WidgetCursorKind::Text) {
            SetCursorCached(IDC_IBEAM);
            return TRUE;
        }
        if (kind == WidgetCursorKind::Button) {
            SetCursorCached(IDC_HAND);
            return TRUE;
        }
    }

    Annotation* annot = dm->GetAnnotationAtPos(pt, selected);
    if (annot && (selected || tab->editAnnotsWindow)) {
        SetCursorCached(IDC_HAND);
        return TRUE;
    }

    int pageNo = 0;
    IPageElement* pageEl = dm->GetElementAtPos(pt, &pageNo);
    if (!pageEl) {
        SetTextOrArrorCursor(dm, pt);
        win->DeleteToolTip();
        return TRUE;
    }
    Str text = pageEl->GetValue();
    if (!dm->ValidPageNo(pageNo)) {
        Kind kind = pageEl->GetKind();
        logf("OnSetCursorMouseIdle: page element '%s' of kind '%s' on invalid page %d\n", Str(text), Str(kind), pageNo);
        ReportIf(true);
        return TRUE;
    }
    auto r = pageEl->GetRect();
    Rect rc = dm->CvtToScreen(pageNo, r);
    win->ShowToolTip(text, rc, true);

    bool isLink = pageEl->Is(kindPageElementDest);

    if (isLink) {
        SetCursorCached(IDC_HAND);
    } else {
        SetTextOrArrorCursor(dm, pt);
    }
    return TRUE;
}

static LRESULT OnSetCursor(MainWindow* win, HWND hwnd) {
    ReportIf(win->hwndCanvas != hwnd);
    if (win->mouseAction != MouseAction::None) {
        win->DeleteToolTip();
    }

    // Edit mode: crosshair while a clipboard image is armed for placement
    if (win->editTools.on && win->editTools.pendingImage) {
        SetCursorCached(IDC_CROSS);
        win->DeleteToolTip();
        return TRUE;
    }

    // Edit mode: move/resize cursors over the selected image bbox
    if (win->editTools.on && !win->editTools.pendingImage && win->AsFixed()) {
        POINT pt{};
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        int hov = EditToolsImageHoverTest(win, pt.x, pt.y);
        if (hov >= 0) {
            if (hov == 0) {
                SetCursorCached(IDC_SIZEALL);
            } else if (hov == 1 || hov == 2) {
                SetCursorCached(IDC_SIZEWE);
            } else if (hov == 3 || hov == 4) {
                SetCursorCached(IDC_SIZENS);
            } else if (hov == 5 || hov == 8) {
                SetCursorCached(IDC_SIZENWSE);
            } else {
                SetCursorCached(IDC_SIZENESW);
            }
            win->DeleteToolTip();
            return TRUE;
        }
    }

    // Arch Tools: crosshair cursor when Arch Tools is ON
    if (gGlobalPrefs->archToolsEnabled && win->archTools.on && win->AsFixed()) {
        // Erase mode: hold 'E' key -> crosshair (red "+" overlay drawn in OnPaintDocument)
        if (GetAsyncKeyState('E') & 0x8000) {
            win->archTools.eraseMode = true;
            SetCursorCached(IDC_CROSS);
            win->DeleteToolTip();
            return TRUE;
        } else {
            win->archTools.eraseMode = false;
        }
        // Draw mode (scale/measure): crosshair cursor
        if (win->archTools.toolMode != 0) {
            SetCursorCached(IDC_CROSS);
            win->DeleteToolTip();
            return TRUE;
        }
        // Arch Tools ON but not in draw mode: let default cursor
        return FALSE;
    }

    // the laser dot replaces every other cursor, and while pointing at the page
    // during a talk a link tooltip popping up is just in the way
    if (SetLaserPointerCursor(win)) {
        win->DeleteToolTip();
        return TRUE;
    }

    switch (win->mouseAction) {
        case MouseAction::Dragging:
            if (win->annotationBeingResized) {
                SetCursorCached(GetCursorForResizeHandle((ResizeHandle)win->resizeHandle));
            } else {
                SetCursor(gCursorDrag);
            }
            return TRUE;
        case MouseAction::Scrolling:
            SetCursorCached(IDC_SIZEALL);
            return TRUE;
        case MouseAction::SelectingText:
            SetCursorCached(IDC_IBEAM);
            return TRUE;
        case MouseAction::Selecting:
            if (win->selection.selectionDragEdge != SelectionDragEdge::None) {
                SetCursorCached(CursorIdForSelectionEdge(win->selection.selectionDragEdge));
                return TRUE;
            }
            break;
        case MouseAction::None: {
            // resize / move cursors over an existing rectangular selection
            if (IsRectangularSelection(win)) {
                Point pt = HwndGetCursorPos(hwnd);
                SelectionDragEdge edge = HitTestRectangularSelection(win, pt.x, pt.y);
                if (edge != SelectionDragEdge::None) {
                    SetCursorCached(CursorIdForSelectionEdge(edge));
                    win->DeleteToolTip();
                    return TRUE;
                }
            }
            return OnSetCursorMouseNone(win, hwnd);
        }
    }
    return win->presentation ? TRUE : FALSE;
}

static float ScaleZoomBy(MainWindow* win, float factor) {
    auto zoomVirt = win->ctrl->GetZoomVirtual(true);
    return factor * zoomVirt;
}

static bool gWheelZoomRelative = true;

// we guess this is part of continous zoom action if WM_MOUSEWHEEL
static bool IsFirstWheelMsg(LARGE_INTEGER& lastTime) {
    auto currTime = TimeGet();
    auto elapsedMs = TimeDiffMs(lastTime, currTime);
    // 150 ms is a heuristic based on looking at logs
    if (elapsedMs < 150.0) {
        // logf("IsFirstWheelMsg: no, elapsed: %.f\n", (float)elapsedMs);
        lastTime = currTime;
        return false;
    }
    // logf("IsFirstWheelMsg: yes, elapsed: %.f\n", (float)elapsedMs);
    lastTime = currTime;
    return true;
}

// this does zooming via mouse wheel (with ctrl or right mouse buttone)
static void ZoomByMouseWheel(MainWindow* win, WPARAM wp) {
    // don't show the context menu when zooming with the right mouse-button down
    win->dragStartPending = false;
    // Stop smooth scroll when zooming — y offsets are no longer meaningful.
    StopSmoothScroll(win);

    short delta = GET_WHEEL_DELTA_WPARAM(wp);
    Point pt = HwndGetCursorPos(win->hwndCanvas);
    float newZoom;
    float factor = 0;
    // when ZoomIncrement is zero/negative, zoom must step through ZoomLevels (issue #5662)
    bool discreteWheelZoom = !gWheelZoomRelative || gGlobalPrefs->zoomIncrement <= 0;
    if (discreteWheelZoom) {
        newZoom = win->ctrl->GetNextZoomStep(delta < 0 ? kZoomMin : kZoomMax);
        bool smartZoom = false; // Note: if true will prioritze selection
        SmartZoom(win, newZoom, &pt, smartZoom);
        return;
    }

    static LARGE_INTEGER lastWheelMsgTime{};
    static int accumDelta = 0;
    static float initialZoomVritual = 0;

    if (IsFirstWheelMsg(lastWheelMsgTime)) {
        initialZoomVritual = win->ctrl->GetZoomVirtual(true);
        accumDelta = 0;
    }

    // special case the value coming from pinch gensture on thinkpad touchpad
    // WHEEL_DELTA is 120, which is too fast, so we slow down zooming
    // 10 is heuristic
    if (delta == WHEEL_DELTA) {
        delta = 10;
    } else if (delta == -WHEEL_DELTA) {
        delta = -10;
    }

    accumDelta += delta;
    // calc zooming factor as centered around 1.f (1 is no change, > 1 is zoom in, < 1 is zoom out)
    // from delta values that are centered around 0
    bool negative = accumDelta < 0;

    factor = (float)std::abs(accumDelta) / 100.F;
    factor = 1.F + factor;
    if (negative) {
        factor = 1.F / factor;
    }
    newZoom = initialZoomVritual * factor;
    bool smartZoom = false; // Note: if true will prioritze selection
    SmartZoom(win, newZoom, &pt, smartZoom);

    // logf("delta: %d, accumDelta: %d, factor: %f, newZoom: %f\n", delta, accumDelta, factor, newZoom);
}

// Where the view is headed vertically. A smooth wheel scroll moves the view on
// a timer and OnVScroll deliberately doesn't hand the pending position to the
// scrollbar (the thumb would run ahead of the view), so GetScrollPos() still
// reads the old value right after WM_VSCROLL returns. Callers that ask "did
// that scroll do anything" have to compare the target instead, or they see no
// movement on every wheel event.
static int WheelScrollPosOrTarget(MainWindow* win) {
    if (gGlobalPrefs->smoothScroll && win->scrollAnimActive) {
        return win->scrollTargetY;
    }
    return GetScrollPos(win->hwndCanvas, SB_VERT);
}

// Fit Content used to turn the mouse wheel into page flipping in every view mode.
// That is right when a whole page is on screen - there is nothing to scroll to -
// but in the continuous modes it silently replaced continuous scrolling with
// discrete page jumps, which is not something the user asked for by picking a
// zoom level. Flip to true to get the old behavior back for comparison; it is a
// plain global (not a setting) so it can also be toggled in the debugger.
bool gFitContentWheelFlipsPageInContinuous = false;

// whether a wheel notch in Fit Content should flip a whole page instead of
// scrolling. Always in the non-continuous modes; in continuous only if asked for
static bool FitContentWheelFlipsPage(DisplayModel* dm) {
    if (!dm || dm->GetZoomVirtual() != kZoomFitContent) {
        return false;
    }
    if (IsContinuous(dm->GetDisplayMode())) {
        return gFitContentWheelFlipsPageInContinuous;
    }
    return true;
}

static LRESULT CanvasOnMouseWheel(MainWindow* win, UINT msg, WPARAM wp, LPARAM lp) {
    // Autoroller: the wheel drives the cut by direction and is CONSUMED here - the view must not
    // move (the band is anchored to the view's x), so no document scroll happens.
    if (win->autoScroll.autorollerMode && win->autoScroll.active) {
        AutorollerWheelDelta(win, (int)(short)HIWORD(wp));
        return 0;
    }
    // Scroll the ToC sidebar, if it's visible and the cursor is in it
    if (win->uiState.tocVisible && HwndIsCursorOverWindow(win->tocTreeView->hwnd) && !gWheelMsgRedirect) {
        // Note: hwndTocTree's window procedure doesn't always handle
        //       WM_MOUSEWHEEL and when it's bubbling up, we'd return
        //       here recursively - prevent that
        gWheelMsgRedirect = true;
        LRESULT res = SendMessageW(win->tocTreeView->hwnd, msg, wp, lp);
        gWheelMsgRedirect = false;
        return res;
    }

    bool wasInMouseWheelScroll = gInMouseWheelScroll;
    gInMouseWheelScroll = true;
    defer {
        gInMouseWheelScroll = wasInMouseWheelScroll;
    };

    // Mouse-wheel on the citation-hover popup (cursor still on the citation
    // link that opened it). Avoids moving the cursor onto the popup itself,
    // which would dismiss the hover.
    //   shift+wheel → scroll popup content (rolls over to prev/next page)
    //   ctrl+wheel  → zoom popup content
    //   plain wheel → falls through to scroll the main document, as if the
    //                 popup weren't there (modifier-less wheel scrolling a
    //                 document shouldn't get hijacked by the hover popup)
    if (win->refHover && win->refHover->hwndPopup && HwndIsVisible(win->refHover->hwndPopup)) {
        bool isCtrl = (LOWORD(wp) & MK_CONTROL) || IsCtrlPressed();
        bool isShift = (LOWORD(wp) & MK_SHIFT) || IsShiftPressed();
        if (isCtrl || isShift) {
            DisplayModel* dmHover = win->AsFixed();
            if (dmHover) {
                Point pt = HwndGetCursorPos(win->hwndCanvas);
                IPageElement* elHover = dmHover->GetElementAtPos(pt, nullptr);
                if (RefHoverIsInternalLink(elHover, dmHover)) {
                    short delta = GET_WHEEL_DELTA_WPARAM(wp);
                    if (isCtrl) {
                        RefHoverWheelZoom(win->refHover, dmHover->GetEngine(), delta);
                    } else {
                        RefHoverWheelScroll(win->refHover, dmHover->GetEngine(), delta);
                    }
                    return 0;
                }
            }
        }
    }

    // ignore wheel events while middle-button drag-scrolling is active
    if (MouseAction::Scrolling == win->mouseAction) {
        return 0;
    }

    DisplayModel* dm = win->AsFixed();

    // Note: not all mouse drivers correctly report the Ctrl key's state
    // isCtrl is also set if this is pinch gestore from touchpad (on thinkpad x1 at least).
    bool isCtrl = (LOWORD(wp) & MK_CONTROL) || IsCtrlPressed();
    bool isAlt = (LOWORD(wp) & MK_ALT) || IsAltPressed();
    bool isRightButton = (LOWORD(wp) & MK_RBUTTON);
    bool isZooming = isCtrl || isRightButton;
    if (isZooming) {
        ZoomByMouseWheel(win, wp);
        return 0;
    }

    bool hScroll = (LOWORD(wp) & MK_SHIFT) || IsShiftPressed();
    // v2 quick view: Shift is the quick-view modifier (held the whole time),
    // not a horizontal-scroll intent — the touchpad's vertical two-finger
    // swipes would arrive with MK_SHIFT and get misrouted to a horizontal
    // scroll that has no room (quick view fits the full page width), i.e.
    // "can't scroll with Shift held". Force vertical while it's on.
    if (dm && dm->viewportCropV2QuickToggled) {
        hScroll = false;
    }
    bool vScroll = !hScroll;
    bool isCont = !IsContinuous(win->ctrl->GetDisplayMode());

    // logf("delta: %d, accumDelta: %d, hscroll: %d, continuous: %d, gDeltaPerLine: %d\n", (int)delta,
    // win->wheelAccumDelta,
    //      (int)hScroll, (int)isCont, gDeltaPerLine);

    // Alt speeds up scrolling but also triggers showing menu
    // this will suppress next menu trigger to avoid accidental triggering of menu
    if (isAlt) {
        gSupressNextAltMenuTrigger = true;
    }

    short delta = GET_WHEEL_DELTA_WPARAM(wp);

    // run next-file-in-folder tip after any vertical wheel handling on this path
    struct VerticalScrollIntentGuard {
        MainWindow* win = nullptr;
        bool down = false;
        bool armed = false;
        ~VerticalScrollIntentGuard() {
            if (armed && win) {
                OnDocumentVerticalScrollIntent(win, down);
            }
        }
    } scrollIntent;
    if (vScroll) {
        scrollIntent.win = win;
        scrollIntent.down = delta < 0;
        scrollIntent.armed = true;
    }

    // fit content: flip page on wheel, regardless of scrollbar state
    if (vScroll && dm && FitContentWheelFlipsPage(dm) && IsSingle(dm->GetDisplayMode())) {
        win->wheelAccumDelta += delta;
        if (win->wheelAccumDelta >= WHEEL_DELTA) {
            win->ctrl->GoToPrevPage();
            win->wheelAccumDelta -= WHEEL_DELTA;
            ReadAloudOnUserViewChanged(win);
        } else if (win->wheelAccumDelta <= -WHEEL_DELTA) {
            win->ctrl->GoToNextPage();
            win->wheelAccumDelta += WHEEL_DELTA;
            ReadAloudOnUserViewChanged(win);
        }
        return 0;
    }

    // Handle page-by-page navigation for non-continuous modes and SinglePage mode
    bool isSinglePageMode =
        gGlobalPrefs->scrollbarInSinglePage && (win->ctrl->GetDisplayMode() == DisplayMode::SinglePage);

    // For SinglePage mode with content requiring scrolling, use continuous scrolling behavior
    if (isSinglePageMode && vScroll) {
        if (dm && dm->NeedVScroll()) {
            // Content is larger than viewport, use continuous scrolling
            // Fall through to the default scrolling behavior below
        } else {
            // Content fits in viewport, use page-by-page navigation
            int pageFlipDelta = WHEEL_DELTA; // One wheel click = one page
            win->wheelAccumDelta += delta;
            if (win->wheelAccumDelta >= pageFlipDelta) {
                win->ctrl->GoToPrevPage();
                win->wheelAccumDelta -= pageFlipDelta;
                ReadAloudOnUserViewChanged(win);
                return 0;
            }
            if (win->wheelAccumDelta <= -pageFlipDelta) {
                win->ctrl->GoToNextPage();
                win->wheelAccumDelta += pageFlipDelta;
                ReadAloudOnUserViewChanged(win);
                return 0;
            }
            return 0;
        }
    }

    // Handle page-by-page navigation for other non-continuous modes (but not SinglePage mode)
    if (vScroll && !isCont && !isSinglePageMode) {
        // in fit content we might show vert scrollbar but we want to flip the whole page on mouse wheel
        bool flipPage = FitContentWheelFlipsPage(dm);
        if (dm && !dm->NeedVScroll()) {
            // if page/pages fully fit in window, flip the whole page
            // logf("  flipping page because !dm->NeedVScroll()\n");
            flipPage = true;
        }
        // fit content/page: one wheel click = one page; otherwise 3 clicks
        int pageFlipDelta = flipPage ? WHEEL_DELTA : WHEEL_DELTA * 3;

        // int scrolLPos = GetScrollPos(win->hwndCanvas, SB_VERT);
        //  Note: pre 3.6 didn't care about horizontallScroll and kZoomFitPage was handled below
        if (flipPage) {
            win->wheelAccumDelta += delta;
            if (win->wheelAccumDelta >= pageFlipDelta) {
                win->ctrl->GoToPrevPage();
                win->wheelAccumDelta -= pageFlipDelta;
                ReadAloudOnUserViewChanged(win);
                return 0;
            }
            if (win->wheelAccumDelta <= -pageFlipDelta) {
                win->ctrl->GoToNextPage();
                win->wheelAccumDelta += pageFlipDelta;
                ReadAloudOnUserViewChanged(win);
                return 0;
            }
            return 0;
        }
    }

    if (gDeltaPerLine == 0) {
        return 0;
    }

    // For SinglePage mode with zoomed content, use continuous scrolling with page transitions
    if (isSinglePageMode && vScroll && dm) {
        if (dm->NeedVScroll()) {
            // Use continuous scrolling that handles page transitions at boundaries
            SCROLLINFO si{};
            si.cbSize = sizeof(si);
            si.fMask = SIF_PAGE;
            GetScrollInfo(win->hwndCanvas, hScroll ? SB_HORZ : SB_VERT, &si);
            int scrollBy = -MulDiv((int)si.nPage, delta * 30, WHEEL_DELTA);
            // on sensitive touchpads delta can be very small
            if (scrollBy == 0) {
                return 0;
            }
            if (hScroll) {
                dm->ScrollXBy(scrollBy);
            } else {
                dm->ScrollYBy(scrollBy, true);
            }
            // ScrollYBy updates the thumb via UpdateScrollbars; also force the
            // thin smart bar to appear for wheel-only reading (#5859).
            if (ScrollbarsUseOverlay()) {
                OverlayScrollbarNotifyScroll(hScroll ? win->overlayScrollH : win->overlayScrollV);
            }
            ReadAloudOnUserViewChanged(win);
            return 0;
        }
    }

    if (gDeltaPerLine < 0 && dm) {
        // scroll by (fraction of a) page
        SCROLLINFO si{};
        si.cbSize = sizeof(si);
        si.fMask = SIF_PAGE;
        GetScrollInfo(win->hwndCanvas, hScroll ? SB_HORZ : SB_VERT, &si);
        int scrollBy = -MulDiv((int)si.nPage, delta, WHEEL_DELTA);
        // on sensitive touchpads delta can be very small
        if (scrollBy == 0) {
            return 0;
        }
        if (hScroll) {
            dm->ScrollXBy(scrollBy);
        } else {
            dm->ScrollYBy(scrollBy, true);
        }
        if (ScrollbarsUseOverlay()) {
            OverlayScrollbarNotifyScroll(hScroll ? win->overlayScrollH : win->overlayScrollV);
        }
        ReadAloudOnUserViewChanged(win);
        return 0;
    }

    // alt while scrolling will scroll by half a page per tick
    // usefull for browsing long files
    if (isAlt) {
        wp = (delta > 0) ? SB_HALF_PAGEUP : SB_HALF_PAGEDOWN;
        SendMessageW(win->hwndCanvas, WM_VSCROLL, wp, 0);
        return 0;
    }

    if (gGlobalPrefs->fastScrollOverScrollbar) {
        // scroll faster if the cursor is over the scroll bar
        if (HwndIsCursorOverWindow(win->hwndCanvas)) {
            Point pt = HwndGetCursorPos(win->hwndCanvas);
            if (pt.x > win->canvasRc.dx) {
                wp = (delta > 0) ? SB_HALF_PAGEUP : SB_HALF_PAGEDOWN;
                SendMessageW(win->hwndCanvas, WM_VSCROLL, wp, 0);
                return 0;
            }
        }
    }

    win->wheelAccumDelta += delta;
    int prevScrollPos = WheelScrollPosOrTarget(win);

    UINT scrollMsg = hScroll ? WM_HSCROLL : WM_VSCROLL;
    bool didScrollByLine = false;
    if (win->wheelAccumDelta < 0) {
        // SB_LINERIGHT == SB_LINEDOWN, but spell out which axis we mean
        WPARAM scrollWp = hScroll ? SB_LINERIGHT : SB_LINEDOWN; // NOLINT(bugprone-branch-clone)
        while (win->wheelAccumDelta <= -gDeltaPerLine) {
            SendMessageW(win->hwndCanvas, scrollMsg, scrollWp, 0);
            win->wheelAccumDelta += gDeltaPerLine;
            // logf("  line down\n");
            didScrollByLine = true;
        }
    } else {
        // SB_LINELEFT == SB_LINEUP, but spell out which axis we mean
        WPARAM scrollWp = hScroll ? SB_LINELEFT : SB_LINEUP; // NOLINT(bugprone-branch-clone)
        while (win->wheelAccumDelta >= gDeltaPerLine) {
            SendMessageW(win->hwndCanvas, scrollMsg, scrollWp, 0);
            win->wheelAccumDelta -= gDeltaPerLine;
            // logf("  line up\n");
            didScrollByLine = true;
        }
    }
    // in non-continuous mode flip page if necessary
    if (!vScroll || !isCont) {
        return 0;
    }
    if (!didScrollByLine) {
        // we haven't reached accumulated delta to scroll by line
        return 0;
    }

    int currScrollPos = WheelScrollPosOrTarget(win);
    bool didScroll = (currScrollPos != prevScrollPos);
    if (didScroll) {
        // we don't flip a page if we did scroll by line
        return 0;
    }
    // logf("  flip page: delta: %d, accumDelta: %d\n", (int)delta, (int)win->wheelAccumDelta);
    if (delta > 0) {
        win->ctrl->GoToPrevPage(true);
    } else {
        win->ctrl->GoToNextPage();
    }
    ReadAloudOnUserViewChanged(win);

    return 0;
}

static LRESULT CanvasOnMouseHWheel(MainWindow* win, UINT msg, WPARAM wp, LPARAM lp) {
    // Scroll the ToC sidebar, if it's visible and the cursor is in it
    if (win->uiState.tocVisible && HwndIsCursorOverWindow(win->tocTreeView->hwnd) && !gWheelMsgRedirect) {
        // Note: hwndTocTree's window procedure doesn't always handle
        //       WM_MOUSEHWHEEL and when it's bubbling up, we'd return
        //       here recursively - prevent that
        gWheelMsgRedirect = true;
        LRESULT res = SendMessageW(win->tocTreeView->hwnd, msg, wp, lp);
        gWheelMsgRedirect = false;
        return res;
    }

    short delta = GET_WHEEL_DELTA_WPARAM(wp);
    win->wheelAccumDelta += delta;

    while (win->wheelAccumDelta >= gDeltaPerLine) {
        SendMessageW(win->hwndCanvas, WM_HSCROLL, SB_LINERIGHT, 0);
        win->wheelAccumDelta -= gDeltaPerLine;
    }
    while (win->wheelAccumDelta <= -gDeltaPerLine) {
        SendMessageW(win->hwndCanvas, WM_HSCROLL, SB_LINELEFT, 0);
        win->wheelAccumDelta += gDeltaPerLine;
    }

    return TRUE;
}

static u32 LowerU64(ULONGLONG v) {
    u32 res = (u32)v;
    return res;
}

__unused static Str GiFlagsToStr(DWORD flags) {
    switch (flags) {
        case 0:
            return StrL("");
        case GF_BEGIN:
            return StrL("GF_BEGIN");
        case GF_INERTIA:
            return StrL("GF_INERTIA");
        case GF_END:
            return StrL("GF_END");
        case GF_INERTIA | GF_END:
            return StrL("GF_INERTIA  | GF_END");
        default:
            break;
    }
    return StrL("unknown");
}

static LRESULT OnGesture(MainWindow* win, UINT msg, WPARAM wp, LPARAM lp) {
    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        return DefWindowProc(win->hwndFrame, msg, wp, lp);
    }

    HGESTUREINFO hgi = (HGESTUREINFO)lp;
    GESTUREINFO gi{};
    gi.cbSize = sizeof(GESTUREINFO);
    TouchState& touchState = win->touchState;

    BOOL ok = GetGestureInfo(hgi, &gi);
    if (!ok) {
        CloseGestureInfoHandle(hgi);
        return 0;
    }

    switch (gi.dwID) {
        case GID_ZOOM: {
            auto curr = (float)LowerU64(gi.ullArguments);
            bool isBegin = gi.dwFlags & GF_BEGIN;
            if (!isBegin) {
                auto prev = touchState.zoomIntermediate;
                float factor = curr / prev;
                Point pt = HwndScreenToClient(win->hwndCanvas, Point(gi.ptsLocation.x, gi.ptsLocation.y));
                float newZoom = ScaleZoomBy(win, factor);
                SmartZoom(win, newZoom, &pt, false);
            }
            touchState.zoomIntermediate = curr;
            break;
        }

        case GID_PAN: {
            // A single finger on the glass is a pan as far as Windows is
            // concerned, whether it moves or not, so a long press and a
            // selection-handle drag both have to be recognized from this
            // stream (issue #538).
            Point cpt = HwndScreenToClient(win->hwndCanvas, Point(gi.ptsLocation.x, gi.ptsLocation.y));
            if (gi.dwFlags & GF_BEGIN) {
                touchState.pressRestPos = gi.ptsLocation;
                touchState.pressRestTime = (DWORD)GetMessageTime();
                touchState.longPressFired = false;
                TouchSelHandle h = HitTestTouchSelHandle(win, cpt.x, cpt.y);
                if (h != TouchSelHandle::None) {
                    // this finger is here to move the selection, not the page
                    logf("touch: gesture grabbed %s handle at %d,%d\n", TouchSelHandleName(h), cpt.x, cpt.y);
                    win->selection.touchSelDragging = h;
                }
            }
            if (win->selection.touchSelDragging != TouchSelHandle::None) {
                if (!(gi.dwFlags & GF_BEGIN)) {
                    DragTouchSelHandle(win, cpt.x, cpt.y);
                }
                if (gi.dwFlags & GF_END) {
                    logf("touch: released %s handle\n", TouchSelHandleName(win->selection.touchSelDragging));
                    win->selection.touchSelDragging = TouchSelHandle::None;
                }
                break;
            }
            if (!(gi.dwFlags & GF_BEGIN)) {
                int slop = DpiScale(win->hwndCanvas, 10);
                int dx = abs((int)gi.ptsLocation.x - (int)touchState.pressRestPos.x);
                int dy = abs((int)gi.ptsLocation.y - (int)touchState.pressRestPos.y);
                DWORD now = (DWORD)GetMessageTime();
                DWORD restMs = now - touchState.pressRestTime;
                if (dx > slop || dy > slop) {
                    // still moving: the hold has to start over from here
                    touchState.pressRestPos = gi.ptsLocation;
                    touchState.pressRestTime = now;
                    restMs = 0;
                }
                if (gi.dwFlags & GF_END) {
                }
                if (!touchState.longPressFired && restMs >= kTouchLongPressMs) {
                    touchState.longPressFired = true;
                    logf("touch: finger at rest for %dms at %d,%d -> long press\n", (int)restMs, cpt.x, cpt.y);
                    if (OnTouchLongPress(win, cpt.x, cpt.y)) {
                        // the page must not scroll out from under the selection
                        touchState.panStarted = false;
                        break;
                    }
                }
            }
            // Flicking left or right changes the page,
            // panning moves the document in the scroll window
            if (gi.dwFlags == GF_BEGIN) {
                touchState.panStarted = true;
                touchState.panPos = gi.ptsLocation;
                touchState.panScrollOrigX = GetScrollPos(win->hwndCanvas, SB_HORZ);
                // logf("OnGesture: GID_PAN, GF_BEGIN, scrollX: %d\n", touchState.panScrollOrigX);
            } else if (touchState.panStarted) {
                int deltaX = touchState.panPos.x - gi.ptsLocation.x;
                int deltaY = touchState.panPos.y - gi.ptsLocation.y;
                touchState.panPos = gi.ptsLocation;

                // on left / right flick, go to next / prev page
                // unless we can pan/scroll the document
                bool isFlickX = (gi.dwFlags & GF_INERTIA) && (abs(deltaX) > abs(deltaY)) && (abs(deltaX) > 26);
                // logf("OnGesture: GID_PAN, flags: %d (%s), dx: %d, dy: %d, isFlick: %d\n", gi.dwFlags,
                // GiFlagsToStr(gi.dwFlags), deltaX, deltaY, (int)isFlickX);
                bool flipPage = false;
                if (!dm->NeedHScroll()) {
                    // if the page is fully visible
                    flipPage = true;
                    // logf("flipPage because !dm->NeedHScroll()");
                }
                if (deltaX > 0 && !dm->CanScrollRight()) {
                    flipPage = true;
                    // logf("flipPage because deltaX > 0 && !dm->CanScrollRight()");
                }
                if (deltaX < 0 && !dm->CanScrollLeft()) {
                    flipPage = true;
                    // logf("flipPage because deltaX < 0 && !dm->CanScrollLeft()");
                }

                if (isFlickX && flipPage) {
                    // deltaX < 0: finger moved left (content follows) → leftward spatial nav
                    // In manga (R2L) mode, left advances (issue #3964)
                    if (deltaX < 0) {
                        bool goNext = dm->GetDisplayR2L();
                        dm->GoToPageHorizontal(false);
                        // TODO: scroll to show the right-hand part
                        int x = dm->canvasSize.dx - dm->viewPort.dx;
                        // logf("x: %d\n");
                        dm->ScrollXTo(x);
                        OnDocumentVerticalScrollIntent(win, goNext);
                    } else if (deltaX > 0) {
                        bool goNext = !dm->GetDisplayR2L();
                        dm->GoToPageHorizontal(true);
                        dm->ScrollXTo(0);
                        OnDocumentVerticalScrollIntent(win, goNext);
                    }
                    ReadAloudOnUserViewChanged(win);
                    // When we switch pages prevent further pan movement
                    // caused by the inertia
                    touchState.panStarted = false;
                } else {
                    // pan / scroll
                    bool canScrollRightBefore = dm->CanScrollRight();
                    bool canScrollLeftBefore = dm->CanScrollLeft();
                    win->MoveDocBy(deltaX, deltaY);

                    // if pan to the rigth edge, we want to "sticK" to it
                    // and only flip page on the next flick motion
                    bool stopPanning = false;
                    if (canScrollRightBefore != dm->CanScrollRight()) {
                        stopPanning = true;
                        // logf("stopPanning because canScrollRightBefore != dm->CanScrollRight()\n");
                    }
                    if (canScrollLeftBefore != dm->CanScrollLeft()) {
                        stopPanning = true;
                        // logf("stopPanning because canScrollLeftBefore != dm->CanScrollLeft()\n");
                    }
                    if (stopPanning) {
                        touchState.panStarted = false;
                    }
                }
            }
            break;
        }

        case GID_ROTATE:
            // Rotate the PDF 90 degrees in one direction
            if (gi.dwFlags == GF_END && dm) {
                // This is in radians
                double rads = GID_ROTATE_ANGLE_FROM_ARGUMENT(LowerU64(gi.ullArguments));
                // The angle from the rotate is the opposite of the Sumatra rotate, thus the negative
                double degrees = -rads * 180 / M_PI;

                // Playing with the app, I found that I often didn't go quit a full 90 or 180
                // degrees. Allowing rotate without a full finger rotate seemed more natural.
                if (degrees < -120 || degrees > 120) {
                    dm->RotateBy(180);
                } else if (degrees < -45) {
                    dm->RotateBy(-90);
                } else if (degrees > 45) {
                    dm->RotateBy(90);
                }
            }
            break;

        case GID_TWOFINGERTAP:
            // Two-finger tap toggles fullscreen mode
            ToggleFullScreen(win);
            break;

        case GID_PRESSANDTAP:
            // Toggle between Fit Page, Fit Width and Fit Content (same as 'z')
            if (gi.dwFlags == GF_BEGIN) {
                win->ToggleZoom();
            }
            break;

        default:
            // A gesture was not recognized
            break;
    }

    CloseGestureInfoHandle(hgi);
    return 0;
}

// WM_POINTER message support for pen/stylus input
#ifndef WM_POINTERDOWN
#define WM_POINTERDOWN 0x0246
#define WM_POINTERUP 0x0247
#define WM_POINTERUPDATE 0x0245
#endif

// POINTER_INPUT_TYPE values
#define SUMATRA_PT_TOUCH 2
#define SUMATRA_PT_PEN 3

// pointer message flags (in HIWORD of wParam)
#define SUMATRA_POINTER_MESSAGE_FLAG_INCONTACT 0x0004
#define SUMATRA_POINTER_MESSAGE_FLAG_FIRSTBUTTON 0x0010

// dynamically loaded pointer API (Windows 8+)
typedef BOOL(WINAPI* Sig_GetPointerType)(UINT32 pointerId, DWORD* pointerType);
static Sig_GetPointerType DynGetPointerType = nullptr;
static bool triedLoadPointerApi = false;

static void EnsurePointerApiLoaded() {
    if (triedLoadPointerApi) {
        return;
    }
    triedLoadPointerApi = true;
    HMODULE h = GetModuleHandleW(L"user32.dll");
    if (h) {
        DynGetPointerType = (Sig_GetPointerType)GetProcAddress(h, "GetPointerType");
    }
}

// A finger's contact, watched through WM_POINTER* purely to time it. Whether
// the contact later turns into a pan gesture or into a synthesized click, the
// hold is recognized here (issue #538).
static void OnTouchPointer(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Point pt = HwndScreenToClient(hwnd, Point(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
    DWORD now = (DWORD)GetTickCount64();
    win->selection.touchLastActivityTime = now;
    if (msg == WM_POINTERDOWN) {
        win->selection.touchDownPos = pt;
        win->selection.touchDownTime = now;
        win->selection.touchPointerId = LOWORD(wp);
        win->selection.touchLongPressDone = false;
        logf("touch: pointer down at %d,%d\n", pt.x, pt.y);
        SetTimer(hwnd, kTouchLongPressTimerID, kTouchLongPressMs, nullptr);
        return;
    }
    if ((int)LOWORD(wp) != win->selection.touchPointerId) {
        // a second finger: that's a gesture, not a press
        KillTimer(hwnd, kTouchLongPressTimerID);
        return;
    }
    if (msg == WM_POINTERUPDATE) {
        if (win->selection.touchLongPressDone) {
            if (win->selection.touchSelDragging != TouchSelHandle::None) {
                DragTouchSelHandle(win, pt.x, pt.y);
            }
            return;
        }
        int slop = DpiScale(hwnd, 10);
        if (abs(pt.x - win->selection.touchDownPos.x) > slop || abs(pt.y - win->selection.touchDownPos.y) > slop) {
            // moved: this is a pan, not a press
            KillTimer(hwnd, kTouchLongPressTimerID);
        }
        return;
    }
    if (msg == WM_POINTERUP) {
        logf("touch: pointer up at %d,%d after %dms, longPressDone=%d\n", pt.x, pt.y,
             (int)(now - win->selection.touchDownTime), (int)win->selection.touchLongPressDone);
        KillTimer(hwnd, kTouchLongPressTimerID);
        if (win->selection.touchSelDragging != TouchSelHandle::None) {
            logf("touch: released %s handle\n", TouchSelHandleName(win->selection.touchSelDragging));
            win->selection.touchSelDragging = TouchSelHandle::None;
        }
        win->selection.touchPointerId = -1;
    }
}

// handle WM_POINTER* messages for pen input by translating to mouse handlers
// pen input on Windows 8+ generates WM_POINTER* instead of WM_LBUTTON*
// and gesture configuration can prevent automatic promotion to mouse messages
static bool OnPointerMessage(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    EnsurePointerApiLoaded();
    if (!DynGetPointerType) {
        return false;
    }

    UINT32 pointerId = LOWORD(wp);
    DWORD pointerType = 0;
    if (!DynGetPointerType(pointerId, &pointerType)) {
        return false;
    }
    if (pointerType == SUMATRA_PT_TOUCH) {
        // Watch the raw contact but don't consume it: gestures (panning,
        // zooming) still have to come out of DefWindowProc. This is the only
        // place a finger's true timing shows up -- the gesture engine reports a
        // hold as a pan, and if it doesn't claim the contact at all the mouse
        // messages arrive as a single down+up pair at lift, both stamped with
        // the same time (issue #538).
        OnTouchPointer(win, hwnd, msg, wp, lp);
        return false;
    }
    // only handle pen input; let mouse and touch go through normal paths
    if (pointerType != SUMATRA_PT_PEN) {
        return false;
    }

    // WM_POINTER* lp contains screen coordinates
    Point pt = HwndScreenToClient(hwnd, Point(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
    int x = pt.x;
    int y = pt.y;

    // pointer message flags are in HIWORD(wParam)
    WORD flags = HIWORD(wp);
    WPARAM mouseWp = 0;

    if (msg == WM_POINTERDOWN) {
        mouseWp = MK_LBUTTON;
        OnMouseLeftButtonDown(win, x, y, mouseWp);
        return true;
    }
    if (msg == WM_POINTERUPDATE) {
        bool inContact = (flags & SUMATRA_POINTER_MESSAGE_FLAG_INCONTACT) != 0;
        if (inContact) {
            mouseWp = MK_LBUTTON;
        }
        OnMouseMove(win, x, y, mouseWp);
        return true;
    }
    if (msg == WM_POINTERUP) {
        OnMouseLeftButtonUp(win, x, y, mouseWp);
        return true;
    }
    return false;
}

static LRESULT WndProcCanvasFixedPageUI(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // DbgLogMsg("canvas:", hwnd, msg, wp, lp);

    if (!IsMainWindowValid(win)) {
        bool hwndValid = IsWindow(hwnd);
        logf("WndProcCanvasFixedPageUI: MainWindow win: 0x%p is no longer valid, msg: %d, hwnd valid: %d\n", win,
             (int)msg, (int)hwndValid);
        ReportIfFast(true);
        return 0;
    }

    int x = GET_X_LPARAM(lp);
    int y = GET_Y_LPARAM(lp);
    switch (msg) {
        case WM_PAINT:
            if (gRedrawLog) {
                RECT urc;
                GetUpdateRect(hwnd, &urc, FALSE);
                logf("redraw: WM_PAINT hwnd=0x%p (canvas-fixed) rc=(%d,%d,%d,%d)\n", hwnd, urc.left, urc.top, urc.right,
                     urc.bottom);
            }
            OnPaintDocument(win);
            return 0;

        case WM_MOUSEMOVE:
            OnMouseMove(win, x, y, wp);
            return 0;

        case WM_MOUSELEAVE:
            RefHoverOnCanvasMouseLeave(win->refHover, win->hwndCanvas, gGlobalPrefs->citationHoverDelay);
            return 0;

        case WM_LBUTTONDOWN:
            OnMouseLeftButtonDown(win, x, y, wp);
            return 0;

        case WM_LBUTTONUP:
            OnMouseLeftButtonUp(win, x, y, wp);
            return 0;

        case WM_LBUTTONDBLCLK:
            OnMouseLeftButtonDblClk(win, x, y, wp);
            return 0;

        case WM_MBUTTONDOWN:
            // drive auto-scroll from a high-frequency timer (with fractional-pixel
            // accumulation in the handler) so it's smooth, not choppy (issue #2693)
            // TODO: Create window that shows location of initial click for reference
            ToggleAutoScroll(win, x, y);
            return 0;

        case WM_MBUTTONUP:
            OnMouseMiddleButtonUp(win, wp);
            return 0;

        case WM_RBUTTONDOWN:
            OnMouseRightButtonDown(win, x, y);
            return 0;

        case WM_RBUTTONUP:
            OnMouseRightButtonUp(win, x, y, wp);
            return 0;

        case WM_RBUTTONDBLCLK:
            OnMouseRightButtonDblClick(win, x, y, wp);
            return 0;

        case WM_VSCROLL:
            OnVScroll(win, wp);
            return 0;

        case WM_HSCROLL:
            OnHScroll(win, wp);
            return 0;

        case WM_MOUSEWHEEL:
            return CanvasOnMouseWheel(win, msg, wp, lp);

        case WM_MOUSEHWHEEL:
            return CanvasOnMouseHWheel(win, msg, wp, lp);

        case WM_SETCURSOR:
            if (OnSetCursor(win, hwnd)) {
                return TRUE;
            }
            return DefWindowProc(hwnd, msg, wp, lp);

        case WM_CONTEXTMENU: {
            bool fromKeyboard = (x == -1 || y == -1);
            if (fromKeyboard) {
                // if invoked with a keyboard (shift-F10) use current mouse position
                Point pt = HwndGetCursorPos(hwnd);
                x = pt.x;
                y = pt.y;
            } else {
                // lParam is in screen coordinates for a real context-menu click
                Point pt = HwndScreenToClient(hwnd, Point(x, y));
                x = pt.x;
                y = pt.y;
            }
            // super defensive
            x = std::max(x, 0);
            y = std::max(y, 0);
            // Windows turns a held finger into a context menu of its own, which
            // arrives after we've already selected the word. Swallow that one
            // menu -- and only that one, so a later right-click still opens it
            // (issue #538).
            if (!fromKeyboard && win->selection.touchSuppressContextMenu) {
                win->selection.touchSuppressContextMenu = false;
                logf("touch: swallowing the context menu that followed the long press\n");
                return 0;
            }
            // A long press with a finger arrives as WM_CONTEXTMENU. Over text
            // that means "select this word" the way a phone browser does, so
            // the menu is suppressed there; everywhere else it still opens
            // (issue #538).
            // On a device where a hold does arrive as WM_CONTEXTMENU (a pen,
            // or touch with panning off) treat it as a long press too; the
            // gesture path above has usually handled it already.
            if (!fromKeyboard && (win->selection.lastInputWasTouch || IsMouseMessageFromTouch()) &&
                OnTouchLongPress(win, x, y)) {
                return 0;
            }
            OnWindowContextMenu(win, x, y);
            return 0;
        }

        case WM_GESTURE:
            return OnGesture(win, msg, wp, lp);

        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP:
            if (OnPointerMessage(win, hwnd, msg, wp, lp)) {
                return 0;
            }
            return DefWindowProc(hwnd, msg, wp, lp);

        case WM_NCPAINT:
            // Do not call ShowScrollBar here. Visibility is owned by
            // UpdateScrollbars; ShowScrollBar mid-NCPAINT re-enters uxtheme /
            // comctl32 while the themed native scrollbar is already painting
            // and can AV (null + 8) under dark themes (crash 8c1831c15000001).
            // Overlay/hidden modes strip WS_*SCROLL in WM_NCCALCSIZE instead.
            goto def;
        default:
            break;
    }
def:
    return DefWindowProc(hwnd, msg, wp, lp);
}

///// methods needed for ChmUI canvases (should be subclassed by HtmlHwnd) /////

static LRESULT WndProcCanvasChmUI(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SETCURSOR:
            win->DeleteToolTip();
            return DefWindowProc(hwnd, msg, wp, lp);

        default:
            return DefWindowProc(hwnd, msg, wp, lp);
    }
}

///// methods needed for FixedPageUI canvases with loading error /////

// "Error loading <name>" with the file name in bold, centered in r. The
// translation decides where the name sits in the sentence, so split its format
// string around the %s instead of assuming the name comes last. Falls back to
// one plain run for RTL, where laying runs out left to right would be wrong.
static void DrawLoadErrorLine(HDC hdc, Rect r, Str name, HFONT font) {
    Str tmpl = _TRA("Error loading %s");
    int at = str::IndexOf(tmpl, StrL("%s"));
    if (at < 0 || IsUIRtl()) {
        HdcDrawCenteredText(hdc, r, fmt(tmpl.s, name), IsUIRtl());
        return;
    }
    Str prefix = Str(tmpl.s, at);
    Str suffix = Str(tmpl.s + at + 2, tmpl.len - at - 2);

    LOGFONTW lf{};
    GetObjectW(font, sizeof(lf), &lf);
    lf.lfWeight = FW_BOLD;
    ScopedGdiObj<HFONT> boldFont(CreateFontIndirectW(&lf));

    Size szName = HdcMeasureText(hdc, name, boldFont);
    int dxPrefix = len(prefix) > 0 ? HdcMeasureText(hdc, prefix, font).dx : 0;
    int dxSuffix = len(suffix) > 0 ? HdcMeasureText(hdc, suffix, font).dx : 0;
    int x = r.x + ((r.dx - (dxPrefix + szName.dx + dxSuffix)) / 2);
    int y = r.y + ((r.dy - szName.dy) / 2);

    uint format = DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP;
    int prevMode = SetBkMode(hdc, TRANSPARENT);
    if (len(prefix) > 0) {
        HdcDrawText(hdc, prefix, Point{x, y}, format, font);
        x += dxPrefix;
    }
    HdcDrawText(hdc, name, Point{x, y}, format, boldFont);
    x += szName.dx;
    if (len(suffix) > 0) {
        HdcDrawText(hdc, suffix, Point{x, y}, format, font);
    }
    if (prevMode != 0) {
        SetBkMode(hdc, prevMode);
    }
}

// a red that stays readable on both a light and a dark canvas background
static COLORREF LoadErrorTextColor() {
    DsAccents ac = DsAccentsGet();
    if (IsLightColor(ThemeMainWindowBackgroundColor())) {
        return ac.accentRed;
    }
    return ac.accentErrorSoft;
}

static void OnPaintDocumentStatus(MainWindow* win) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(win->hwndCanvas, &ps);

    HFONT fontRightTxt = HdcCreateSimpleFont(hdc, "MS Shell Dlg", 14);
    HGDIOBJ hPrevFont = SelectObject(hdc, fontRightTxt);
    auto bgCol = ThemeMainWindowBackgroundColor();
    AutoDeleteBrush bgBrush = CreateSolidBrush(bgCol);
    HdcFillRect(hdc, ToRect(ps.rcPaint), bgBrush);
    auto* tab = win->CurrentTab();
    Str filePath = tab->filePath;
    if (filePath) {
        TempStr msg;
        if (tab->loadState == WindowTab::LoadState::Loading || tab->loadState == WindowTab::LoadState::LoadedPending) {
            Rect rc = HwndClientRect(win->hwndCanvas);
            COLORREF bgCol2 = ThemeMainWindowBackgroundColor();
            bool lightBg = IsLightColor(bgCol2);
            u8 bgR = GetRValue(bgCol2), bgG = GetGValue(bgCol2), bgB = GetBValue(bgCol2);
            auto blend = [bgR, bgG, bgB](u8 fr, u8 fg2, u8 fb, double inten) -> COLORREF {
                u8 r = (u8)(bgR + (int)(((int)fr - (int)bgR) * inten));
                u8 g = (u8)(bgG + (int)(((int)fg2 - (int)bgG) * inten));
                u8 b = (u8)(bgB + (int)(((int)fb - (int)bgB) * inten));
                return RGB(r, g, b);
            };
            u8 inkR = lightBg ? 0x1F : 0xF5, inkG = lightBg ? 0x29 : 0xF5, inkB = lightBg ? 0x37 : 0xF0;
            double t = (double)(GetTickCount64() % 100000) / 1000.0;
            int cx = rc.x + rc.dx / 2;
            int cy = rc.y + rc.dy / 2;
            // 5 dots in a row, white-intensity wave travelling left->right (logo row)
            int dia = 16, gap = 14;
            int rowW = 5 * dia + 4 * gap;
            int x0 = cx - rowW / 2;
            int dotsY = cy - 26;
            HBRUSH oldBrush;
            for (int i = 0; i < 5; i++) {
                double phase = t * 2.6 - i * 0.9;
                double s = (sin(phase) + 1.0) * 0.5;
                double inten = 0.16 + 0.84 * s;
                HBRUSH b = CreateSolidBrush(blend(inkR, inkG, inkB, inten));
                oldBrush = (HBRUSH)SelectObject(hdc, b);
                Ellipse(hdc, x0 + i * (dia + gap), dotsY, x0 + i * (dia + gap) + dia, dotsY + dia);
                SelectObject(hdc, oldBrush);
                DeleteObject(b);
            }
            // gray track bar (100%) overlaid by white bar growing with progress
            int trackW = 240, barH = 6, barRadius = 3;
            int bx = cx - trackW / 2, by = cy + 30;
            u8 trackR = lightBg ? 0xD4 : 0x2A, trackG = lightBg ? 0xD4 : 0x2A, trackB = lightBg ? 0xD8 : 0x2E;
            HBRUSH track = CreateSolidBrush(RGB(trackR, trackG, trackB));
            oldBrush = (HBRUSH)SelectObject(hdc, track);
            HPEN nullP = CreatePen(PS_NULL, 0, 0);
            HGDIOBJ oldPen = SelectObject(hdc, nullP);
            RoundRect(hdc, bx, by, bx + trackW, by + barH, barRadius, barRadius);
            SelectObject(hdc, oldPen);
            DeleteObject(nullP);
            SelectObject(hdc, oldBrush);
            DeleteObject(track);
            float actual = tab->loadProgress;
            float elapsed = tab->loadStartedAt != 0 ? (float)(GetTickCount64() - tab->loadStartedAt) / 1000.f : 0.f;
            float creep = 0.06f + 0.74f * (1.f - expf(-elapsed / 1.8f));
            float p;
            if (tab->loadCopyBytesCopied >= 0 && tab->loadCopyBytesTotal > 0) {
                p = (float)tab->loadCopyBytesCopied / (float)tab->loadCopyBytesTotal;
            } else if (actual >= 0.85f) {
                p = actual;
            } else {
                p = std::min(std::max(actual, creep), 0.80f);
            }
            p = std::max(0.f, std::min(p, 1.f));
            int fillW = (int)(trackW * p);
            if (fillW > 2) {
                HBRUSH fill = CreateSolidBrush(RGB(inkR, inkG, inkB));
                oldBrush = (HBRUSH)SelectObject(hdc, fill);
                HPEN nullP2 = CreatePen(PS_NULL, 0, 0);
                HGDIOBJ oldPen2 = SelectObject(hdc, nullP2);
                RoundRect(hdc, bx, by, bx + fillW, by + barH, barRadius, barRadius);
                SelectObject(hdc, oldPen2);
                DeleteObject(nullP2);
                SelectObject(hdc, oldBrush);
                DeleteObject(fill);
            }
        } else {
            // red, with the file name in bold and the reason (file gone, no
            // permission, locked by another program) on a second line: a bare
            // "Error loading foo.pdf" left the user with nothing to act on
            SetTextColor(hdc, LoadErrorTextColor());
            TempStr name = path::GetBaseNameTemp(filePath);
            Rect rc = HwndClientRect(win->hwndCanvas);
            Str reason = tab->loadErrorReason;
            Rect top = rc;
            if (len(reason) > 0) {
                int lineDy = HwndMeasureText(win->hwndCanvas, name, fontRightTxt).dy;
                top.dy -= lineDy;
                Rect bottom = rc;
                bottom.y += lineDy;
                bottom.dy -= lineDy;
                HdcDrawCenteredText(hdc, bottom, reason, IsUIRtl());
            }
            DrawLoadErrorLine(hdc, top, name, fontRightTxt);
        }
    }
    SelectObject(hdc, hPrevFont);
    DrawCanvasKeyboardFocusIfNeeded(win, hdc);

    EndPaint(win->hwndCanvas, &ps);
}

static LRESULT WndProcCanvasLoadError(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT:
            if (gRedrawLog) {
                logf("redraw: WM_PAINT hwnd=0x%p (canvas-error)\n", hwnd);
            }
            OnPaintDocumentStatus(win);
            return 0;

        case WM_SETCURSOR:
            win->DeleteToolTip();
            return DefWindowProc(hwnd, msg, wp, lp);

        default:
            return DefWindowProc(hwnd, msg, wp, lp);
    }
}

///// methods needed for all types of canvas /////

struct RepaintTaskData {
    MainWindow* win = nullptr;
    int delayInMs = 0;
};

static void RepaintTask(RepaintTaskData* d) {
    AutoDelete delData(d);

    auto* win = d->win;
    if (!IsMainWindowValid(win)) {
        return;
    }
    if (!d->delayInMs) {
        WndProcCanvas(win->hwndCanvas, WM_TIMER, REPAINT_TIMER_ID, 0);
    } else if (!win->delayedRepaintTimer) {
        win->delayedRepaintTimer = SetTimer(win->hwndCanvas, REPAINT_TIMER_ID, (uint)d->delayInMs, nullptr);
    }
}

void ScheduleRepaint(MainWindow* win, int delayInMs) {
    if (gRedrawLog) {
        logf("redraw: ScheduleRepaint delayMs=%d canvas=0x%p\n", delayInMs, win->hwndCanvas);
    }
    auto* data = new RepaintTaskData;
    data->win = win;
    data->delayInMs = delayInMs;
    auto fn = MkFunc0<RepaintTaskData>(RepaintTask, data);
    // even though RepaintAsync is mostly called from the UI thread,
    // we depend on the repaint message to happen asynchronously
    uitask::Post(fn, nullptr);
}

static void OnTimer(MainWindow* win, HWND hwnd, WPARAM timerId) {
    Point pt;

    if (!IsMainWindowValid(win) || win->isBeingClosed) {
        return;
    }

    switch (timerId) {
        case REPAINT_TIMER_ID:
            win->delayedRepaintTimer = 0;
            KillTimer(hwnd, REPAINT_TIMER_ID);
            // Only the canvas needs a document repaint (scroll, page render,
            // selection, etc.). RedrawAllIncludingNonClient() repaints the
            // entire frame and all children, so the toolbar "Page:" label and
            // page-number edit flash on every scroll even when the page is
            // unchanged (very visible with tall comic pages).
            HwndInvalidate(hwnd);
            break;

        case kTouchLongPressTimerID: {
            KillTimer(hwnd, kTouchLongPressTimerID);
            Point dp = win->selection.touchDownPos;
            logf("touch: long press timer fired at %d,%d, mouseAction=%d\n", dp.x, dp.y, (int)win->mouseAction);
            win->selection.touchLongPressDone = true;
            if (OnTouchLongPress(win, dp.x, dp.y)) {
                // The press selects the word and stops there. Carrying straight
                // on into a drag looks like a good idea but the finger is never
                // quite still, so the selection creeps into the lines below
                // before it is even lifted; extending is what the handles are
                // for (issue #538).
                // Windows will raise its own press-and-hold menu next
                win->selection.touchSuppressContextMenu = true;
            }
            break;
        }

        case SMOOTHSCROLL_TIMER_ID:
            if (MouseAction::Selecting == win->mouseAction || MouseAction::SelectingText == win->mouseAction) {
                pt = HwndGetCursorPos(win->hwndCanvas);
                if (NeedsSelectionEdgeAutoscroll(win, pt.x, pt.y)) {
                    OnMouseMove(win, pt.x, pt.y, MK_CONTROL);
                }
            } else {
                KillTimer(hwnd, SMOOTHSCROLL_TIMER_ID);
            }
            break;

        case kAutoScrollTimerID:
            AutoScrollMiddleClickTick(win, hwnd);
            break;

        case kContinuousAutoScrollTimerID:
            // Merged timer: route to the appropriate handler based on active mode.
            // Study mode takes precedence (mutually exclusive with autoscroll/autoroller).
            if (win->flashcard.studyMode) {
                FlashcardStudyTick(win, hwnd);
            } else if (win->autoScroll.autorollerMode) {
                AutorollerContinuousTick(win, hwnd);
            } else {
                AutoScrollContinuousTick(win, hwnd);
            }
            break;

        case kHideCursorTimerID:
            // logf("got kHideCursorTimerID\n");
            KillTimer(hwnd, kHideCursorTimerID);
            // a laser pointer that disappears when you stop moving it would be
            // useless, so it opts out of the presentation-mode cursor hiding
            if (win->InPresentation() && !IsLaserPointerActive()) {
                // logf("hiding cursor because win->presentations\n");
                SetCursor((HCURSOR) nullptr);
            }
            break;

        case kRefHoverTimerID:
        case kRefHoverHideTimerID:
            RefHoverOnCanvasTimer(win->refHover, hwnd, win->AsFixed(), timerId);
            break;

        case kLinkFollowTimerID:
            // scrolling settled: re-number the links that are on screen now
            KillTimer(hwnd, kLinkFollowTimerID);
            KeyboardLinkFollowingRecompute(win);
            ScheduleRepaint(win, 0);
            break;

        case kTextSelectCaretTimerID:
            SelectTextWithKeyboardBlinkCaret(win);
            break;

        case kSelectionToolbarShowTimerID:
            // the selection settled: pop up the floating selection toolbar
            SelectionToolbarOnShowTimer(win);
            break;

        case HIDE_FWDSRCHMARK_TIMER_ID:
            win->fwdSearchMark.hideStep++;
            if (1 == win->fwdSearchMark.hideStep) {
                SetTimer(hwnd, HIDE_FWDSRCHMARK_TIMER_ID, HIDE_FWDSRCHMARK_DECAYINTERVAL_IN_MS, nullptr);
            } else if (win->fwdSearchMark.hideStep >= HIDE_FWDSRCHMARK_STEPS) {
                KillTimer(hwnd, HIDE_FWDSRCHMARK_TIMER_ID);
                win->fwdSearchMark.show = false;
                ScheduleRepaint(win, 0);
            } else {
                ScheduleRepaint(win, 0);
            }
            break;

        case READ_ALOUD_HIGHLIGHT_TIMER_ID:
            if (GetReadAloudSourceTab()) {
                TtsProcessEvents();
                ReadAloudUpdateAutoScroll(win);
                ReadAloudPlaybackBarUpdateSession(GetReadAloudSourceTab());
                HwndInvalidate(hwnd);
            } else {
                ReadAloudHighlightTimerStop(win);
            }
            break;

        case AUTO_RELOAD_TIMER_ID: {
            KillTimer(hwnd, AUTO_RELOAD_TIMER_ID);
            auto* tab = win->CurrentTab();
            if (tab && tab->reloadOnFocus) {
                if (tab->ignoreNextAutoReload) {
                    // consume the save-triggered watcher event; do not leave
                    // reloadOnFocus set or a later tab focus would reload
                    tab->ignoreNextAutoReload = false;
                    tab->reloadOnFocus = false;
                } else if (AutoReloadFileStillChanging(tab)) {
                    // a writer (LaTeX etc.) is still producing the file: reloading
                    // now shows a half-written document ("cannot find startxref",
                    // "document has no pages") and costs a second reload once the
                    // write finishes. Wait for it to go quiet instead.
                    SetTimer(hwnd, AUTO_RELOAD_TIMER_ID, AUTO_RELOAD_DELAY_IN_MS, nullptr);
                } else {
                    // timer-driven: never ask for a password here (#3493)
                    ReloadDocument(win, true, false);
                }
            }
            break;
        }

        case kSmoothScrollTimerID: {
            DisplayModel* dm = win->AsFixed();
            // Window/tab may have changed while the timer was running.
            if (!dm || !win->scrollAnimActive) {
                StopSmoothScroll(win);
                break;
            }

            // Real dt so motion is smooth even when timer delivery jitters.
            double dtMs = TimeSinceInMs(win->scrollAnimLastTime);
            win->scrollAnimLastTime = TimeGet();
            // Clamp: first tick / resume after stall should not jump a full page.
            if (dtMs < 0.5) {
                dtMs = 0.5;
            } else if (dtMs > 32.0) {
                dtMs = 32.0;
            }
            double dt = dtMs / 1000.0;

            int target = win->scrollTargetY;
            // Keep anim state in sync if something else moved the view.
            int viewY = dm->yOffset();
            if (fabs(win->scrollAnimY - (double)viewY) > 1.5) {
                win->scrollAnimY = (double)viewY;
            }

            double remaining = (double)target - win->scrollAnimY;
            if (fabs(remaining) < kSmoothScrollSnapPx) {
                if (viewY != target) {
                    dm->ScrollYTo(target);
                }
                ReadAloudOnUserViewChanged(win);
                StopSmoothScroll(win);
                break;
            }

            // Exponential approach: pos += (target-pos) * (1 - e^(-k*dt))
            double a = 1.0 - exp(-kSmoothScrollRate * dt);
            a = std::min(a, 1.0);
            win->scrollAnimY += remaining * a;

            int y = (int)lround(win->scrollAnimY);
            if (y == win->scrollAnimLastAppliedY) {
                // Integer position didn't change since last tick - skip expensive ScrollYTo+repaint
                // but keep accumulating scrollAnimY for smooth eventual arrival
                break;
            }
            win->scrollAnimLastAppliedY = y;

            if (y != viewY) {
                dm->ScrollYTo(y);
                // If ScrollYTo clamped (document edge), stop chasing an
                // unreachable target.
                int after = dm->yOffset();
                if (after != y) {
                    win->scrollAnimY = (double)after;
                    win->scrollTargetY = after;
                    ReadAloudOnUserViewChanged(win);
                    StopSmoothScroll(win);
                    break;
                }
            }
            // Defer ReadAloud until the animation settles — calling it every
            // tick is work that competes with paint and adds hitchiness.
            break;
        }
        default:
            break;
    }
}

static void GetDropFilesResolved(HDROP hDrop, bool dragFinish, StrVec& files) {
    int nFiles = DragQueryFile(hDrop, DRAGQUERY_NUMFILES, nullptr, 0);
    WCHAR pathW[MAX_PATH]{};
    for (int i = 0; i < nFiles; i++) {
        DragQueryFile(hDrop, i, pathW, dimof(pathW));
        Str path = ToUtf8Temp(pathW);
        if (str::EndsWithI(path, StrL(".lnk"))) {
            TempStr resolved = ResolveLnkTemp(path);
            if (resolved) {
                path = resolved;
            }
        }
        files.Append(path);
    }
    if (dragFinish) {
        DragFinish(hDrop);
    }
}

static void OnDropFiles(MainWindow* win, HDROP hDrop, bool dragFinish) {
    StrVec files;
    bool isShift = IsShiftPressed();

    GetDropFilesResolved(hDrop, dragFinish, files);
    if (isShift && !win) {
        win = CreateAndShowMainWindow(nullptr);
    }
    StartLoadDocuments(files, win);
}

// returns true if url looks like it could be an image URL
static bool IsImageUrl(Str url) {
    // strip query string / fragment for extension check
    int qIdx = str::IndexOfChar(url, '?');
    int hIdx = str::IndexOfChar(url, '#');
    int n = url.len;
    if (qIdx >= 0 && qIdx < n) {
        n = qIdx;
    }
    if (hIdx >= 0 && hIdx < n) {
        n = hIdx;
    }
    // check for common image extensions
    Str exts[] = {".png",  ".jpg",  ".jpeg", ".gif", ".bmp", ".tiff", ".tif",
                  ".webp", ".avif", ".heic", ".jxr", ".jp2", ".tga"};
    for (Str ext : exts) {
        if (n >= ext.len) {
            Str ending(url.s + n - ext.len, ext.len);
            if (str::EqI(ending, ext)) {
                return true;
            }
        }
    }
    return false;
}

// Get the user's Downloads folder path
static TempStr GetDownloadsDirTemp() {
    WCHAR* pathW = nullptr;
    HRESULT hr = SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &pathW);
    if (FAILED(hr) || !pathW) {
        CoTaskMemFree(pathW);
        return {};
    }
    TempStr res = ToUtf8Temp(pathW);
    CoTaskMemFree(pathW);
    return res;
}

static void AdvanceUrlPathUntilSuffix(Str& p, Str& lastSlash) {
    while (len(p) > 0 && p.s[0] != '?' && p.s[0] != '#') {
        if (p.s[0] == '/') {
            lastSlash = p;
        }
        p.s++;
        p.len--;
    }
}

// Extract a file name from a URL (last path component, without query/fragment)
static TempStr FileNameFromUrlTemp(Str url) {
    // skip past scheme
    Str path = url;
    Str slash = str::SliceFromChar(url, '/');
    if (slash) {
        path = slash;
        if (path.len >= 2 && path.s[0] == '/' && path.s[1] == '/') {
            path.s += 2;
            path.len -= 2;
        }
    }
    // find last '/' before any '?' or '#'
    Str lastSlash;
    Str p = path;
    AdvanceUrlPathUntilSuffix(p, lastSlash);
    if (!lastSlash) {
        return {};
    }
    int nameLen = (int)(p.s - lastSlash.s - 1);
    if (nameLen <= 0) {
        return {};
    }
    return str::DupTemp(Str(lastSlash.s + 1, nameLen));
}

struct DownloadAndOpenUrlData {
    Str url;
    HWND hwndCanvas = nullptr;
};

static void OpenDownloadedPath(Str* path) {
    MainWindow* win = FindMainWindowByHwnd(GetForegroundWindow());
    if (!win && len(gWindows) > 0) {
        win = gWindows[0];
    }
    if (win) {
        LoadArgs args(*path, win);
        StartLoadDocument(&args);
    }
    str::Free(*path);
    delete path;
}

static void DownloadAndOpenUrl(DownloadAndOpenUrlData* data) {
    Str url = data->url;

    TempStr downloadsDir = GetDownloadsDirTemp();
    if (!downloadsDir) {
        logf("DownloadAndOpenUrl: failed to get Downloads folder\n");
        str::Free(data->url);
        delete data;
        return;
    }

    TempStr fileName = FileNameFromUrlTemp(url);
    if (!fileName || str::Eq(fileName, StrL(".")) || str::Eq(fileName, StrL("..")) ||
        str::Contains(fileName, StrL("/")) || str::Contains(fileName, StrL("\\")) ||
        str::Contains(fileName, StrL(":"))) {
        // generate a fallback name
        fileName = str::DupTemp("dropped_image.png");
    }

    TempStr destPath = path::JoinTemp(downloadsDir.s, fileName.s);

    // avoid overwriting: if file exists, add a numeric suffix
    if (file::Exists(destPath)) {
        TempStr ext = path::GetExtTemp(destPath);
        TempStr base = str::DupTemp(Str(fileName.s, len(fileName) - len(ext)));
        for (int i = 1; i < 1000; i++) {
            TempStr newName = fmt("%s_%d%s", base, i, ext);
            destPath = path::JoinTemp(downloadsDir.s, newName.s);
            if (!file::Exists(destPath)) {
                break;
            }
        }
    }

    logf("DownloadAndOpenUrl: downloading '%s' to '%s'\n", url, destPath);

    Func1<HttpProgress*> emptyProgress;
    bool ok = HttpGetToFile(url, destPath, emptyProgress);
    if (!ok) {
        logf("DownloadAndOpenUrl: download failed for '%s'\n", url);
        str::Free(data->url);
        delete data;
        return;
    }

    // verify the downloaded file is a supported image type
    FileType kind = GuessFileTypeFromFile(destPath);
    if (!IsEngineImageSupportedFileType(kind)) {
        logf("DownloadAndOpenUrl: downloaded file is not a supported image type: '%s'\n", destPath);
        file::Delete(destPath);
        str::Free(data->url);
        delete data;
        return;
    }

    // ensure it has a good extension, some urls are like:
    // https://pbs.twimg.com/media/HEwit7bbQAAWiIO?format=jpg&name=large
    TempStr ext = GetExtForFileTypeTemp(kind);
    if (!str::EndsWithI(destPath, ext)) {
        TempStr newDest = str::JoinTemp(destPath, ext);
        ok = file::Rename(newDest, destPath);
        if (ok) {
            destPath = newDest;
        }
    }

    // open the file on the UI thread
    auto* pathDup = new Str(str::Dup(destPath));
    auto fn = MkFunc0<Str>(OpenDownloadedPath, pathDup);
    uitask::Post(fn, "DownloadAndOpenUrl");

    str::Free(data->url);
    delete data;
}

// Extract text from IDataObject (tries CF_UNICODETEXT, then CF_TEXT)
static TempStr GetTextFromDataObject(IDataObject* dataObj) {
    FORMATETC fmtUnicode = {CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    FORMATETC fmtAnsi = {CF_TEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    HRESULT hr = dataObj->GetData(&fmtUnicode, &medium);
    TempStr res;
    if (SUCCEEDED(hr) && medium.hGlobal) {
        WCHAR* w = (WCHAR*)GlobalLock(medium.hGlobal);
        res = w ? ToUtf8Temp(w) : nullptr;
        goto Cleanup;
    }
    hr = dataObj->GetData(&fmtAnsi, &medium);
    if (SUCCEEDED(hr) && medium.hGlobal) {
        char* s = (char*)GlobalLock(medium.hGlobal);
        res = s ? str::DupTemp(Str(s)) : nullptr;
        goto Cleanup;
    }
    return {};
Cleanup:
    GlobalUnlock(medium.hGlobal);
    ReleaseStgMedium(&medium);
    return res;
}

// Check if IDataObject contains a URL (registered format "UniformResourceLocatorW" or "UniformResourceLocator")
static TempStr GetUrlFromDataObject(IDataObject* dataObj) {
    // try wide URL format first
    static CLIPFORMAT cfUrlW = (CLIPFORMAT)RegisterClipboardFormatW(L"UniformResourceLocatorW");
    if (cfUrlW) {
        FORMATETC fmt = {cfUrlW, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        HRESULT hr = dataObj->GetData(&fmt, &medium);
        if (SUCCEEDED(hr) && medium.hGlobal) {
            WCHAR* w = (WCHAR*)GlobalLock(medium.hGlobal);
            TempStr res = w ? ToUtf8Temp(w) : nullptr;
            GlobalUnlock(medium.hGlobal);
            ReleaseStgMedium(&medium);
            if (res && (str::StartsWithI(res, StrL("http://")) || str::StartsWithI(res, StrL("https://")))) {
                return res;
            }
        }
    }
    // try ANSI URL format
    static CLIPFORMAT cfUrl = (CLIPFORMAT)RegisterClipboardFormatW(L"UniformResourceLocator");
    if (cfUrl) {
        FORMATETC fmt = {cfUrl, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        HRESULT hr = dataObj->GetData(&fmt, &medium);
        if (SUCCEEDED(hr) && medium.hGlobal) {
            char* s = (char*)GlobalLock(medium.hGlobal);
            TempStr res = s ? str::DupTemp(Str(s)) : nullptr;
            GlobalUnlock(medium.hGlobal);
            ReleaseStgMedium(&medium);
            if (res && (str::StartsWithI(res, StrL("http://")) || str::StartsWithI(res, StrL("https://")))) {
                return res;
            }
        }
    }
    return {};
}

static bool DataObjectHasFiles(IDataObject* dataObj) {
    FORMATETC fmt = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return dataObj->QueryGetData(&fmt) == S_OK;
}

static bool DataObjectHasUrl(IDataObject* dataObj) {
    TempStr url = GetUrlFromDataObject(dataObj);
    if (url && IsImageUrl(url)) {
        return true;
    }
    // also check plain text that looks like an image URL
    TempStr text = GetTextFromDataObject(dataObj);
    if (text && (str::StartsWithI(text, StrL("http://")) || str::StartsWithI(text, StrL("https://"))) &&
        IsImageUrl(text)) {
        return true;
    }
    return false;
}

class CanvasDropTarget : public IDropTarget {
    AtomicInt refCount = 1;
    HWND hwnd = nullptr;

  public:
    explicit CanvasDropTarget(HWND h) : hwnd(h) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = this;
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return AtomicIntInc(&refCount); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&refCount);
        if (r == 0) {
            delete this;
        }
        return r;
    }

    STDMETHODIMP DragEnter(IDataObject* dataObj, __unused DWORD grfKeyState, __unused POINTL pt,
                           DWORD* pdwEffect) override {
        if (DataObjectHasFiles(dataObj) || DataObjectHasUrl(dataObj)) {
            *pdwEffect = DROPEFFECT_COPY;
        } else {
            *pdwEffect = DROPEFFECT_NONE;
        }
        return S_OK;
    }

    STDMETHODIMP DragOver(__unused DWORD grfKeyState, __unused POINTL pt, DWORD* pdwEffect) override {
        *pdwEffect = DROPEFFECT_COPY;
        return S_OK;
    }

    STDMETHODIMP DragLeave() override { return S_OK; }

    STDMETHODIMP Drop(IDataObject* dataObj, DWORD /*grfKeyState*/, __unused POINTL pt, DWORD* pdwEffect) override {
        *pdwEffect = DROPEFFECT_COPY;

        // first try file drops (CF_HDROP)
        FORMATETC fmtHDrop = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        HRESULT hr = dataObj->GetData(&fmtHDrop, &medium);
        if (SUCCEEDED(hr) && medium.hGlobal) {
            HDROP hDrop = (HDROP)medium.hGlobal;
            MainWindow* win = FindMainWindowByHwnd(hwnd);
            if (win) {
                OnDropFiles(win, hDrop, false);
            }
            ReleaseStgMedium(&medium);
            return S_OK;
        }

        // try URL drop
        TempStr url = GetUrlFromDataObject(dataObj);
        if (!url) {
            // fall back to plain text
            TempStr text = GetTextFromDataObject(dataObj);
            if (text && (str::StartsWithI(text, StrL("http://")) || str::StartsWithI(text, StrL("https://")))) {
                url = text;
            }
        }

        if (url) {
            auto* data = new DownloadAndOpenUrlData();
            data->url = str::Dup(url);
            data->hwndCanvas = hwnd;
            auto fn = MkFunc0<DownloadAndOpenUrlData>(DownloadAndOpenUrl, data);
            RunAsync(fn, "DownloadAndOpenUrl");
        }

        return S_OK;
    }
};

void RegisterCanvasDropTarget(HWND hwndCanvas) {
    auto* dt = new CanvasDropTarget(hwndCanvas);
    RegisterDragDrop(hwndCanvas, dt);
    dt->Release(); // RegisterDragDrop AddRef'd it
}

void RevokeCanvasDropTarget(HWND hwndCanvas) {
    RevokeDragDrop(hwndCanvas);
}

LRESULT CALLBACK WndProcCanvas(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // messages that don't require win

    if (msg == WM_NCCALCSIZE && wp == TRUE) {
        // When overlay/hidden scrollbars are active, SetScrollInfo still adds
        // WS_VSCROLL/WS_HSCROLL styles. Handle WM_NCCALCSIZE to prevent Windows
        // from reserving non-client space for native scrollbars.
        if (ScrollbarsAreHidden() || ScrollbarsUseOverlay()) {
            // strip scroll styles that SetScrollInfo may have added
            DWORD style = GetWindowLong(hwnd, GWL_STYLE);
            if (style & (WS_VSCROLL | WS_HSCROLL)) {
                SetWindowLong(hwnd, GWL_STYLE, (LONG)style & ~(WS_VSCROLL | WS_HSCROLL));
            }
            // let DefWindowProc calculate NC size without scroll styles
            return DefWindowProc(hwnd, msg, wp, lp);
        }
    }

    MainWindow* win = FindMainWindowByHwnd(hwnd);
    switch (msg) {
        case WM_DROPFILES:
            ReportIf(lp != 0 && lp != 1);
            OnDropFiles(win, (HDROP)wp, !lp);
            return 0;

            // https://docs.microsoft.com/en-us/windows/win32/winmsg/wm-erasebkgnd
        case WM_ERASEBKGND: {
            if (gRedrawLog) {
                Rect rc = HwndClientRect(hwnd);
                logf("redraw: WM_ERASEBKGND hwnd=0x%p (canvas) rc=(%d,%d,%d,%d)\n", hwnd, rc.x, rc.y, rc.dx, rc.dy);
            }
            // don't paint here; old content stays until WM_PAINT covers it
            // (CS_HREDRAW|CS_VREDRAW removed so no transparent flash)
            return 1;
        }

        case WM_CTLCOLORLISTBOX: {
            // FormFields.cpp creates a direct Win32 LISTBOX parented to hwndCanvas;
            // WM_CTLCOLORLISTBOX is sent to this parent. Theme it so it does not
            // paint white in dark mode (see FormFields.cpp:239).
            HDC hdc = (HDC)wp;
            SetTextColor(hdc, ThemeWindowTextColor());
            SetBkMode(hdc, TRANSPARENT);
            return (LRESULT)CreateSolidBrush(ThemeWindowControlBackgroundColor());
        }

        case WM_NCHITTEST: {
            // return HTTRANSPARENT near frame edges so the parent frame
            // can handle resize hit-testing beyond kFrameBorderSize
            if (win && win->tabsInTitlebar && !IsZoomed(GetParent(hwnd))) {
                int x = GET_X_LPARAM(lp);
                int y = GET_Y_LPARAM(lp);
                Rect wrc = HwndWindowRect(GetParent(hwnd));
                int b = kFrameResizeHitTest;
                if ((x - wrc.x) < b || (wrc.x + wrc.dx - x) <= b || (y - wrc.y) < b || (wrc.y + wrc.dy - y) <= b) {
                    return HTTRANSPARENT;
                }
            }
            break;
        }
        default:
            break;
    }

    if (!win) {
        return DefWindowProc(hwnd, msg, wp, lp);
    }

    // reveal/hide the floating overlay toolbar as the mouse approaches the top;
    // don't consume the message, just observe it
    if (msg == WM_MOUSEMOVE && win->isToolbarOverlay) {
        UpdateOverlayToolbarForMouse(win);
    }

    // messages that require win
    switch (msg) {
        case WM_TIMER:
            OnTimer(win, hwnd, wp);
            return 0;

        case WM_KILLFOCUS:
            // stop middle-button auto-scroll when the canvas loses focus, e.g.
            // the user clicked the bookmarks/menu or minimized the window (#3203)
            if (win->mouseAction == MouseAction::Scrolling) {
                win->mouseAction = MouseAction::None;
                win->xScrollSpeed = 0;
                win->yScrollSpeed = 0;
                win->xScrollAccum = 0;
                win->yScrollAccum = 0;
                KillTimer(hwnd, kAutoScrollTimerID);
            }
            return DefWindowProc(hwnd, msg, wp, lp);

        case WM_SIZE:
            if (!IsIconic(win->hwndFrame)) {
                if (gRedrawLog) {
                    Rect rc = HwndClientRect(hwnd);
                    logf("redraw: WM_SIZE hwnd=0x%p (canvas) size=(%d,%d)\n", hwnd, rc.dx, rc.dy);
                }
                win->UpdateCanvasSize();
                // fully invalidate since layout depends on size
                // (replaces CS_HREDRAW | CS_VREDRAW which caused transparent flash)
                HwndInvalidate(hwnd);
                if (win && win->hwndContrastOverlay) {
                    UpdateContrastOverlay(win);
                }
                if (win && win->autoScroll.hwndEtaLabel) {
                    PositionEtaOverlay(win);
                }
                if (win && win->flashcard.hwndChapterLabel) {
                    PositionChapterLabel(win);
                }
            }
            return 0;

        case WM_KEYDOWN:
            // home overlay: route keyboard navigation to WndProcCanvasAbout (issue #1136)
            if (win->showHomeOverlay) {
                return WndProcCanvasAbout(win, hwnd, msg, wp, lp);
            }
            // ESC cancels an in-progress align drag, or discards an applied align
            // preview (resets the page to pristine) so the user can draw a new line.
            if (wp == VK_ESCAPE && gGlobalPrefs->archToolsEnabled && win->archTools.toolMode == 5 && win->AsFixed()) {
                DisplayModel* dm = win->AsFixed();
                int pageNo = dm->CurrentPageNo();
                if (dm->ValidPageNo(pageNo)) {
                    EngineMupdf* em = AsEngineMupdf(dm->GetEngine());
                    bool previewActive = em && em->hasPreviewGeomEdit && em->previewGeomEdit.pageNo == pageNo;
                    if (previewActive) {
                        em->DiscardPreview(pageNo, dm); // restores pristine + clears preview state
                        LogInfo("[arch +%llums] Align: ESC discarded preview, page %d reset to pristine",
                                (unsigned long long)ArchElapsedMs(), pageNo);
                    }
                    // ESC in toolMode==5 keeps the tool ON (toolMode unchanged) —
                    // distinguishes from FrameOnKeydown (SumatraPDF.cpp:8223) which
                    // zeroes toolMode and logs "Esc cancel: draw mode cancelled".
                    LogInfo("[arch +%llums] Esc discard (tool stays on), page %d toolMode=%d",
                            (unsigned long long)ArchElapsedMs(), pageNo, win->archTools.toolMode);
                    // Cancel any in-progress drag and clear ALL align drag state
                    // (point1/point2 too, so no stale pair paints on next draw).
                    // toolMode stays 5 — draw stays enabled, no re-toggle needed.
                    win->archTools.point1 = PointF{};
                    win->archTools.point2 = PointF{};
                    win->archTools.alignLine = MainWindow::AlignLine{};
                    win->archTools.dragLine = 0;
                    win->archTools.dragMoved = false;
                    win->archTools.dragStartPos = Point{};
                    win->mouseAction = MouseAction::None;
                    if (GetCapture() == win->hwndCanvas) {
                        ReleaseCapture();
                    }
                    ScheduleRepaint(win, 0);
                }
                return 0;
            }
            return DefWindowProc(hwnd, msg, wp, lp);

        case WM_GETOBJECT:
            // UI Automation root for screen readers (Narrator, NVDA, …).
            // Not exposed in the browser plugin. Document text is available for
            // fixed-page engines that implement GetTextForPage (PDF/XPS/DjVu).
            if (gPluginMode) {
                return DefWindowProc(hwnd, msg, wp, lp);
            }
            // Only the root object id requests our fragment root; other
            // accessibility ids fall through to the default handler.
            if ((long)lp != (long)UiaRootObjectId) {
                return DefWindowProc(hwnd, msg, wp, lp);
            }
            if (!win->CreateUIAProvider()) {
                return DefWindowProc(hwnd, msg, wp, lp);
            }
            // UiaReturnRawElementProvider AddRefs for the client; MainWindow holds
            // one ref for the window lifetime. Disconnect on window destroy.
            return UiaReturnRawElementProvider(hwnd, wp, lp, win->uiaProvider);

        default:
            // TODO: achieve this split through subclassing or different window classes
            // home overlay: paint/route the home page over the canvas without a tab
            if (win->showHomeOverlay) {
                return WndProcCanvasAbout(win, hwnd, msg, wp, lp);
            }
            if (win->AsFixed()) {
                HomePageDestroySearch(win);
                return WndProcCanvasFixedPageUI(win, hwnd, msg, wp, lp);
            }

            if (IsBrowserDocController(win->ctrl)) {
                HomePageDestroySearch(win);
                return WndProcCanvasChmUI(win, hwnd, msg, wp, lp);
            }

            if (win->IsCurrentTabAbout()) {
                return WndProcCanvasAbout(win, hwnd, msg, wp, lp);
            }

            HomePageDestroySearch(win);
            return WndProcCanvasLoadError(win, hwnd, msg, wp, lp);
    }
}
