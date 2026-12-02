#pragma once

#include <new>
#include <utility>

namespace datadog::common {

// Stores an object in place and never calls its destructor.
// Use static storage to keep it alive through process shutdown.
template <typename T>
class Leaked {
 public:
  template <typename... Args>
  explicit Leaked(Args&&... args) {
    ::new (static_cast<void*>(storage_)) T(std::forward<Args>(args)...);
  }

  Leaked(const Leaked&) = delete;
  Leaked& operator=(const Leaked&) = delete;
  Leaked(Leaked&&) = delete;
  Leaked& operator=(Leaked&&) = delete;

  T* get() { return std::launder(reinterpret_cast<T*>(storage_)); }
  const T* get() const {
    return std::launder(reinterpret_cast<const T*>(storage_));
  }

  T& operator*() { return *get(); }
  const T& operator*() const { return *get(); }
  T* operator->() { return get(); }
  const T* operator->() const { return get(); }

 private:
  alignas(T) unsigned char storage_[sizeof(T)];
};

}  // namespace datadog::common
