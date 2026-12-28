#pragma once
/* Force-included before every translation unit in the host smoke test. */
#include <direct.h>
int host_mkdir(const char* path);
#ifndef mkdir
#define mkdir(path, mode) host_mkdir(path)
#endif
