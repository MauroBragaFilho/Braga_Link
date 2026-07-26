#pragma once

#if defined(_MSC_VER)
#include <cstddef>

namespace stdext {
    template <typename T>
    inline T* make_unchecked_array_iterator(T* p) {
        return p;
    }

    template <typename T, typename Size>
    inline T* make_checked_array_iterator(T* p, Size size, Size index = 0) {
        return p + index;
    }
}
#endif
