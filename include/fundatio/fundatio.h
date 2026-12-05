/*
----------------------------------------------------------------
Contents:
This file builds all fundatio libraries, to avoid building one after another.
Additional flags like FUNDATIO_GRAPHICS_VALIDATE may be declared before this file.

----------------------------------------------------------------
Code info:
- FUNDATIO_IMPL macro to build
*/

#ifdef FUNDATIO_IMPL

// threads.h and filesystem.h need POSIX 2008 on Linux, before any header pulls in libc
#if defined(__linux__) && !defined(_GNU_SOURCE) && !defined(_DEFAULT_SOURCE)
    #define _DEFAULT_SOURCE
#endif

#define FUNDATIO_GRAPHICS_IMPL
#include "fundatio/platform/graphics.h"

#define FUNDATIO_THREADS_IMPL
#include "fundatio/platform/threads.h"

#define FUNDATIO_FILESYSTEM_IMPL
#include "fundatio/platform/filesystem.h"

#define FUNDATIO_PARTITIONER_IMPL
#include "fundatio/algorithm/partitioner.h"

#define FUNDATIO_SEGMENTER_IMPL
#include "fundatio/algorithm/segmenter.h"

#include "fundatio/mathematics/linear_algebra.h"
#include "fundatio/mathematics/camera.h"

#else

#include "fundatio/platform/graphics.h"
#include "fundatio/platform/threads.h"
#include "fundatio/platform/filesystem.h"
#include "fundatio/algorithm/partitioner.h"
#include "fundatio/algorithm/segmenter.h"
#include "fundatio/mathematics/linear_algebra.h"
#include "fundatio/mathematics/camera.h"

#endif
