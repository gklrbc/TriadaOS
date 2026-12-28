#pragma once
/* Minimal POSIX dirent shim for MSVC backed by the Win32 FindFirstFile API.
 * Only what the host smoke test needs (readdir/opendir/closedir + d_type). */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DT_UNKNOWN 0
#define DT_DIR 4
#define DT_REG 8

typedef struct host_dir DIR;

struct dirent {
    uint32_t d_ino;
    uint8_t d_type;
    char d_name[260];
};

DIR* opendir(const char* path);
struct dirent* readdir(DIR* dir);
int closedir(DIR* dir);

#ifdef __cplusplus
}
#endif
