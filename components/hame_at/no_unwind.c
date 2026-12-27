// The compiler's support library refers to the exception unwinder from every
// function's unwind data, which links 6 KB of it. Nothing is ever thrown here:
// ESPHome, LibreTiny and the C++ library are built without exceptions (an error
// in the library aborts). With these, the linker leaves the unwinder out.

#ifdef HAME_AT_NO_UNWIND

#include <stdlib.h>

void __aeabi_unwind_cpp_pr0(void) { abort(); }
void __aeabi_unwind_cpp_pr1(void) { abort(); }
void __aeabi_unwind_cpp_pr2(void) { abort(); }

#endif  // HAME_AT_NO_UNWIND
