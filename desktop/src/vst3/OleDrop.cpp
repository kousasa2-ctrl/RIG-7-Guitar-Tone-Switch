#include "vst3/OleDrop.h"

#include <shellapi.h>

#include <cstring>
#include <vector>

namespace {

// ABI-identical to Win32 DROPFILES (not visible with this SDK's defaults).
struct DropFilesHeader {
    DWORD pFiles;
    POINT pt;
    BOOL fNC;
    BOOL fWide;
};

HGLOBAL makeDropFilesGlobal(const std::wstring& widePath) {
    const SIZE_T cb = sizeof(DropFilesHeader) + (widePath.size() + 2) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, cb);
    if (!h) return nullptr;
    auto* df = static_cast<DropFilesHeader*>(GlobalLock(h));
    if (!df) {
        GlobalFree(h);
        return nullptr;
    }
    df->pFiles = sizeof(DropFilesHeader);
    df->pt.x = 0;
    df->pt.y = 0;
    df->fNC = FALSE;
    df->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(df) + sizeof(DropFilesHeader), widePath.c_str(),
                (widePath.size() + 2) * sizeof(wchar_t));
    GlobalUnlock(h);
    return h;
}

class DropEnumFormatEtc : public IEnumFORMATETC {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = static_cast<ULONG>(--refs_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumFORMATETC) {
            *ppv = static_cast<IEnumFORMATETC*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, struct tagFORMATETC* rgelt, ULONG* pFetched) override {
        if (pFetched) *pFetched = 0;
        if (!rgelt || pos_ >= 1 || celt == 0) return S_FALSE;
        rgelt[0].cfFormat = CF_HDROP;
        rgelt[0].ptd = nullptr;
        rgelt[0].dwAspect = DVASPECT_CONTENT;
        rgelt[0].lindex = -1;
        rgelt[0].tymed = TYMED_HGLOBAL;
        if (pFetched) *pFetched = 1;
        ++pos_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override {
        pos_ += static_cast<long>(celt);
        return pos_ > 1 ? S_FALSE : S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset() override {
        pos_ = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        auto* c = new DropEnumFormatEtc();
        c->pos_ = pos_;
        *ppEnum = c;
        return S_OK;
    }

private:
    long refs_ = 1;
    long pos_ = 0;
};

class DropDataObject : public IDataObject {
public:
    explicit DropDataObject(std::wstring path) : path_(std::move(path)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = static_cast<ULONG>(--refs_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE GetData(struct tagFORMATETC* fmt, STGMEDIUM* med) override {
        if (!fmt || !med) return E_POINTER;
        if (fmt->cfFormat != CF_HDROP || fmt->dwAspect != DVASPECT_CONTENT ||
            (fmt->tymed & TYMED_HGLOBAL) == 0)
            return DV_E_FORMATETC;
        med->tymed = TYMED_HGLOBAL;
        med->hGlobal = makeDropFilesGlobal(path_);
        med->pUnkForRelease = nullptr;
        return med->hGlobal ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(struct tagFORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(struct tagFORMATETC* fmt) override {
        if (!fmt) return E_POINTER;
        return (fmt->cfFormat == CF_HDROP && (fmt->tymed & TYMED_HGLOBAL)) ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(struct tagFORMATETC*, struct tagFORMATETC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetData(struct tagFORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        *ppEnum = new DropEnumFormatEtc();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(struct tagFORMATETC*, DWORD, IAdviseSink*, DWORD*) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return E_NOTIMPL; }

private:
    std::wstring path_;
    long refs_ = 1;
};

struct CollectCtx {
    std::vector<HWND> windows;
};

BOOL CALLBACK collectProc(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<CollectCtx*>(lp);
    ctx->windows.push_back(hwnd);
    return TRUE;
}

std::vector<HWND> collectWindows(HWND root) {
    CollectCtx ctx;
    ctx.windows.push_back(root);
    EnumChildWindows(root, collectProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.windows;
}

std::string narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s.push_back(c < 128 ? static_cast<char>(c) : '?');
    return s;
}

}  // namespace

bool oleFindDropTarget(HWND root, HWND& outTarget, IDropTarget** outDropTarget) {
    if (!root || !outDropTarget) return false;
    *outDropTarget = nullptr;
    for (HWND hwnd : collectWindows(root)) {
        HANDLE prop = GetPropW(hwnd, L"OleDropTargetInterface");
        if (prop) {
            auto* unk = reinterpret_cast<IUnknown*>(prop);
            void* dtpv = nullptr;
            if (unk->QueryInterface(IID_IDropTarget, &dtpv) == S_OK && dtpv) {
                outTarget = hwnd;
                *outDropTarget = static_cast<IDropTarget*>(dtpv);
                return true;
            }
        }
    }
    return false;
}

bool oleDropFiles(HWND target, IDropTarget* dropTarget, const std::wstring& path) {
    return oleDropFilesAt(target, dropTarget, path, 10, 10);
}

bool oleDropFilesAt(HWND target, IDropTarget* dropTarget, const std::wstring& path, int clientX, int clientY) {
    if (!target || !dropTarget) return false;
    const HRESULT initHr = OleInitialize(nullptr);
    const bool didInit = initHr == S_OK;
    bool ok = false;
    DropDataObject* obj = new DropDataObject(path);
    POINTL pt{clientX, clientY};
    MapWindowPoints(target, nullptr, reinterpret_cast<POINT*>(&pt), 1);
    DWORD effect = DROPEFFECT_NONE;
    if (dropTarget->DragEnter(obj, 0, pt, &effect) == S_OK && effect != DROPEFFECT_NONE) {
        dropTarget->DragOver(0, pt, &effect);
        if (dropTarget->Drop(obj, 0, pt, &effect) == S_OK) ok = effect != DROPEFFECT_NONE;
        dropTarget->DragLeave();
    }
    obj->Release();
    if (didInit) OleUninitialize();
    return ok;
}

std::string describeEditorWindows(HWND root) {
    std::string out;
    if (!root) return out;
    for (HWND hwnd : collectWindows(root)) {
        wchar_t cls[256] = {};
        GetClassNameW(hwnd, cls, 256);
        RECT r{};
        GetWindowRect(hwnd, &r);
        const bool hasProp = GetPropW(hwnd, L"OleDropTargetInterface") != nullptr;
        const bool oleOk = hasProp;
        char line[512];
        std::snprintf(line, sizeof(line), "HWND %p class=%s rect=%ld,%ld %ldx%ld vis=%d prop=%d ole=%d\n",
                      static_cast<void*>(hwnd), narrow(cls).c_str(), r.left, r.top,
                      r.right - r.left, r.bottom - r.top, IsWindowVisible(hwnd) ? 1 : 0,
                      hasProp ? 1 : 0, oleOk ? 1 : 0);
        out += line;
    }
    return out;
}
