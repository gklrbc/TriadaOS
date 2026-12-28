/* Win32-backed opendir/readdir/closedir for the host smoke test. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "dirent.h"

struct host_dir {
    HANDLE h;
    WIN32_FIND_DATAA fd;
    int first;
    struct dirent entry;
    char pattern[520];
};

DIR* opendir(const char* path) {
    if(!path) return NULL;
    DIR* d = (DIR*)calloc(1, sizeof(DIR));
    if(!d) return NULL;
    size_t n = strlen(path);
    if(n + 3 >= sizeof(d->pattern)) {
        free(d);
        return NULL;
    }
    if(n > 0 && (path[n - 1] == '/' || path[n - 1] == '\\')) {
        snprintf(d->pattern, sizeof(d->pattern), "%s*", path);
    } else {
        snprintf(d->pattern, sizeof(d->pattern), "%s/*", path);
    }
    d->h = FindFirstFileA(d->pattern, &d->fd);
    if(d->h == INVALID_HANDLE_VALUE) {
        free(d);
        return NULL;
    }
    d->first = 1;
    return d;
}

struct dirent* readdir(DIR* d) {
    if(!d || d->h == INVALID_HANDLE_VALUE) return NULL;
    if(d->first) {
        d->first = 0;
    } else if(!FindNextFileA(d->h, &d->fd)) {
        return NULL;
    }
    snprintf(d->entry.d_name, sizeof(d->entry.d_name), "%s", d->fd.cFileName);
    d->entry.d_ino = 0;
    d->entry.d_type = (d->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? DT_DIR : DT_REG;
    return &d->entry;
}

int closedir(DIR* d) {
    if(!d) return -1;
    if(d->h != INVALID_HANDLE_VALUE) FindClose(d->h);
    free(d);
    return 0;
}
