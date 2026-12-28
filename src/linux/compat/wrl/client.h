// Microsoft::WRL::ComPtr, as far as the shared window code uses it.
#pragma once

#include "unknwn.h"

#include <cstddef>
#include <utility>

namespace Microsoft::WRL {

template <class T>
class ComPtr {
public:
    using InterfaceType = T;
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    template <class U> ComPtr(U* p) : p_(p) { if (p_) p_->AddRef(); }
    ComPtr(const ComPtr& o) : p_(o.p_) { if (p_) p_->AddRef(); }
    template <class U> ComPtr(const ComPtr<U>& o) : p_(o.Get()) { if (p_) p_->AddRef(); }
    ComPtr(ComPtr&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    template <class U> ComPtr(ComPtr<U>&& o) noexcept : p_(o.Detach()) {}
    ~ComPtr() { Reset(); }

    ComPtr& operator=(std::nullptr_t) { Reset(); return *this; }
    ComPtr& operator=(T* p) { ComPtr(p).Swap(*this); return *this; }
    ComPtr& operator=(const ComPtr& o) { ComPtr(o).Swap(*this); return *this; }
    ComPtr& operator=(ComPtr&& o) noexcept { ComPtr(std::move(o)).Swap(*this); return *this; }
    template <class U> ComPtr& operator=(const ComPtr<U>& o) { ComPtr(o).Swap(*this); return *this; }

    void Swap(ComPtr& o) noexcept { std::swap(p_, o.p_); }
    T*   Get() const { return p_; }
    T*   operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    void Attach(T* p) { Reset(); p_ = p; }
    T*   Detach() { return std::exchange(p_, nullptr); }
    unsigned long Reset() {
        T* p = std::exchange(p_, nullptr);
        return p ? p->Release() : 0;
    }
    T**  GetAddressOf() { return &p_; }
    T* const* GetAddressOf() const { return &p_; }
    T**  ReleaseAndGetAddressOf() { Reset(); return &p_; }
    // As WRL's: taking the address lets go of what it held.
    T**  operator&() { return ReleaseAndGetAddressOf(); }
    template <class U> HRESULT As(ComPtr<U>* out) const { return p_->QueryInterface(IidOf<U>(), reinterpret_cast<void**>(out->ReleaseAndGetAddressOf())); }
    template <class U> HRESULT As(U** out) const { return p_->QueryInterface(IidOf<U>(), reinterpret_cast<void**>(out)); }
    template <class U> HRESULT CopyTo(U** out) const { return p_->QueryInterface(IidOf<U>(), reinterpret_cast<void**>(out)); }

private:
    T* p_ = nullptr;
};
template <class A, class B> bool operator==(const ComPtr<A>& a, const ComPtr<B>& b) { return a.Get() == b.Get(); }
template <class A> bool operator==(const ComPtr<A>& a, std::nullptr_t) { return a.Get() == nullptr; }

}  // namespace Microsoft::WRL
