/* 한글: 다른 앱에서 복사한 그림을 현재 커서 위치에 글자처럼 한 번 붙여넣는다.
 *
 * libhsp의 OleGetClipboard는 Qt 클립보드를 임시 파일로 옮긴 데이터 객체를 돌려준다
 * (HTML Format -> hspclipboard.html, Image URI -> hspclipboard.png, CF_TEXT -> .txt).
 * 한글 엔진은 HTML Format을 Image URI보다 먼저 고른다.
 *   - 브라우저의 '이미지 복사'는 <img src="https://..."> 하나뿐인 HTML과 그림 데이터를 함께 준다.
 *     HTML 가져오기는 원격 그림을 받지 못하고 빈 결과로 끝나며, 그림 데이터로 넘어가지 않는다.
 *   - 그림 데이터만 있으면(스크린샷, 그림 편집기) Image URI로 들어가지만 커서 위치가 아니라
 *     문단 위쪽에 자리를 차지하는 개체로 배치된다.
 * 두 경우 모두 같은 클립보드의 그림 데이터만 가리키는 HTML(<img src="file://...">)을 넘긴다.
 * 엔진의 HTML 가져오기는 로컬 그림을 문서에 내장하고 커서 위치에 글자처럼 넣는다.
 *
 * 바꾸지 않는 경우: 앱 내부 복사(libhsp 외부 클립보드 객체가 아님), 글자가 있는 HTML,
 * 그림이 여러 개이거나 로컬/data 그림인 HTML, 텍스트가 함께 있는 그림(텍스트 붙여넣기 유지),
 * 그림 데이터를 받지 못한 경우(이전 그림 파일은 미리 지워 다시 쓰이지 않게 한다).
 * HOFFICE_NO_CLIPBOARD_IMAGE=1이면 끈다.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef uint16_t WCHAR16;   /* libhsp의 wchar_t (-fshort-wchar) */
typedef struct { unsigned short cf; void *ptd; unsigned aspect; int lindex; unsigned tymed; } FORMATETC;
typedef struct { unsigned tymed; void *data; void *release; } STGMEDIUM;

enum {
    TYMED_FILE = 2,
    CF_TEXT = 1,
    /* libhsp 1f286104…: 외부 클립보드 데이터 객체 */
    HSP_EXTERNAL_GETDATA = 0x158d90,   /* vtable[3] */
    HSP_EXTERNAL_SETFILE = 0x159fc0,   /* (객체, 경로, 형식): 형식별 임시 파일 경로 등록/교체 */
    MAX_HTML = 1 << 20,
    /* 기본 A4 본문(가로 150mm, 세로 232mm)을 96dpi 픽셀로 */
    MAX_WIDTH = 566, MAX_HEIGHT = 876,
};

static const unsigned char HSP_BUILD_ID[20] = {
    0x1f, 0x28, 0x61, 0x04, 0x54, 0x69, 0xdd, 0x90, 0xca, 0x44,
    0xac, 0x7e, 0x73, 0xd9, 0x0d, 0xf7, 0x33, 0x89, 0x4d, 0x55,
};

static const unsigned char HWORD_BUILD_ID[20] = {
    0x43, 0x77, 0xa4, 0xa5, 0xd6, 0xc2, 0xcb, 0xc1, 0x24, 0x6b,
    0x91, 0x5f, 0x9e, 0x0c, 0xc3, 0x24, 0xfb, 0x5c, 0xd3, 0x6f,
};
static const unsigned char HWORD_APP_BUILD_ID[20] = {
    0x7a, 0x5c, 0x41, 0x0f, 0x20, 0x92, 0x1e, 0x92, 0x85, 0xfb,
    0xd3, 0xe0, 0x56, 0x64, 0x29, 0x68, 0xe8, 0x77, 0x3d, 0x13,
};

static int enabled, debug;
static uintptr_t hsp;
static unsigned cf_html, cf_image;
static long (*real_ole_get_clipboard)(void **);
static void (*sys_free_string)(void *);
static const char *(*temp_dir)(void);

#define LOG(...) do { if (debug) fprintf(stderr, "hoffice-clipboard-image: " __VA_ARGS__); } while (0)

static int has_build_id(const struct dl_phdr_info *info, const unsigned char id[20])
{
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_NOTE)
            continue;
        const char *p = (const char *)(info->dlpi_addr + ph->p_vaddr);
        size_t len = ph->p_filesz;
        while (len >= sizeof(ElfW(Nhdr))) {
            ElfW(Nhdr) nh;
            memcpy(&nh, p, sizeof nh);
            p += sizeof nh;
            len -= sizeof nh;
            size_t namesz = ((size_t)nh.n_namesz + 3) & ~(size_t)3;
            size_t descsz = ((size_t)nh.n_descsz + 3) & ~(size_t)3;
            if (namesz > len || descsz > len - namesz)
                break;
            if (nh.n_type == NT_GNU_BUILD_ID && nh.n_namesz == 4 && memcmp(p, "GNU", 4) == 0 &&
                nh.n_descsz == sizeof HSP_BUILD_ID && memcmp(p + namesz, id, sizeof HSP_BUILD_ID) == 0)
                return 1;
            p += namesz + descsz;
            len -= namesz + descsz;
        }
    }
    return 0;
}

static int find_hsp(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    (void)data;
    const char *name = info->dlpi_name ? strrchr(info->dlpi_name, '/') : NULL;
    if (!name || strcmp(name, "/libhsp.so") != 0)
        return 0;
    if (has_build_id(info, HSP_BUILD_ID))
        hsp = info->dlpi_addr;
    return 1;
}

static unsigned register_format(const char *name)
{
    unsigned (*reg)(const WCHAR16 *) = (unsigned (*)(const WCHAR16 *))dlsym(RTLD_DEFAULT, "RegisterClipboardFormatW");
    WCHAR16 w[32];
    size_t i = 0;
    for (; name[i] && i + 1 < sizeof w / sizeof *w; i++)
        w[i] = (unsigned char)name[i];
    w[i] = 0;
    return reg ? reg(w) : 0;
}

/* hwp 프로세스에서만 hoffice-splitview.c의 생성자가 부른다. */
__attribute__((visibility("hidden"))) void hoffice_clipboard_image_init(void)
{
    const char *off = getenv("HOFFICE_NO_CLIPBOARD_IMAGE");
    debug = getenv("HOFFICE_DEBUG") != NULL;
    if (off && *off && strcmp(off, "0") != 0)
        return;
    dl_iterate_phdr(find_hsp, NULL);
    real_ole_get_clipboard = (long (*)(void **))dlsym(RTLD_NEXT, "OleGetClipboard");
    sys_free_string = (void (*)(void *))dlsym(RTLD_DEFAULT, "SysFreeString");
    temp_dir = (const char *(*)(void))dlsym(RTLD_DEFAULT, "_Z13HspTempGetDirv");
    static const unsigned char getdata[] = { 0x48, 0x85, 0xf6, 0x0f, 0x84, 0x86, 0x00, 0x00, 0x00 };
    static const unsigned char setfile[] = { 0x41, 0x55, 0x49, 0x89, 0xf5, 0x41, 0x54, 0x4c, 0x8d, 0x67, 0x18 };
    if (!hsp || !real_ole_get_clipboard || !sys_free_string || !temp_dir ||
        memcmp((void *)(hsp + HSP_EXTERNAL_GETDATA), getdata, sizeof getdata) != 0 ||
        memcmp((void *)(hsp + HSP_EXTERNAL_SETFILE), setfile, sizeof setfile) != 0) {
        LOG("libhsp 빌드 불일치: 설치 안 함\n");
        return;
    }
    cf_html = register_format("HTML Format");
    cf_image = register_format("Image URI");
    enabled = cf_html && cf_image;
    LOG("%s\n", enabled ? "설치 완료" : "형식 등록 실패");
}

/* TYMED_FILE 경로를 UTF-8로 돌려준다(호출자가 free). 해당 형식이 없으면 NULL. */
static char *file_of(void *obj, unsigned cf)
{
    FORMATETC f = { (unsigned short)cf, NULL, 1, -1, TYMED_FILE };
    STGMEDIUM m = { 0, NULL, NULL };
    long (*get)(void *, FORMATETC *, STGMEDIUM *) =
        (long (*)(void *, FORMATETC *, STGMEDIUM *))(*(void ***)obj)[3];
    if (get(obj, &f, &m) != 0 || m.tymed != TYMED_FILE || !m.data)
        return NULL;
    const WCHAR16 *w = m.data;
    size_t n = 0;
    while (w[n])
        n++;
    char *out = malloc(n * 3 + 1), *p = out;
    for (size_t i = 0; out && i < n; i++) {
        unsigned c = w[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && w[i + 1] >= 0xdc00 && w[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (w[++i] - 0xdc00);
        if (c < 0x80) {
            *p++ = (char)c;
        } else if (c < 0x800) {
            *p++ = (char)(0xc0 | c >> 6);
            *p++ = (char)(0x80 | (c & 63));
        } else if (c < 0x10000) {
            *p++ = (char)(0xe0 | c >> 12);
            *p++ = (char)(0x80 | (c >> 6 & 63));
            *p++ = (char)(0x80 | (c & 63));
        } else {
            *p++ = (char)(0xf0 | c >> 18);
            *p++ = (char)(0x80 | (c >> 12 & 63));
            *p++ = (char)(0x80 | (c >> 6 & 63));
            *p++ = (char)(0x80 | (c & 63));
        }
    }
    if (out)
        *p = 0;
    sys_free_string(m.data);   /* ReleaseStgMedium은 파일을 지울 수 있어 쓰지 않는다 */
    return out;
}

/* 형식의 임시 파일을 path로 등록한다. 객체가 해제될 때 libhsp가 이 파일을 지운다. */
static int set_file(void *obj, unsigned cf, const char *path)
{
    size_t n = strlen(path);
    WCHAR16 *w = malloc((n + 1) * sizeof *w);
    if (!w)
        return 0;
    size_t k = 0;
    for (const unsigned char *s = (const unsigned char *)path; *s;) {
        unsigned c = *s++;
        int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
        c &= more ? 0x3f >> more : 0x7f;
        while (more-- && (*s & 0xc0) == 0x80)
            c = c << 6 | (*s++ & 0x3f);
        if (c >= 0x10000) {
            c -= 0x10000;
            w[k++] = (WCHAR16)(0xd800 | c >> 10);
            w[k++] = (WCHAR16)(0xdc00 | (c & 0x3ff));
        } else {
            w[k++] = (WCHAR16)c;
        }
    }
    w[k] = 0;
    ((void (*)(void *, const WCHAR16 *, unsigned))(hsp + HSP_EXTERNAL_SETFILE))(obj, w, cf);
    free(w);
    return 1;
}

static char *read_small(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *buf = malloc(MAX_HTML + 1);
    size_t n = buf ? fread(buf, 1, MAX_HTML, f) : 0;
    int too_big = fgetc(f) != EOF;
    fclose(f);
    if (!buf || too_big) {
        free(buf);
        return NULL;
    }
    buf[n] = 0;
    return buf;
}

/* Read actual attribute names, skipping values that contain text like " src=". */
static int has_http_image_src(const char *p, const char *end)
{
    while (p < end) {
        while (p < end && isspace((unsigned char)*p))
            p++;
        const char *name = p;
        while (p < end && *p != '=' && !isspace((unsigned char)*p))
            p++;
        if (name == p)
            return 0;
        int is_src = p - name == 3 && strncasecmp(name, "src", 3) == 0;
        while (p < end && isspace((unsigned char)*p))
            p++;
        if (p == end || *p != '=')
            continue;
        p++;
        while (p < end && isspace((unsigned char)*p))
            p++;
        if (p == end)
            return 0;
        char quote = (*p == '"' || *p == '\'') ? *p++ : 0;
        const char *value = p;
        while (p < end && (quote ? *p != quote : !isspace((unsigned char)*p)))
            p++;
        if (quote && p == end)
            return 0;
        if (is_src)
            return (p - value > 8 && strncasecmp(value, "https://", 8) == 0) ||
                   (p - value > 7 && strncasecmp(value, "http://", 7) == 0);
        if (quote)
            p++;
    }
    return 0;
}

static const char *html_tag_end(const char *p)
{
    while (*p && *p != '>') {
        if (*p++ != '=')
            continue;
        while (isspace((unsigned char)*p))
            p++;
        if (*p == '"' || *p == '\'') {
            p = strchr(p + 1, *p);
            if (!p)
                return NULL;
            p++;
        } else {
            while (*p && *p != '>' && !isspace((unsigned char)*p))
                p++;
        }
    }
    return *p == '>' ? p : NULL;
}

/* 글자가 없고 <img>가 정확히 하나이며 그 그림을 로컬에서 읽을 수 없는 HTML인지.
 * (주석, 태그, 공백, &nbsp;만 허용. 로컬 file:/data: 그림은 엔진이 이미 처리한다.) */
static int remote_image_only(const char *h, int require_http)
{
    int images = 0, remote = 0;
    for (const char *p = h; *p;) {
        if (strncmp(p, "<!--", 4) == 0) {
            const char *e = strstr(p + 4, "-->");
            if (!e)
                return 0;
            p = e + 3;
            continue;
        }
        if (*p == '<') {
            const char *e = html_tag_end(p + 1);
            if (!e)
                return 0;
            if (strncasecmp(p, "<script", 7) == 0 || strncasecmp(p, "<style", 6) == 0 ||
                strncasecmp(p, "<title", 6) == 0 || strncasecmp(p, "<svg", 4) == 0 ||
                strncasecmp(p, "<object", 7) == 0 || strncasecmp(p, "<iframe", 7) == 0 ||
                strncasecmp(p, "<video", 6) == 0 || strncasecmp(p, "<canvas", 7) == 0 ||
                strncasecmp(p, "<table", 6) == 0 || strncasecmp(p, "<input", 6) == 0)
                return 0;
            if (strncasecmp(p, "<img", 4) == 0 && (isspace((unsigned char)p[4]) || p[4] == '/' || p[4] == '>')) {
                if (++images > 1)
                    return 0;
                if (require_http) {
                    remote = has_http_image_src(p + 4, e);
                    p = e + 1;
                    continue;
                }
                remote = 1;
                for (const char *a = p + 4; a + 3 < e; a++) {
                    if (!isspace((unsigned char)a[-1]) || strncasecmp(a, "src", 3) != 0)
                        continue;
                    const char *v = a + 3;
                    while (isspace((unsigned char)*v))
                        v++;
                    if (*v != '=')
                        continue;
                    v++;
                    while (isspace((unsigned char)*v) || *v == '"' || *v == '\'')
                        v++;
                    remote = strncasecmp(v, "file:", 5) != 0 && strncasecmp(v, "data:", 5) != 0;
                    break;
                }
            }
            p = e + 1;
            continue;
        }
        if (strncmp(p, "&nbsp;", 6) == 0) {
            p += 6;
            continue;
        }
        if (!isspace((unsigned char)*p))
            return 0;
        p++;
    }
    return images == 1 && remote;
}

/* 같은 클립보드에서 방금 저장한 PNG인지 확인하고 크기를 읽는다. */
static int png_size(const char *path, unsigned *width, unsigned *height)
{
    unsigned char h[24];
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n != sizeof h || memcmp(h, "\x89PNG\r\n\x1a\n", 8) != 0 || memcmp(h + 12, "IHDR", 4) != 0)
        return 0;
    *width = (unsigned)h[16] << 24 | h[17] << 16 | h[18] << 8 | h[19];
    *height = (unsigned)h[20] << 24 | h[21] << 16 | h[22] << 8 | h[23];
    return *width && *height;
}

static int write_html(const char *path, const char *png, unsigned width, unsigned height)
{
    /* 큰 그림(화면 캡처 등)은 비율을 유지한 채 기본 A4 본문 안으로 줄인다. 원본 픽셀은 그대로 내장된다. */
    double scale = 1;
    if (width * scale > MAX_WIDTH)
        scale = (double)MAX_WIDTH / width;
    if (height * scale > MAX_HEIGHT)
        scale = (double)MAX_HEIGHT / height;
    unsigned w = (unsigned)(width * scale + 0.5), h = (unsigned)(height * scale + 0.5);
    FILE *f = fopen(path, "wb");
    if (!f)
        return 0;
    fputs("<html><body><img src=\"file://", f);
    for (const unsigned char *c = (const unsigned char *)png; *c; c++)
        if (isalnum(*c) || strchr("/-._~", *c))
            fputc(*c, f);
        else
            fprintf(f, "%%%02X", *c);
    fprintf(f, "\" width=\"%u\" height=\"%u\"></body></html>", w ? w : 1, h ? h : 1);
    return fclose(f) == 0;
}

static void convert(void *obj)
{
    /* 앱 내부 복사 데이터 객체는 libhsp의 외부 클립보드 객체가 아니다. */
    if ((uintptr_t)(*(void ***)obj)[3] != hsp + HSP_EXTERNAL_GETDATA)
        return;
    char *png = file_of(obj, cf_image);
    if (!png)
        return;
    char *html = file_of(obj, cf_html);
    char *text = html ? NULL : file_of(obj, CF_TEXT);
    char *page = html ? read_small(html) : NULL;
    unsigned width = 0, height = 0;
    static unsigned serial;
    char unique_png[4096], unique_html[4096];
    const char *dir = temp_dir();

    if (!dir) {
        LOG("임시 디렉터리 없음\n");
    } else if (text) {
        LOG("텍스트가 함께 있어 그대로 붙여넣음\n");
    } else if (html && !(page && remote_image_only(page, 0))) {
        LOG("HTML 그대로 붙여넣음\n");
    } else if (!png_size(png, &width, &height)) {
        LOG("그림 데이터를 받지 못함: 바꾸지 않음\n");
    } else if (snprintf(unique_png, sizeof unique_png, "%s/hspclipboard-%ld-%u.png", dir, (long)getpid(), ++serial)
                   >= (int)sizeof unique_png ||
               snprintf(unique_html, sizeof unique_html, "%s/hspclipboard-%ld-%u.html", dir, (long)getpid(), serial)
                   >= (int)sizeof unique_html) {
        LOG("임시 경로가 너무 김\n");
    } else if (rename(png, unique_png) != 0) {
        LOG("임시 그림 이름 변경 실패\n");
    } else {
        /* 붙여넣기마다 다른 파일 이름을 써서 엔진 그림 캐시의 이전 그림이 다시 쓰이지 않게 한다. */
        set_file(obj, cf_image, unique_png);
        if (write_html(unique_html, unique_png, width, height)) {
            set_file(obj, cf_html, unique_html);
            if (html)
                unlink(html);   /* 원래 HTML 파일은 더 이상 객체에 등록되어 있지 않다 */
            LOG("%s 그림 %ux%u을 글자처럼 붙여넣음\n", html ? "브라우저" : "클립보드", width, height);
        } else {
            unlink(unique_html);
        }
    }
    free(page);
    free(text);
    free(html);
    free(png);
}

/* HwordApp 7a5c410f: FileNameW supplies a UTF-16 path to both the
 * paste reader and the UI's GDI+ image probe. Both unlock the HGLOBAL
 * without freeing it. The direct CF_DIB reader builds a BMP instead,
 * which the Linux renderer fails to display in the Xvfb quality gate.
 */
enum {
    HWORD_FILENAME_PASTE_RETURN = 0x3e2705,
    HWORD_FILENAME_PROBE_RETURN = 0x3dc8f5,
    HWORD_AVAILABLE_SLOT = 0x1a7c418,
    HWORD_DATA_SLOT = 0x1a7c518,
    HWORD_PRIORITY_SLOT = 0x1a7c718,
    CF_BITMAP = 2,
    CF_DIB = 8,
    GMEM_MOVEABLE_ZEROINIT = 0x42,
    QT_CLIPBOARD = 0,
};

static uintptr_t hword_app;
static unsigned hword_cf_html, hword_cf_filename_w;
static int (*real_available)(unsigned);
static int (*real_priority)(unsigned *, int);
static void *(*real_clipboard_data)(unsigned);
static void *(*global_alloc)(unsigned, size_t);
static void *(*global_lock)(void *);
static int (*global_unlock)(void *);
static void *(*global_free)(void *);
static void *hword_filename;
static uint64_t hword_clip_generation, hword_filename_generation;
static char hword_clip_dir[] = "/tmp/hoffice-hword-clip-XXXXXX";
/* Nonempty only until this file is first handed to the paste reader. */
static char hword_probe_path[sizeof hword_clip_dir + 32];
static int hword_dir_created;
static unsigned long long hword_clip_serial;

/* Qt 5 QString and QByteArray each hold one QArrayData pointer. The
 * payload is at offset bytes from this header (also for fromRawData). */
struct qt_array_data {
    int refcount;
    int size;
    unsigned alloc_flags;
    ptrdiff_t offset;
};

static struct {
    void **application;
    void *(*clipboard)(void);
    const void *(*mime_data)(const void *, int);
    _Bool (*owns_clipboard)(const void *);
    _Bool (*has_image)(const void *);
    _Bool (*has_text)(const void *);
    _Bool (*has_html)(const void *);
    void (*html)(struct qt_array_data **, const void *);
    void (*data)(struct qt_array_data **, const void *, const void *);
    const WCHAR16 *(*utf16)(const void *);
    void (*array_deallocate)(void *, size_t, size_t);
    void (*image)(void *, const void *, int);
    _Bool (*save_png)(const void *, const void *, const char *, int);
    void (*from_utf8)(struct qt_array_data **, const char *, int);
    void (*destroy_image)(void *);
    void *data_changed, *clipboard_meta;
    void (*connect)(void *, const void *, void **, const void *, void **, void *,
                    int, const int *, const void *);
    void (*destroy_connection)(void *);
} word_qt;

static void hword_release_array(struct qt_array_data *data, size_t element_size)
{
    /* A static Qt array has refcount -1. */
    int refs = __atomic_load_n(&data->refcount, __ATOMIC_RELAXED);
    if (!refs || (refs != -1 && __atomic_sub_fetch(&data->refcount, 1, __ATOMIC_ACQ_REL) == 0))
        word_qt.array_deallocate(data, element_size, sizeof(void *));
}

static int hword_remote_html(const void *mime)
{
    struct qt_array_data *html;
    word_qt.html(&html, mime);
    const WCHAR16 *wide = word_qt.utf16(&html);
    int length = html->size;
    char *page = length > 0 && length <= MAX_HTML ? malloc((size_t)length + 1) : NULL;
    int remote = 0;
    if (page) {
        for (int i = 0; i < length; i++)
            page[i] = wide[i] && wide[i] < 128 ? (char)wide[i] : '?';
        page[length] = 0;
        remote = remote_image_only(page, 1);
        free(page);
    }
    hword_release_array(html, sizeof(WCHAR16));
    return remote;
}

enum hword_clip_kind { CLIP_UNKNOWN, CLIP_OTHER, CLIP_IMAGE, CLIP_REMOTE_IMAGE };
static enum hword_clip_kind hword_kind;
static int hword_watching;

/* Qt 5 QSlotObjectBase ABI, as used by clipboard_hook in hoffice-compat.c.
 * The clipboard is also the receiver, so invalidation runs on the GUI thread. */
struct hword_slot {
    int ref;
    void (*impl)(int, struct hword_slot *, void *, void **, char *);
};

static void hword_clipboard_changed(int which, struct hword_slot *self, void *receiver,
                                    void **args, char *ret)
{
    (void)receiver;
    (void)args;
    (void)ret;
    if (which == 0) {  /* Destroy */
        hword_watching = 0;
        free(self);
    } else if (which != 1) {  /* Call */
        return;
    }
    hword_clip_generation++;
    hword_kind = CLIP_UNKNOWN;
    if (hword_probe_path[0]) {
        unlink(hword_probe_path);
        hword_probe_path[0] = 0;
    }
    /* The current reader may still hold the HGLOBAL. Retire it on the next read. */
}

static int hword_watch_clipboard(const void *clipboard)
{
    if (hword_watching)
        return 1;
    struct hword_slot *slot = malloc(sizeof *slot);
    if (!slot)
        return 0;
    slot->ref = 1;
    slot->impl = hword_clipboard_changed;
    void *signal[2] = { word_qt.data_changed, NULL };
    void *connection = NULL;
    word_qt.connect(&connection, clipboard, signal, clipboard, NULL, slot, 0, NULL,
                    word_qt.clipboard_meta);
    hword_watching = connection != NULL;
    word_qt.destroy_connection(&connection);  /* QObject owns the connection and slot. */
    return hword_watching;
}

static enum hword_clip_kind hword_classify_clipboard(const void *clipboard)
{
    if (word_qt.owns_clipboard(clipboard))
        return CLIP_OTHER;
    const void *mime = word_qt.mime_data(clipboard, QT_CLIPBOARD);
    if (!mime || !word_qt.has_image(mime) || word_qt.has_text(mime))
        return CLIP_OTHER;
    if (!word_qt.has_html(mime))
        return CLIP_IMAGE;
    return hword_remote_html(mime) ? CLIP_REMOTE_IMAGE : CLIP_OTHER;
}

/* Return the clipboard only for an external image or browser image copy. */
static const void *hword_image_clipboard(int require_html)
{
    const void *clipboard = word_qt.clipboard();  /* hword_ensure_formats checks the GUI thread. */
    if (!clipboard || !hword_watch_clipboard(clipboard))
        return NULL;
    if (hword_kind == CLIP_UNKNOWN) {
        uint64_t generation = hword_clip_generation;
        enum hword_clip_kind kind = hword_classify_clipboard(clipboard);
        if (generation != hword_clip_generation)
            return NULL;
        hword_kind = kind;
    }
    return (hword_kind == CLIP_REMOTE_IMAGE || (!require_html && hword_kind == CLIP_IMAGE))
        ? clipboard : NULL;
}

static void hword_clipboard_image_cleanup(void)
{
    if (!hword_dir_created)
        return;
    DIR *dir = opendir(hword_clip_dir);
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir)))
            if (strncmp(entry->d_name, "clip-", 5) == 0)
                unlinkat(dirfd(dir), entry->d_name, 0);
        closedir(dir);
    }
    rmdir(hword_clip_dir);
}

static int hword_write_png_bytes(int fd, const struct qt_array_data *png)
{
    const char *bytes = (const char *)png + png->offset;
    if (png->size < 8 || memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) != 0)
        return 0;
    size_t remaining = png->size;
    while (remaining) {
        ssize_t n = write(fd, bytes, remaining);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return 0;
        bytes += n;
        remaining -= (size_t)n;
    }
    return 1;
}

static int hword_save_png(const void *clipboard, const char *path, const void *filename)
{
    const void *mime = word_qt.mime_data(clipboard, QT_CLIPBOARD);
    if (!mime)
        return 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        return 0;
    struct qt_array_data *format;
    word_qt.from_utf8(&format, "image/png", 9);
    /* QMimeData::hasImage dispatches hasFormat through vtable offset 0x60
     * in both bundled Qt builds. X11 overrides this method for external data. */
    _Bool (*has_format)(const void *, const void *) = (*(void *const *const *)mime)[12];
    int saved = 0;
    if (has_format(mime, &format)) {
        struct qt_array_data *png;
        word_qt.data(&png, mime, &format);
        saved = hword_write_png_bytes(fd, png);
        hword_release_array(png, sizeof(char));
    } else {
        uintptr_t image[8];  /* QImage return storage for the bundled x86-64 ABI */
        word_qt.image(image, clipboard, QT_CLIPBOARD);
        struct stat st;
        saved = word_qt.save_png(image, filename, "PNG", -1) &&
                stat(path, &st) == 0 && st.st_size > 0;
        word_qt.destroy_image(image);
    }
    hword_release_array(format, sizeof(WCHAR16));
    if (close(fd) != 0)
        saved = 0;
    /* An X11 selection transfer can deliver dataChanged while fetching bytes. */
    if (!saved || hword_filename_generation != hword_clip_generation) {
        unlink(path);
        return 0;
    }
    return 1;
}

static void *hword_save_filename(const void *clipboard)
{
    if (!hword_dir_created) {
        if (!mkdtemp(hword_clip_dir)) {
            LOG("hword PNG 임시 디렉터리 생성 실패\n");
            memcpy(hword_clip_dir, "/tmp/hoffice-hword-clip-XXXXXX", sizeof hword_clip_dir);
            return NULL;
        }
        hword_dir_created = 1;
    }

    char path[sizeof hword_probe_path];
    int length = snprintf(path, sizeof path, "%s/clip-%llu.png", hword_clip_dir, ++hword_clip_serial);
    if (length < 0 || (size_t)length >= sizeof path) {
        LOG("hword PNG 경로 생성 실패\n");
        return NULL;
    }

    size_t bytes = ((size_t)length + 1) * sizeof(WCHAR16);
    void *handle = global_alloc(GMEM_MOVEABLE_ZEROINIT, bytes);
    if (!handle) {
        LOG("hword FileNameW 메모리 할당 실패\n");
        return NULL;
    }

    struct qt_array_data *filename;
    word_qt.from_utf8(&filename, path, length);
    WCHAR16 *wide = global_lock(handle);
    if (wide) {
        memcpy(wide, word_qt.utf16(&filename), bytes);
        global_unlock(handle);
    }
    int saved = wide && hword_save_png(clipboard, path, &filename);
    hword_release_array(filename, sizeof(WCHAR16));
    if (!saved) {
        LOG("hword PNG 저장 실패: %s\n", path);
        global_free(handle);
        return NULL;
    }
    memcpy(hword_probe_path, path, (size_t)length + 1);
    LOG("hword PNG 저장 완료: %s\n", path);
    return handle;
}

static int hword_ensure_formats(void)
{
    /* libhsp's atom table is not ready during the preload constructor. */
    if (gettid() != getpid() || !*word_qt.application)
        return 0;
    if (!hword_cf_html)
        hword_cf_html = register_format("HTML Format");
    if (!hword_cf_filename_w)
        hword_cf_filename_w = register_format("FileNameW");
    return hword_cf_html && hword_cf_filename_w;
}

static int hword_bitmap_format(unsigned format)
{
    return format == CF_DIB || format == CF_BITMAP;
}

/* libhsp advertises bitmap formats for an external Qt image even when
 * GetClipboardData cannot supply them. Hword tests these before FileNameW. */
static int hword_hide_format(unsigned format)
{
    if (hword_bitmap_format(format))
        return hword_image_clipboard(0) != NULL;
    return format == hword_cf_html && hword_image_clipboard(1);
}

static int hword_available(unsigned format)
{
    if (!hword_ensure_formats())
        return real_available(format);
    if (hword_hide_format(format))
        return 0;
    int available = real_available(format);
    if (available || format != hword_cf_filename_w)
        return available;
    return hword_image_clipboard(0) != NULL;
}

static int hword_priority(unsigned *formats, int count)
{
    if (!hword_ensure_formats())
        return real_priority(formats, count);
    int result = real_priority(formats, count);
    if (!formats || count <= 0 || result == (int)hword_cf_filename_w ||
        !hword_image_clipboard(0))
        return result;

    for (int i = 0; i < count; i++)
        if (formats[i] == hword_cf_filename_w)
            return hword_cf_filename_w;

    if (!hword_bitmap_format(result) && result != (int)hword_cf_html)
        return result;
    /* libhsp's priority helper uses its own private availability check. */
    for (int i = 0; i < count; i++)
        if (!hword_bitmap_format(formats[i]) && hword_available(formats[i]))
            return formats[i];
    return -1;
}

static void *hword_clipboard_data(unsigned format)
{
    if (!hword_ensure_formats())
        return real_clipboard_data(format);
    if (hword_hide_format(format))
        return NULL;
    void *original = real_clipboard_data(format);
    if (format != hword_cf_filename_w)
        return original;
    uintptr_t caller = (uintptr_t)__builtin_return_address(0) - hword_app;
    if (caller != HWORD_FILENAME_PASTE_RETURN && caller != HWORD_FILENAME_PROBE_RETURN)
        return original;

    static int busy;
    if (busy)
        return original;
    busy = 1;
    const void *clipboard = original ? NULL : hword_image_clipboard(0);
    if (hword_filename && hword_filename_generation != hword_clip_generation) {
        global_free(hword_filename);
        hword_filename = NULL;
    }
    if (clipboard) {
        if (!hword_filename) {
            hword_filename_generation = hword_clip_generation;
            hword_filename = hword_save_filename(clipboard);
        }
        if (hword_filename && caller == HWORD_FILENAME_PASTE_RETURN)
            hword_probe_path[0] = 0;  /* Hword can use the PNG until document save. */
        original = hword_filename;
    }
    busy = 0;
    return original;
}

static int find_hword(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    const char *dlpi_name = info->dlpi_name ? info->dlpi_name : "";
    if (!*dlpi_name && has_build_id(info, HWORD_BUILD_ID))
        *(int *)data = 1;
    const char *name = strrchr(dlpi_name, '/');
    if (name && strcmp(name, "/libHwordApp.so") == 0 && has_build_id(info, HWORD_APP_BUILD_ID))
        hword_app = info->dlpi_addr;
    return 0;
}

__attribute__((constructor)) static void hword_clipboard_image_init(void)
{
    int hword = 0;
    dl_iterate_phdr(find_hword, &hword);
    const char *off = getenv("HOFFICE_NO_CLIPBOARD_IMAGE");
    if (!hword || !hword_app || (off && *off && strcmp(off, "0") != 0))
        return;
    debug = getenv("HOFFICE_DEBUG") != NULL;

    real_available = dlsym(RTLD_DEFAULT, "IsClipboardFormatAvailable");
    real_priority = dlsym(RTLD_DEFAULT, "GetPriorityClipboardFormat");
    real_clipboard_data = dlsym(RTLD_DEFAULT, "GetClipboardData");
    global_alloc = dlsym(RTLD_DEFAULT, "GlobalAlloc");
    global_lock = dlsym(RTLD_DEFAULT, "GlobalLock");
    global_unlock = dlsym(RTLD_DEFAULT, "GlobalUnlock");
    global_free = dlsym(RTLD_DEFAULT, "GlobalFree");
    if (!real_available || !real_priority || !real_clipboard_data ||
        !global_alloc || !global_lock || !global_unlock || !global_free)
        return;

#define RESOLVE_QT(field, symbol) do { \
    word_qt.field = dlsym(RTLD_DEFAULT, symbol); \
    if (!word_qt.field) \
        return; \
} while (0)
    RESOLVE_QT(application, "_ZN16QCoreApplication4selfE");
    RESOLVE_QT(clipboard, "_ZN15QGuiApplication9clipboardEv");
    RESOLVE_QT(mime_data, "_ZNK10QClipboard8mimeDataENS_4ModeE");
    RESOLVE_QT(owns_clipboard, "_ZNK10QClipboard13ownsClipboardEv");
    RESOLVE_QT(has_image, "_ZNK9QMimeData8hasImageEv");
    RESOLVE_QT(has_text, "_ZNK9QMimeData7hasTextEv");
    RESOLVE_QT(has_html, "_ZNK9QMimeData7hasHtmlEv");
    RESOLVE_QT(html, "_ZNK9QMimeData4htmlEv");
    RESOLVE_QT(data, "_ZNK9QMimeData4dataERK7QString");
    RESOLVE_QT(utf16, "_ZNK7QString5utf16Ev");
    RESOLVE_QT(array_deallocate, "_ZN10QArrayData10deallocateEPS_mm");
    RESOLVE_QT(image, "_ZNK10QClipboard5imageENS_4ModeE");
    RESOLVE_QT(save_png, "_ZNK6QImage4saveERK7QStringPKci");
    RESOLVE_QT(from_utf8, "_ZN7QString15fromUtf8_helperEPKci");
    RESOLVE_QT(destroy_image, "_ZN6QImageD1Ev");
    RESOLVE_QT(data_changed, "_ZN10QClipboard11dataChangedEv");
    RESOLVE_QT(clipboard_meta, "_ZN10QClipboard16staticMetaObjectE");
    RESOLVE_QT(connect, "_ZN7QObject11connectImplEPKS_PPvS1_S3_PN9QtPrivate15QSlotObjectBaseEN2Qt14ConnectionTypeEPKiPK11QMetaObject");
    RESOLVE_QT(destroy_connection, "_ZN11QMetaObject10ConnectionD1Ev");
#undef RESOLVE_QT

    if (atexit(hword_clipboard_image_cleanup) != 0)
        return;

    /* These three jump slots are writable in the verified HwordApp build. */
    *(int (**)(unsigned))(hword_app + HWORD_AVAILABLE_SLOT) = hword_available;
    *(void *(**)(unsigned))(hword_app + HWORD_DATA_SLOT) = hword_clipboard_data;
    *(int (**)(unsigned *, int))(hword_app + HWORD_PRIORITY_SLOT) = hword_priority;
    LOG("hword 설치 완료\n");
}

long OleGetClipboard(void **obj)
{
    if (!real_ole_get_clipboard) {
        real_ole_get_clipboard = (long (*)(void **))dlsym(RTLD_NEXT, "OleGetClipboard");
        if (!real_ole_get_clipboard)
            return 0x80004005;   /* E_FAIL: libhsp 없는 프로세스 */
    }
    char stale[4096];
    const char *dir = enabled ? temp_dir() : NULL;
    int clear = dir && snprintf(stale, sizeof stale, "%s/hspclipboard.png", dir) < (int)sizeof stale;
    /* libhsp는 그림 저장에 실패해도 이 경로를 등록한다. 지난 붙여넣기의 그림이 남아 있으면 그 그림이 들어간다. */
    if (clear)
        unlink(stale);
    long r = real_ole_get_clipboard(obj);
    if (enabled && r == 0 && obj && *obj)
        convert(*obj);
    return r;
}
