#ifndef NES2CPP_STATEIO_HPP
#define NES2CPP_STATEIO_HPP

// Byte writer/reader for save states. States are only ever read back by the
// same program (same compiler, same struct layout), so plain values are
// copied as they are in memory.

#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

struct StateWriter
{
    std::vector<uint8_t>& out;
    explicit StateWriter(std::vector<uint8_t>& o) : out(o) {}

    void bytes(const void* data, size_t size)
    {
        const uint8_t* p = (const uint8_t*)data;
        out.insert(out.end(), p, p + size);
    }
    template <class T> void pod(const T& value)
    {
        static_assert(std::is_trivially_copyable<T>::value, "pod() needs a plain value");
        bytes(&value, sizeof(T));
    }
};

struct StateReader
{
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    StateReader(const uint8_t* data, size_t size) : p(data), end(data + size) {}

    void bytes(void* data, size_t size)
    {
        if (!ok || (size_t)(end - p) < size) { ok = false; std::memset(data, 0, size); return; }
        std::memcpy(data, p, size);
        p += size;
    }
    template <class T> void pod(T& value)
    {
        static_assert(std::is_trivially_copyable<T>::value, "pod() needs a plain value");
        bytes(&value, sizeof(T));
    }
};

#endif
