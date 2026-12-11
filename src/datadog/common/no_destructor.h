#pragma once

#include <cstddef>
#include <new>
#include <utility>

namespace datadog::common {

// Stores an object in place and never calls its destructor.
// Use static storage to keep it alive through process shutdown.
template <typename T>
class NoDestructor {
 public:
  template <typename... Args>
  explicit NoDestructor(Args&&... args) {
    ::new (static_cast<void*>(storage_)) T(std::forward<Args>(args)...);
  }

  NoDestructor(const NoDestructor&) = delete;
  NoDestructor& operator=(const NoDestructor&) = delete;
  NoDestructor(NoDestructor&&) = delete;
  NoDestructor& operator=(NoDestructor&&) = delete;

  T* get() { return std::launder(reinterpret_cast<T*>(storage_)); }
  const T* get() const {
    return std::launder(reinterpret_cast<const T*>(storage_));
  }

  T& operator*() { return *get(); }
  const T& operator*() const { return *get(); }
  T* operator->() { return get(); }
  const T* operator->() const { return get(); }

 private:
  alignas(T) std::byte storage_[sizeof(T)];
};

}  // namespace datadog::common
