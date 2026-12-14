/* Run with and without the filecache shim; HOFFICE_FILE_CACHE=all avoids a FUSE dependency. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

enum { BLOCK = 1 << 20, BLOCKS = 96 };
static off_t failing_offset = -1;
static int injected_failure;

/* Exported by the test program: simulate a failed read-ahead. libc's own fread
 * uses read(2), so the uncached path can still retrieve the requested bytes. */
ssize_t pread(int fd, void *buf, size_t len, off_t offset)
{
    if (offset == failing_offset) {
        injected_failure = 1;
        errno = EIO;
        return -1;
    }
    return syscall(SYS_pread64, fd, buf, len, offset);
}

int main(void)
{
    char path[] = "filecache-test.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(ftruncate(fd, (off_t)BLOCKS * BLOCK + 3) == 0);
    for (unsigned char i = 0; i < BLOCKS; i++)
        assert(pwrite(fd, &i, 1, (off_t)i * BLOCK) == 1);
    assert(pwrite(fd, "abcd", 4, BLOCK - 2) == 4);
    assert(pwrite(fd, "xy!", 3, (off_t)BLOCKS * BLOCK) == 3);
    assert(close(fd) == 0);

    FILE *fp = fopen(path, "r+");
    assert(fp);
    char data[8] = {0};
    assert(fseek(fp, BLOCK - 2, SEEK_SET) == 0);
    assert(fread(data, 2, 2, fp) == 2 && memcmp(data, "abcd", 4) == 0);
    for (int i = 2; i < BLOCKS; i++) {
        assert(fseek(fp, (long)i * BLOCK, SEEK_SET) == 0);
        assert(fgetc(fp) == i);
    }
    assert(fseek(fp, BLOCK - 2, SEEK_SET) == 0);
    assert(fread(data, 2, 2, fp) == 2 && memcmp(data, "abcd", 4) == 0);
    assert(fseek(fp, LONG_MAX, SEEK_CUR) == -1);
    assert(ftell(fp) == BLOCK + 2);
    assert(fseek(fp, -3, SEEK_END) == 0);
    assert(fread(data, 2, 2, fp) == 1 && memcmp(data, "xy!", 3) == 0);
    assert(feof(fp) && !ferror(fp));
    assert(fseek(fp, BLOCK - 2, SEEK_SET) == 0 && !feof(fp));
    assert(fwrite("XY", 1, 2, fp) == 2);
    assert(fputc('Z', fp) == 'Z');
    assert(fflush(fp) == 0);
    assert(fseek(fp, BLOCK - 2, SEEK_SET) == 0);
    assert(fread(data, 1, 4, fp) == 4 && memcmp(data, "XYZd", 4) == 0);
    assert(fclose(fp) == 0);

    fp = fopen(path, "r");
    assert(fp && fseek(fp, BLOCK - 2, SEEK_SET) == 0);
    failing_offset = BLOCK;
    assert(fread(data, 2, 2, fp) == 2 && memcmp(data, "XYZd", 4) == 0);
    assert(ftell(fp) == BLOCK + 2 && !feof(fp) && !ferror(fp));
    if (getenv("EXPECT_CACHE"))
        assert(injected_failure);
    assert(fputc('?', fp) == EOF && ferror(fp));
    assert(fclose(fp) == 0);

    fp = fopen(path, "r+");
    assert(fp && fseek(fp, BLOCK - 2, SEEK_SET) == 0);
    assert(ftruncate(fileno(fp), BLOCK - 1) == 0);
    assert(ftell(fp) == BLOCK - 2 && fgetc(fp) == 'X' && fgetc(fp) == EOF);
    assert(feof(fp) && !ferror(fp) && fclose(fp) == 0);
    assert(unlink(path) == 0);
    puts("filecache: OK");
}
