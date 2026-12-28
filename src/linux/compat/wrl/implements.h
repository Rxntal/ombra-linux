// Microsoft::WRL::RuntimeClass and Make, for clip_ops.cpp's one object.
#pragma once
#include "client.h"
namespace Microsoft::WRL {
enum RuntimeClassType { ClassicCom = 2 };
template <unsigned> struct RuntimeClassFlags {};
template <class Flags, class... I> struct RuntimeClass : I... {};
template <class T, class... A> ComPtr<T> Make(A&&... a) { ComPtr<T> p; p.Attach(new T(std::forward<A>(a)...)); return p; }
}  // namespace Microsoft::WRL
