/* R4-zh, PC: the core hw.h next to libc — its memcpy/memset/memcmp/strlen (unsigned int) under h* names, as in link.c (-D). */
#pragma once
#include <string.h>
#define memcpy hmemcpy
#define memset hmemset
#define memcmp hmemcmp
#define strlen hstrlen
#include "hw.h"
#include "link.h"
#undef memcpy
#undef memset
#undef memcmp
#undef strlen
