#ifndef SNES_STATEIO_HPP
#define SNES_STATEIO_HPP

/*
 * One serializer for both directions: each part of the SNES has a
 * serialize(StateIO&) that lists its state once, and the same code saves
 * (to a stream) or loads (from one). Plain data only, in host byte order.
 */

#include <cstdint>
#include <istream>
#include <ostream>

class StateIO
{
public:
    explicit StateIO(std::ostream& o) : out(&o), in(nullptr) {}
    explicit StateIO(std::istream& i) : out(nullptr), in(&i) {}

    bool loading() const { return in != nullptr; }
    bool ok() const { return good; }

    void bytes(void* p, size_t n)
    {
        if (!good || n == 0) return;
        if (out) { out->write((const char*)p, (std::streamsize)n); good = out->good(); }
        else     { in->read((char*)p, (std::streamsize)n); good = (size_t)in->gcount() == n; }
    }
    template <class T> void pod(T& v) { bytes(&v, sizeof v); }

private:
    std::ostream* out;
    std::istream* in;
    bool good = true;
};

#endif
