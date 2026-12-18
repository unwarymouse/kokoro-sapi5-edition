/* Force-included (/FI) into every eSpeak NG source file by `python build.py espeak`; not a change to eSpeak NG.
 *
 * eSpeak NG's compat headers (src/include/compat/endian.h, unistd.h, getopt.h, ...) test `#if
 * __has_include_next(<x.h>)`, a GCC/Clang extension. Older MSVC read the unknown function-like macro as 0 with a
 * warning; MSVC 19.5x refuses it (C7780). Defined as 0 here, MSVC takes the branch it always took: the shim's own
 * Windows definitions. */
#ifndef KOKORO_MSVC_HAS_INCLUDE_NEXT_H
#define KOKORO_MSVC_HAS_INCLUDE_NEXT_H
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__has_include_next)
#define __has_include_next(x) 0
#endif
#endif
