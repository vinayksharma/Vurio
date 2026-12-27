#include "vurio_shm.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

void *vurio_shm_take(const char *name, size_t bytes)
{
    if (!name || bytes == 0)
        return NULL;
    int fd = shm_open(name, O_RDONLY, 0);
    if (fd < 0)
        return NULL;
    void *memory = MAP_FAILED;
    struct stat info;
    if (fstat(fd, &info) == 0 && (size_t)info.st_size >= bytes)
        memory = mmap(NULL, bytes, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    // Taken or not, nobody else is coming for it.
    shm_unlink(name);
    return memory == MAP_FAILED ? NULL : memory;
}

void vurio_shm_release(void *memory, size_t bytes)
{
    if (memory)
        munmap(memory, bytes);
}

int vurio_shm_put(const char *name, const void *data, size_t bytes)
{
    if (!name || !data || bytes == 0)
        return -1;
    shm_unlink(name);
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0)
        return -1;
    int ok = ftruncate(fd, (off_t)bytes) == 0;
    void *memory = ok ? mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    ok = ok && memory != MAP_FAILED;
    if (ok) {
        const unsigned char *src = data;
        unsigned char *dst = memory;
        for (size_t i = 0; i < bytes; ++i)
            dst[i] = src[i];
        munmap(memory, bytes);
    }
    close(fd);
    if (!ok)
        shm_unlink(name);
    return ok ? 0 : -1;
}
