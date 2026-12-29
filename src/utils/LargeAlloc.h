// license:GPLv3+

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#ifdef __ANDROID__
#include <sys/mman.h>
#endif

// Memory for the pixels of images. On Android, the allocator never gives back the addresses it used, and the system keeps page tables for them: after
// compressing the images of many tables, the headset takes much longer to measure the memory of the application, which freezes the picture. So large
// blocks are directly taken from the system there. Aligned on 16 bytes at least.
namespace LargeAlloc
{

inline void* Alloc(const size_t size)
{
#ifdef __ANDROID__
   constexpr size_t header = 64;
   constexpr size_t largeSize = 256 * 1024;
   if (size < largeSize)
   {
      void* p = nullptr;
      if (posix_memalign(&p, header, size + header) != 0)
         return nullptr;
      *static_cast<size_t*>(p) = 0;
      return static_cast<uint8_t*>(p) + header;
   }
   void* const p = mmap(nullptr, size + header, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
   if (p == MAP_FAILED)
      return nullptr;
   *static_cast<size_t*>(p) = size + header;
   return static_cast<uint8_t*>(p) + header;
#else
   constexpr size_t header = 64;
   uint8_t* const p = static_cast<uint8_t*>(malloc(size + header));
   if (p == nullptr)
      return nullptr;
   uint8_t* const aligned = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(p) + header) & ~static_cast<uintptr_t>(15));
   *reinterpret_cast<uint8_t**>(aligned - sizeof(uint8_t*)) = p;
   return aligned;
#endif
}

inline void Free(void* const data)
{
   if (data == nullptr)
      return;
#ifdef __ANDROID__
   void* const p = static_cast<uint8_t*>(data) - 64;
   if (const size_t size = *static_cast<size_t*>(p); size != 0)
      munmap(p, size);
   else
      free(p);
#else
   free(*reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(data) - sizeof(uint8_t*)));
#endif
}

// For standard containers
template <class T> struct Allocator
{
   using value_type = T;
   Allocator() = default;
   template <class U> Allocator(const Allocator<U>&) noexcept { }
   T* allocate(const size_t n)
   {
      if (void* const p = Alloc(n * sizeof(T)); p)
         return static_cast<T*>(p);
      throw std::bad_alloc();
   }
   void deallocate(T* const p, size_t) noexcept { Free(p); }
   template <class U> bool operator==(const Allocator<U>&) const noexcept { return true; }
};

}
