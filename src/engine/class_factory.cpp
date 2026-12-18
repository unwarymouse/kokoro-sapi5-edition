#include "class_factory.h"
#include <new>
#include "engine.h"

namespace kokoro_sapi::engine {

ClassFactory::ClassFactory() { ++g_object_count; }

ClassFactory::~ClassFactory() { --g_object_count; }

STDMETHODIMP ClassFactory::QueryInterface(REFIID riid, void** ppv) {
    try {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid != __uuidof(IUnknown) && riid != __uuidof(IClassFactory)) return E_NOINTERFACE;
        *ppv = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    } catch (...) { return E_FAIL; }
}

STDMETHODIMP_(ULONG) ClassFactory::AddRef() { return static_cast<ULONG>(++ref_); }

STDMETHODIMP_(ULONG) ClassFactory::Release() {
    const long left = --ref_;
    if (left == 0) delete this;
    return static_cast<ULONG>(left);
}

STDMETHODIMP ClassFactory::CreateInstance(IUnknown* outer, REFIID riid, void** ppv) {
    try {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* e = new (std::nothrow) CKokoroEngine();
        if (!e) return E_OUTOFMEMORY;
        const HRESULT hr = e->QueryInterface(riid, ppv);
        e->Release();
        return hr;
    } catch (...) { return E_FAIL; }
}

STDMETHODIMP ClassFactory::LockServer(BOOL lock) {
    try {
        if (lock) ++g_object_count;
        else --g_object_count;
        return S_OK;
    } catch (...) { return E_FAIL; }
}

} // namespace kokoro_sapi::engine
