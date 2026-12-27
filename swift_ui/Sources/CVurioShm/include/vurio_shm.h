#ifndef VURIO_SHM_H
#define VURIO_SHM_H

#include <stddef.h>

// PIPE-OPT-1: a preview frame the server left in POSIX shared memory.
// Swift cannot call shm_open (it is variadic), hence this shim.

// Maps `bytes` bytes of the object `name` read-only and unlinks the name,
// so the memory lives exactly as long as the mapping. NULL when the object
// is gone or smaller than `bytes`.
void *vurio_shm_take(const char *name, size_t bytes);

// Unmaps what vurio_shm_take returned.
void vurio_shm_release(void *memory, size_t bytes);

// What the server does, for the app's tests: creates the object `name`
// holding `bytes` bytes copied from `data`. 0 on success.
int vurio_shm_put(const char *name, const void *data, size_t bytes);

#endif
