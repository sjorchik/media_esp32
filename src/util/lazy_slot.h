#pragma once
#include <new>

// M4c3. Слот для обʼєкта, що живе на heap лише поки потрібен (USB-том, USB-джерело): acquire() створює (нестача памʼяті → false),
// drop(idle) знищує, якщо idle(*обʼєкт) = true. Чистий C++ (тестується в native); потокобезпека — на викликачі.
template <class T>
class LazySlot {
 public:
  LazySlot() = default;
  LazySlot(const LazySlot&) = delete;
  LazySlot& operator=(const LazySlot&) = delete;

  template <class... A>
  bool acquire(A&&... a) {
    if (p_) return true;
    p_ = new (std::nothrow) T(static_cast<A&&>(a)...);
    return p_ != nullptr;
  }
  T* get() const { return p_; }
  bool exists() const { return p_ != nullptr; }
  // true — слот порожній після виклику (знищено або й не було); false — обʼєкт зайнятий, лишився.
  template <class F>
  bool drop(F idle) {
    if (!p_) return true;
    if (!idle(*p_)) return false;
    T* t = p_;
    p_ = nullptr;
    delete t;
    return true;
  }

 private:
  T* p_ = nullptr;
};
