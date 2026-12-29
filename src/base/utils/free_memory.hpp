#pragma once

#include <cstdlib>
#if defined(__GLIBC__)
#  include <malloc.h>
#endif

namespace acecode {

// 刚放掉一大批零碎对象之后调用。glibc 会把它们留在自己手里备用,进程占用降不下来;
// 别的系统不需要。
inline void return_free_memory_to_system() {
#if defined(__GLIBC__)
    ::malloc_trim(0);
#endif
}

} // namespace acecode
