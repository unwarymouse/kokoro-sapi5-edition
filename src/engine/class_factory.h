#pragma once
#include <windows.h>
#include <unknwn.h>
#include <atomic>

namespace kokoro_sapi::engine {

// The class object for CKokoroEngine. Every live factory and every LockServer(TRUE) counts in g_object_count.
class ClassFactory final : public IClassFactory {
public:
    ClassFactory();
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override;
    STDMETHODIMP LockServer(BOOL lock) override;
private:
    ~ClassFactory();
    std::atomic<long> ref_{1};
};

} // namespace kokoro_sapi::engine
