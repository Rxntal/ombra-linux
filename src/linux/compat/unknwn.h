// IUnknown for objects that live in this process only: an interface id is the cast to it.
#pragma once

#include "windows.h"
#include "objbase.h"

#include <atomic>

struct IUnknown;
struct GUID {
    void* (*cast)(IUnknown*) = nullptr;
    bool operator==(const GUID&) const = default;
};
using IID    = GUID;
using CLSID  = GUID;
using REFIID = const GUID&;
using REFGUID = const GUID&;
using REFCLSID = const GUID&;

#define STDMETHODCALLTYPE
#define STDMETHODIMP HRESULT
#define STDMETHODIMP_(t) t

struct IUnknown {
    virtual HRESULT QueryInterface(REFIID iid, void** out) {
        *out = iid.cast ? iid.cast(this) : nullptr;
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    virtual ULONG AddRef() { return ++refs_; }
    virtual ULONG Release() {
        const ULONG left = --refs_;
        if (left == 0) delete this;
        return left;
    }
    IUnknown() = default;
    IUnknown(const IUnknown&) = delete;
    IUnknown& operator=(const IUnknown&) = delete;

protected:
    virtual ~IUnknown() = default;

private:
    std::atomic<ULONG> refs_{1};
};

template <class T> const GUID& IidOf() {
    static const GUID id{[](IUnknown* p) -> void* { return dynamic_cast<T*>(p); }};
    return id;
}
#define __uuidof(T) (::IidOf<T>())
#define IID_PPV_ARGS(pp) IidOfPtr(pp), reinterpret_cast<void**>(OutPtr(pp))
template <class T> T** OutPtr(T** p) { return p; }
template <class T> const GUID& IidOfPtr(T** ) { return IidOf<T>(); }
namespace Microsoft::WRL { template <class T> class ComPtr; }
template <class T> T** OutPtr(Microsoft::WRL::ComPtr<T>* p) { return p->ReleaseAndGetAddressOf(); }
template <class T> const GUID& IidOfPtr(Microsoft::WRL::ComPtr<T>*) { return IidOf<T>(); }
