#pragma once

#if defined(_MSC_VER)
namespace stdext {
    template <typename T>
    inline T* make_unchecked_array_iterator(T* p) { return p; }
}
#endif
