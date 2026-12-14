/*
 * linux-hoffice 런타임 호환 shim (2): 네트워크(FUSE) 문서용 stdio 블록 캐시.
 *
 * 증상: NAS를 GNOME 파일(gvfs)로 열어 /run/user/<uid>/gvfs/smb-share:... 경로의 큰 문서
 *       (사진 많은 100MB+ hwp)를 열면 페이지를 넘길 때마다 수 초~수십 초 멈추고 GNOME이
 *       "응답 없음"을 띄운다.
 * 원인: 문서 저장소(libHncFoundation의 CHncMainStorage, OLE 복합 문서)는 libhsp가
 *       fopen("r+")한 FILE*을 fseek/fread로 섹터 단위로 읽는다. 위치를 옮길 때마다 stdio의
 *       4KB 버퍼가 버려지고, 헤더/FAT 섹터와 데이터 섹터를 번갈아 읽어 같은 4KB를 수천 번
 *       다시 읽는다(로컬 4MB 문서 하나 여는 데 read+lseek 약 11,000회). 로컬 디스크는 페이지
 *       캐시가 받아주지만 gvfs FUSE는 read마다 gvfsd -> SMB 서버 왕복이라 GUI 스레드가 멈춘다.
 *       문서 파일은 편집 중 계속 열려 있고, 그림 등은 페이지를 그릴 때 그때그때 읽는다.
 * 대응: FUSE 파일시스템에 있는 일반 파일을 'r' 계열 모드로 fopen하면 그 FILE*을 추적해서
 *       fread/fgetc/fseek/ftell/feof를 최대 64MiB의 공용 LRU 블록 캐시(pread)로 처리한다.
 *       첫 쓰기, 크기 변경 또는 읽기 실패 전에 실제 FILE의 위치를 맞추고 추적을 끊는다.
 *       이후 저장과 오류 처리는 libc에 맡긴다.
 * 환경변수: HOFFICE_FILE_CACHE=0 이면 끔, =all 이면 파일시스템과 무관하게 적용(시험용).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#define FC_BLOCK (1 << 20)
#define FC_MAX_STREAMS 32
#define FC_MAX_BLOCKS 64
#define FC_MIN_SIZE (64 * 1024)
#define FC_MAX_SIZE (4LL << 30)
#define FUSE_SUPER_MAGIC 0x65735546

struct fc {
    FILE *fp;
    int fd;
    int eof;
    int64_t pos;          /* 논리 위치(실제 FILE의 위치와 다를 수 있음) */
    int64_t size;
};

struct fc_block {
    struct fc *owner;
    size_t index;
    uint64_t last_use;
    unsigned char *data;
};

static pthread_mutex_t fc_lock = PTHREAD_MUTEX_INITIALIZER;
static struct fc *fc_tab[FC_MAX_STREAMS];
static _Atomic int fc_count;
static struct fc_block fc_blocks[FC_MAX_BLOCKS];
static uint64_t fc_clock;

#define RESOLVE(name) \
    static _Atomic(__typeof__(name) *) ptr_##name; \
    __typeof__(name) *real_##name = atomic_load_explicit(&ptr_##name, memory_order_relaxed); \
    if (!real_##name) { \
        real_##name = (__typeof__(name) *)dlsym(RTLD_NEXT, #name); \
        atomic_store_explicit(&ptr_##name, real_##name, memory_order_relaxed); \
    }

static int fc_debug(void)
{
    return getenv("HOFFICE_DEBUG") != 0;
}

static int fc_enabled(void)
{
    const char *e = getenv("HOFFICE_FILE_CACHE");
    return e && strcmp(e, "0") == 0 ? 0 : e && strcmp(e, "all") == 0 ? 2 : 1;
}

/* 호출자는 fc_lock을 잡고 있어야 한다. */
static struct fc *fc_find(FILE *fp)
{
    for (int i = 0; i < FC_MAX_STREAMS; i++)
        if (fc_tab[i] && fc_tab[i]->fp == fp)
            return fc_tab[i];
    return 0;
}

static void fc_remove(struct fc *c)
{
    for (int i = 0; i < FC_MAX_STREAMS; i++)
        if (fc_tab[i] == c) {
            fc_tab[i] = 0;
            fc_count--;
        }
    for (size_t i = 0; i < FC_MAX_BLOCKS; i++) {
        if (fc_blocks[i].owner == c) {
            free(fc_blocks[i].data);
            fc_blocks[i] = (struct fc_block){0};
        }
    }
    free(c);
}

/* 실제 FILE을 논리 위치에 맞추고 추적을 끊는다(지원하지 않는 stdio 함수를 만났을 때). */
static int fc_detach(struct fc *c)
{
    RESOLVE(fseek);
    if (real_fseek(c->fp, c->pos, SEEK_SET) != 0)
        return -1;
    int saved_errno = errno;
    if (fc_debug())
        dprintf(2, "hoffice-compat: 파일 캐시 해제 fd=%d\n", c->fd);
    fc_remove(c);
    errno = saved_errno;
    return 0;
}

/* 블록 b를 메모리에 올린다. 실패하면 NULL. */
static unsigned char *fc_block(struct fc *c, size_t b)
{
    struct fc_block *victim = &fc_blocks[0];
    for (size_t i = 0; i < FC_MAX_BLOCKS; i++) {
        struct fc_block *e = &fc_blocks[i];
        if (e->owner == c && e->index == b) {
            e->last_use = ++fc_clock;
            return e->data;
        }
        if (e->last_use < victim->last_use)
            victim = e;
    }
    int64_t off = (int64_t)b * FC_BLOCK;
    if (off >= c->size)
        return 0;
    unsigned char *p = victim->data ? victim->data : malloc(FC_BLOCK);
    if (!p)
        return 0;
    *victim = (struct fc_block){0};   /* 덮어 쓰는 동안 실패하면 이전 블록도 무효 */
    int64_t rem = c->size - off;
    size_t want = rem < FC_BLOCK ? (size_t)rem : (size_t)FC_BLOCK;
    size_t got = 0;
    while (got < want) {
        ssize_t r = pread(c->fd, p + got, want - got, off + (int64_t)got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    if (got < want) {   /* 읽기 실패: 캐시하지 않는다 */
        free(p);
        return 0;
    }
    *victim = (struct fc_block){ c, b, ++fc_clock, p };
    return p;
}

/* 논리 위치에서 최대 n바이트를 buf로 복사하고 복사한 바이트 수를 돌려준다. */
static size_t fc_read(struct fc *c, void *buf, size_t n)
{
    size_t done = 0;
    while (done < n && c->pos < c->size) {
        size_t b = (size_t)(c->pos / FC_BLOCK), o = (size_t)(c->pos % FC_BLOCK);
        unsigned char *p = fc_block(c, b);
        if (!p)
            break;
        size_t k = FC_BLOCK - o;
        if (k > n - done)
            k = n - done;
        if ((int64_t)k > c->size - c->pos)
            k = (size_t)(c->size - c->pos);
        memcpy((char *)buf + done, p + o, k);
        done += k;
        c->pos += k;
    }
    return done;
}

static void fc_track(FILE *fp, const char *mode)
{
    int cache_mode = fc_enabled();
    if (!fp || !mode || mode[0] != 'r' || !cache_mode)
        return;
    int fd = fileno(fp);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        st.st_size < FC_MIN_SIZE || st.st_size > FC_MAX_SIZE)
        return;
    if (cache_mode == 1) {
        struct statfs sf;
        if (fstatfs(fd, &sf) < 0 || (unsigned long)sf.f_type != FUSE_SUPER_MAGIC)
            return;
    }
    struct fc *c = calloc(1, sizeof *c);
    if (!c)
        return;
    c->fp = fp;
    c->fd = fd;
    c->size = st.st_size;
    pthread_mutex_lock(&fc_lock);
    int slot = -1;
    for (int i = 0; i < FC_MAX_STREAMS && slot < 0; i++)
        if (!fc_tab[i])
            slot = i;
    if (slot >= 0) {
        fc_tab[slot] = c;
        fc_count++;
    }
    pthread_mutex_unlock(&fc_lock);
    if (slot < 0) {
        free(c);
        return;
    }
    if (fc_debug())
        dprintf(2, "hoffice-compat: 파일 캐시 시작 fd=%d 크기=%lld 모드=%s\n",
                fd, (long long)st.st_size, mode);
}

FILE *fopen(const char *path, const char *mode)
{
    RESOLVE(fopen);
    FILE *fp = real_fopen(path, mode);
    fc_track(fp, mode);
    return fp;
}

FILE *fopen64(const char *path, const char *mode)
{
    RESOLVE(fopen64);
    FILE *fp = real_fopen64(path, mode);
    fc_track(fp, mode);
    return fp;
}

int fclose(FILE *fp)
{
    RESOLVE(fclose);
    if (fc_count) {
        pthread_mutex_lock(&fc_lock);
        struct fc *c = fc_find(fp);
        if (c)
            fc_remove(c);
        pthread_mutex_unlock(&fc_lock);
    }
    return real_fclose(fp);
}

size_t fread(void *buf, size_t size, size_t n, FILE *fp)
{
    RESOLVE(fread);
    if (fc_count && size && n) {
        pthread_mutex_lock(&fc_lock);
        struct fc *c = fc_find(fp);
        if (c && n <= SIZE_MAX / size) {
            size_t total = size * n;
            size_t got = c->eof ? 0 : fc_read(c, buf, total);
            if (got < total && !c->eof) {
                if (c->pos >= c->size)
                    c->eof = 1;
                else if (fc_detach(c) == 0) {
                    pthread_mutex_unlock(&fc_lock);
                    got += real_fread((char *)buf + got, 1, total - got, fp);
                    return got / size;
                }
            }
            pthread_mutex_unlock(&fc_lock);
            return got / size;
        }
        pthread_mutex_unlock(&fc_lock);
    }
    return real_fread(buf, size, n, fp);
}

int fgetc(FILE *fp)
{
    RESOLVE(fgetc);
    if (fc_count) {
        pthread_mutex_lock(&fc_lock);
        struct fc *c = fc_find(fp);
        if (c) {
            unsigned char ch;
            int r = c->eof || fc_read(c, &ch, 1) != 1 ? EOF : ch;
            if (r == EOF && !c->eof) {
                if (c->pos >= c->size)
                    c->eof = 1;
                else if (fc_detach(c) == 0) {
                    pthread_mutex_unlock(&fc_lock);
                    return real_fgetc(fp);
                }
            }
            pthread_mutex_unlock(&fc_lock);
            return r;
        }
        pthread_mutex_unlock(&fc_lock);
    }
    return real_fgetc(fp);
}

int fseek(FILE *fp, long off, int whence)
{
    RESOLVE(fseek);
    if (fc_count) {
        pthread_mutex_lock(&fc_lock);
        struct fc *c = fc_find(fp);
        if (c) {
            int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? c->pos :
                           whence == SEEK_END ? c->size : -1;
            int64_t np;
            int r = 0;
            if (base < 0) {
                errno = EINVAL;
                r = -1;
            } else if (__builtin_add_overflow(base, off, &np)) {
                errno = EOVERFLOW;
                r = -1;
            } else if (np < 0) {
                errno = EINVAL;
                r = -1;
            } else {
                c->pos = np;
                c->eof = 0;
            }
            pthread_mutex_unlock(&fc_lock);
            return r;
        }
        pthread_mutex_unlock(&fc_lock);
    }
    return real_fseek(fp, off, whence);
}

long ftell(FILE *fp)
{
    RESOLVE(ftell);
    if (fc_count) {
        pthread_mutex_lock(&fc_lock);
        struct fc *c = fc_find(fp);
        if (c) {
            long r = (long)c->pos;
            pthread_mutex_unlock(&fc_lock);
            return r;
        }
        pthread_mutex_unlock(&fc_lock);
    }
    return real_ftell(fp);
}

int feof(FILE *fp)
{
    RESOLVE(feof);
    if (fc_count) {
        pthread_mutex_lock(&fc_lock);
        struct fc *c = fc_find(fp);
        if (c) {
            int r = c->eof;
            pthread_mutex_unlock(&fc_lock);
            return r;
        }
        pthread_mutex_unlock(&fc_lock);
    }
    return real_feof(fp);
}

/* 저장은 캐시를 끊은 뒤 libc에 맡긴다. */
static int fc_detach_fp(FILE *fp)
{
    if (!fc_count || !fp)
        return 0;
    pthread_mutex_lock(&fc_lock);
    struct fc *c = fc_find(fp);
    int r = c ? fc_detach(c) : 0;
    pthread_mutex_unlock(&fc_lock);
    return r;
}

size_t fwrite(const void *buf, size_t size, size_t n, FILE *fp)
{
    RESOLVE(fwrite);
    return size && n && fc_detach_fp(fp) != 0 ? 0 : real_fwrite(buf, size, n, fp);
}

int fputc(int ch, FILE *fp)
{
    RESOLVE(fputc);
    return fc_detach_fp(fp) != 0 ? EOF : real_fputc(ch, fp);
}

int fflush(FILE *fp)
{
    RESOLVE(fflush);
    return fc_detach_fp(fp) != 0 ? EOF : real_fflush(fp);
}

/* libhsp는 SetEndOfFile 등에서 ftruncate(fileno(fp))를 쓴다. */
int ftruncate(int fd, off_t len)
{
    RESOLVE(ftruncate);
    if (fc_count) {
        pthread_mutex_lock(&fc_lock);
        for (int i = 0; i < FC_MAX_STREAMS; i++) {
            struct fc *c = fc_tab[i];
            if (c && c->fd == fd && fc_detach(c) != 0) {
                pthread_mutex_unlock(&fc_lock);
                return -1;
            }
        }
        pthread_mutex_unlock(&fc_lock);
    }
    return real_ftruncate(fd, len);
}

/* 추적 중인 FILE에 캐시가 모르는 stdio 함수가 쓰이면 추적을 끊고 원래 함수로 넘긴다. */
char *fgets(char *s, int n, FILE *fp)
{
    RESOLVE(fgets);
    return fc_detach_fp(fp) != 0 ? NULL : real_fgets(s, n, fp);
}

int fputs(const char *s, FILE *fp)
{
    RESOLVE(fputs);
    return fc_detach_fp(fp) != 0 ? EOF : real_fputs(s, fp);
}

int vfprintf(FILE *fp, const char *fmt, va_list ap)
{
    RESOLVE(vfprintf);
    return fc_detach_fp(fp) != 0 ? -1 : real_vfprintf(fp, fmt, ap);
}

int fprintf(FILE *fp, const char *fmt, ...)
{
    RESOLVE(vfprintf);
    if (fc_detach_fp(fp) != 0)
        return -1;
    va_list ap;
    va_start(ap, fmt);
    int r = real_vfprintf(fp, fmt, ap);
    va_end(ap);
    return r;
}

/* _FORTIFY_SOURCE로 빌드된 코드가 같은 FILE을 읽는 경우 대비 */
size_t __fread_chk(void *buf, size_t buflen, size_t size, size_t n, FILE *fp)
{
    if (size && n && (n > SIZE_MAX / size || size * n > buflen))
        abort();   /* glibc __fread_chk와 같은 동작(버퍼 넘침) */
    return fread(buf, size, n, fp);
}
